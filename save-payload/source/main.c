// Save dumper payload: runs on a real GBA (sent by multiboot) with a game
// cartridge inserted. It reads the cartridge's save memory and serves it to
// the link master byte by byte. See docs/SAVE-DUMPER.md.
//
// READ-ONLY towards the cartridge: this program never writes save data.
// The only things it ever sends to the cartridge are
//   - EEPROM read requests (they start with the bits "11"; a write starts
//     with "10" and is never built here),
//   - for 128 KiB Flash: the documented bank switch command, which every game
//     with this chip sends all the time to reach its second 64 KiB half.
// SRAM and 64 KiB Flash are only read.
//
// Save type detection (ID strings in the ROM), the EEPROM read packets and the
// EEPROM size test follow FIX94's gba-link-cable-dumper, libSave.c (MIT,
// https://github.com/FIX94/gba-link-cable-dumper, originally SendSave by
// Chishm). See third_party/licenses/FIX94-gba-link-cable-dumper.txt.

#include <tonc.h>

// --- Protocol (must match save-host/source/main.cpp) ------------------------
#define CMD_HELLO   0xC0DE
#define RPL_HELLO   0xB5A7   // differs from the BIOS dumper on purpose
#define RPL_BUSY    0xB0B1   // still reading the cartridge
#define CMD_DONE    0xD09E
#define RPL_DONE    0xD09E
#define RPL_IDLE    0xB0B0
#define CMD_PAGE    0xA000   // 0xA000 | page  (page = 4 KiB of the served data)
#define RPL_PAGE    0xA000   // echo
#define PAGE_SIZE   0x1000

// Served data = INFO block + save data
#define INFO_SIZE   64
#define SAVE_MAX    0x20000

enum {
  SAVE_NONE = 0,
  SAVE_SRAM_32K = 1,
  SAVE_FLASH_64K = 2,
  SAVE_FLASH_128K = 3,
  SAVE_EEPROM_512 = 4,
  SAVE_EEPROM_8K = 5,
};

// Info block layout (little endian), see docs/SAVE-DUMPER.md
//   0  "PGSI"
//   4  save type (enum above)
//   5  1 = both reads identical, 0 = they differ
//   6  1 = cartridge header OK
//   7  reserved
//   8  save size in bytes (u32)
//  12  CRC32 of the save (first read) (u32)
//  16  ROM size estimate in bytes (u32)
//  20  cartridge header 0xA0..0xB3: title (12), game code (4), maker (2), 0x96, unit
//  40  ID string found in the ROM, zero padded (16)
//  56  reserved

#define R_SIOMULTI0   (*(vu16*)0x04000120)
#define R_SIOCNT      (*(vu16*)0x04000128)
#define R_SIOMLT_SEND (*(vu16*)0x0400012A)
#define R_RCNT        (*(vu16*)0x04000134)
#define R_WAITCNT     (*(vu16*)0x04000204)

#define SIOCNT_115200   0x0003
#define SIOCNT_MULTI    0x2000
#define SIOCNT_IRQ      0x4000

#define ROM8   ((vu8*)0x08000000)
#define ROM16  ((vu16*)0x08000000)
#define ROM32  ((vu32*)0x08000000)
#define SRAM8  ((vu8*)0x0E000000)

static u8 served[INFO_SIZE + SAVE_MAX] EWRAM_BSS __attribute__((aligned(4)));
static volatile u32 servedSize = 0;   // 0 = not ready yet
static volatile u32 page = 0;
static volatile u32 lastRequest = 0;
static volatile bool helloSeen = false;
static volatile bool done = false;

// ===========================================================================
// Small helpers
// ===========================================================================

static u32 crcUpdate(u32 crc, const u8* data, u32 len) {
  for (u32 i = 0; i < len; i++) {
    crc ^= data[i];
    for (int k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return crc;
}

static void hex32(char* out, u32 v) {
  static const char digits[] = "0123456789ABCDEF";
  for (int i = 7; i >= 0; i--) {
    out[i] = digits[v & 0xF];
    v >>= 4;
  }
  out[8] = '\0';
}

static void put32(u8* p, u32 v) {
  p[0] = (u8)v;
  p[1] = (u8)(v >> 8);
  p[2] = (u8)(v >> 16);
  p[3] = (u8)(v >> 24);
}

// ===========================================================================
// Cartridge header and save type
// ===========================================================================

// Header checksum at 0xBD over 0xA0..0xBC, plus the fixed value 0x96 at 0xB2.
// Without a cartridge the bus returns "open bus" values and this fails.
static bool cartHeaderOk(void) {
  u8 sum = 0;
  for (u32 i = 0xA0; i <= 0xBC; i++)
    sum += ROM8[i];
  u8 chk = (u8)(0 - (0x19 + sum));
  return ROM8[0xB2] == 0x96 && ROM8[0xBD] == chk;
}

// Behind the end of the ROM the bus returns the address (in halfwords).
// Same method as FIX94's getGameSize().
static u32 romSize(void) {
  u32 size;
  for (size = 1u << 20; size < (1u << 25); size <<= 1) {
    vu16* pos = (vu16*)(0x08000000 + size);
    bool end = true;
    for (u32 j = 0; j < 0x1000; j++) {
      if (pos[j] != (u16)j) {
        end = false;
        break;
      }
    }
    if (end)
      break;
  }
  return size;
}

static bool romMatch(u32 addr, const char* s) {
  for (u32 i = 0; s[i]; i++)
    if (ROM8[addr + i] != (u8)s[i])
      return false;
  return true;
}

// The ID strings of Nintendo's save libraries are word aligned (GBATEK).
static int detectSaveType(u32 size, u8* idOut) {
  const u32 EEPR = 0x52504545, SRAM = 0x4D415253, FLAS = 0x53414C46;
  for (u32 a = 0; a < size; a += 4) {
    u32 w = ROM32[a >> 2];
    int type = SAVE_NONE;
    if (w == EEPR && romMatch(a, "EEPROM_V"))
      type = SAVE_EEPROM_8K;   // 512 B or 8 KiB, decided later
    else if (w == SRAM && (romMatch(a, "SRAM_V") || romMatch(a, "SRAM_F_V")))
      type = SAVE_SRAM_32K;
    else if (w == FLAS) {
      if (romMatch(a, "FLASH1M_V"))
        type = SAVE_FLASH_128K;
      else if (romMatch(a, "FLASH_V") || romMatch(a, "FLASH512_V"))
        type = SAVE_FLASH_64K;
    }
    if (type != SAVE_NONE) {
      for (u32 i = 0; i < 15; i++) {
        u8 ch = ROM8[a + i];
        if (ch < 0x20 || ch > 0x7E)
          break;
        idOut[i] = ch;
      }
      return type;
    }
  }
  return SAVE_NONE;
}

// ===========================================================================
// EEPROM (read only)
// ===========================================================================

#define EEPROM_ADDR 0x0DFFFF00   // works for 16 MiB and 32 MiB ROMs

static void eepromDma(const void* src, void* dst, u32 count) {
  R_WAITCNT = (R_WAITCNT & 0xF8FF) | 0x0300;   // WS2: 8 waitstates
  REG_DMA3SAD = (u32)src;
  REG_DMA3DAD = (u32)dst;
  REG_DMA3CNT = 0x80000000 | count;            // enable, 16 bit, now
  while (REG_DMA3CNT & 0x80000000)
    ;
}

// Reads one 8-byte block. addrBits = 6 (512 B chip) or 14 (8 KiB chip).
// Request = "1 1" (READ) + address MSB first + "0". No other request exists here.
static void eepromReadBlock(u32 block, u32 addrBits, u8* dest) {
  u16 packet[68];
  u32 n = 0;
  packet[n++] = 1;
  packet[n++] = 1;
  for (int b = (int)addrBits - 1; b >= 0; b--)
    packet[n++] = (block >> b) & 1;
  packet[n++] = 0;

  u32 ime = REG_IME;
  REG_IME = 0;
  eepromDma(packet, (void*)EEPROM_ADDR, n);
  eepromDma((const void*)EEPROM_ADDR, packet, 68);
  REG_IME = ime;

  // 4 dummy bits, then 64 data bits MSB first
  const u16* in = &packet[4];
  for (int byte = 0; byte < 8; byte++) {
    u8 v = 0;
    for (int bit = 7; bit >= 0; bit--)
      v |= (u8)((*in++ & 1) << bit);
    dest[byte] = v;
  }
}

// FIX94 / SendSave method: read the first 2 KiB with 14-bit addresses.
// A 512 B chip answers every request with block 0, so all blocks are equal.
// (A completely empty 8 KiB EEPROM also looks like this; an empty save is
// not worth dumping anyway.)
static u32 eepromSizeTest(void) {
  u8 first[8], other[8];
  eepromReadBlock(0, 14, first);
  for (u32 block = 1; block < 0x100; block++) {
    eepromReadBlock(block, 14, other);
    for (int i = 0; i < 8; i++)
      if (other[i] != first[i])
        return SAVE_EEPROM_8K;
  }
  return SAVE_EEPROM_512;
}

// ===========================================================================
// Flash (read only, plus bank switch for 128 KiB)
// ===========================================================================

static void flashBank(u32 bank) {
  SRAM8[0x5555] = 0xAA;
  SRAM8[0x2AAA] = 0x55;
  SRAM8[0x5555] = 0xB0;
  SRAM8[0x0000] = (u8)bank;
}

// ===========================================================================
// Reading the save
// ===========================================================================

static u32 saveSizeOf(int type) {
  switch (type) {
    case SAVE_SRAM_32K: return 0x8000;
    case SAVE_FLASH_64K: return 0x10000;
    case SAVE_FLASH_128K: return 0x20000;
    case SAVE_EEPROM_512: return 0x200;
    case SAVE_EEPROM_8K: return 0x2000;
  }
  return 0;
}

static int currentBank = -1;

// Reads len bytes from offset (both multiples of 8) into dst.
static void readChunk(int type, u32 offset, u8* dst, u32 len) {
  switch (type) {
    case SAVE_SRAM_32K:
    case SAVE_FLASH_64K:
      for (u32 i = 0; i < len; i++)
        dst[i] = SRAM8[offset + i];
      break;
    case SAVE_FLASH_128K:
      for (u32 i = 0; i < len; i++) {
        u32 a = offset + i;
        int bank = (int)(a >> 16);
        if (bank != currentBank) {
          flashBank((u32)bank);
          currentBank = bank;
        }
        dst[i] = SRAM8[a & 0xFFFF];
      }
      break;
    case SAVE_EEPROM_512:
    case SAVE_EEPROM_8K: {
      u32 bits = type == SAVE_EEPROM_512 ? 6 : 14;
      for (u32 i = 0; i < len; i += 8)
        eepromReadBlock((offset + i) >> 3, bits, &dst[i]);
      break;
    }
  }
}

static void readSave(int type, u8* dst, u32 size) {
  currentBank = -1;
  readChunk(type, 0, dst, size);
  if (type == SAVE_FLASH_128K) {
    flashBank(0);   // leave the chip as the game expects it
    currentBank = 0;
  }
}

// Second read, only the CRC is kept (no room for a second 128 KiB copy).
static u32 readSaveCrc(int type, u32 size) {
  static u8 tmp[256];
  u32 crc = 0xFFFFFFFF;
  currentBank = -1;
  for (u32 off = 0; off < size; off += sizeof(tmp)) {
    u32 len = size - off < sizeof(tmp) ? size - off : sizeof(tmp);
    readChunk(type, off, tmp, len);
    crc = crcUpdate(crc, tmp, len);
  }
  if (type == SAVE_FLASH_128K) {
    flashBank(0);
    currentBank = 0;
  }
  return ~crc;
}

// ===========================================================================
// Serial (Multi-Play slave)
// ===========================================================================

static void serialIsr(void) {
  u16 req = R_SIOMULTI0;
  u32 size = servedSize;
  if (req == CMD_HELLO) {
    helloSeen = true;
    R_SIOMLT_SEND = size ? RPL_HELLO : RPL_BUSY;
  } else if (req < PAGE_SIZE) {
    u32 addr = page * PAGE_SIZE + req;
    u8 value = addr < size ? served[addr] : 0xFF;
    R_SIOMLT_SEND = (u16)(((req & 0x7F) << 8) | value);
    lastRequest = addr;
  } else if ((req & 0xFF00) == CMD_PAGE) {
    page = req & 0xFF;
    R_SIOMLT_SEND = (u16)(RPL_PAGE | (req & 0xFF));
  } else if (req == CMD_DONE) {
    done = true;
    R_SIOMLT_SEND = RPL_DONE;
  } else {
    R_SIOMLT_SEND = RPL_IDLE;
  }
}

static const char* typeName(int type) {
  switch (type) {
    case SAVE_SRAM_32K: return "SRAM 32 KB";
    case SAVE_FLASH_64K: return "Flash 64 KB";
    case SAVE_FLASH_128K: return "Flash 128 KB";
    case SAVE_EEPROM_512: return "EEPROM 512 B";
    case SAVE_EEPROM_8K: return "EEPROM 8 KB";
  }
  return "none found";
}

int main(void) {
  // isr_master_nest, serial first: see payload/source/main.c and
  // docs/PROTOCOL.md (a serial IRQ together with VBlank must not get lost).
  irq_init(isr_master_nest);
  irq_add(II_VBLANK, NULL);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));
  tte_erase_screen();
  tte_set_pos(0, 0);
  tte_write("Save Dumper v0.4.1 payload\n(read only)\n\n");

  // Answer the Pocket right away ("busy"), so it knows the GBA is alive.
  R_RCNT = 0;
  R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200;
  R_SIOMLT_SEND = RPL_BUSY;
  irq_set(II_SERIAL, serialIsr, 0);   // slot 0 = highest priority
  R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200 | SIOCNT_IRQ;

  // Wait for a cartridge. Recommended: insert it BEFORE switching the GBA on
  // and hold START + SELECT while switching on (no hot swap needed).
  bool headerOk = cartHeaderOk();
  if (!headerOk) {
    tte_write("No cartridge found.\n\nSwitch the GBA off, insert\nthe cartridge, then hold\nSTART + SELECT while\nswitching it on.\n");
    // Diagnostics: show what the GBA actually reads from the cartridge bus.
    // Without a cartridge ("open bus") the halfwords count up (0x0050,
    // 0x0051, ... at 0xA0); with a cartridge the title and code appear.
    u32 frame = 0;
    while (!headerOk) {
      VBlankIntrWait();
      headerOk = cartHeaderOk();
      if (frame++ % 30 == 0) {
        char hex[9];
        tte_set_pos(0, 8 * 11);
        tte_write("Read at 0xA0:\n");
        for (int i = 0; i < 4; i++) {
          hex32(hex, ROM32[(0xA0 >> 2) + i]);
          tte_write(hex);
          tte_write(i == 3 ? "\n" : " ");
        }
        char t[17];
        for (int i = 0; i < 16; i++) {
          u8 ch = ROM8[0xA0 + i];
          t[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '.';
        }
        t[16] = '\0';
        tte_write(t);
        u8 sum = 0;
        for (u32 i = 0xA0; i <= 0xBC; i++)
          sum += ROM8[i];
        hex32(hex, ((u32)ROM8[0xB2] << 16) | ((u32)ROM8[0xBD] << 8) | (u8)(0 - (0x19 + sum)));
        tte_write("\nB2/BD/sum: ");
        tte_write(&hex[2]);
        tte_write("  ");
      }
    }
    // Give the contacts a moment to settle.
    for (int f = 0; f < 60; f++)
      VBlankIntrWait();
    tte_erase_screen();
    tte_set_pos(0, 0);
    tte_write("Save Dumper v0.4.1 payload\n(read only)\n\n");
  }

  R_WAITCNT = 0x4317;   // the usual game setting: faster ROM reads

  u8* info = served;
  for (u32 i = 0; i < INFO_SIZE; i++)
    info[i] = 0;
  info[0] = 'P';
  info[1] = 'G';
  info[2] = 'S';
  info[3] = 'I';
  info[6] = 1;
  for (u32 i = 0; i < 20; i++)
    info[20 + i] = ROM8[0xA0 + i];

  char title[13];
  for (int i = 0; i < 12; i++) {
    u8 ch = info[20 + i];
    title[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : ' ';
  }
  title[12] = '\0';
  char code[5] = {(char)info[32], (char)info[33], (char)info[34], (char)info[35], '\0'};
  tte_write("Game: ");
  tte_write(title);
  tte_write("\nCode: ");
  tte_write(code);
  tte_write("\n\nSearching save type...\n");

  u32 rsize = romSize();
  put32(&info[16], rsize);
  int type = detectSaveType(rsize, &info[40]);
  if (type == SAVE_EEPROM_8K)
    type = (int)eepromSizeTest();
  u32 size = saveSizeOf(type);
  info[4] = (u8)type;
  put32(&info[8], size);

  tte_write("Save: ");
  tte_write(typeName(type));
  tte_write("\n");

  u32 crc = 0;
  bool same = true;
  if (size) {
    tte_write("Reading (2x)...\n");
    readSave(type, &served[INFO_SIZE], size);
    crc = ~crcUpdate(0xFFFFFFFF, &served[INFO_SIZE], size);
    u32 crc2 = readSaveCrc(type, size);
    same = crc == crc2;
    char hex[9];
    hex32(hex, crc);
    tte_write("CRC32: ");
    tte_write(hex);
    tte_write(same ? "\nBoth reads identical.\n" : "\nREADS DIFFER! Check the\ncartridge contacts.\n");
  }
  info[5] = same ? 1 : 0;
  put32(&info[12], crc);

  servedSize = INFO_SIZE + size;   // from now on HELLO is answered with READY
  tte_write("\nWaiting for Pocket...\n");

  bool helloShown = false;
  u32 lastShown = 0xFFFFFFFF;
  while (true) {
    VBlankIntrWait();
    if (helloSeen && !helloShown) {
      tte_write("Connected. Sending...\n");
      helloShown = true;
    }
    if (helloShown && !done) {
      u32 pct = (lastRequest + 1) * 100 / servedSize;
      if (pct > 100)
        pct = 100;
      if (pct != lastShown) {
        tte_set_pos(0, 8 * 14);
        tte_write("Progress: ");
        char p[4] = {(char)('0' + (pct / 100) % 10), (char)('0' + (pct / 10) % 10),
                     (char)('0' + pct % 10), '\0'};
        tte_write(p);
        tte_write("%");
        lastShown = pct;
      }
    }
    if (done) {
      tte_set_pos(0, 8 * 14);
      tte_write("Progress: 100%");
      tte_set_pos(0, 8 * 16);
      tte_write("Done! Check the Pocket.\nYou can switch off this GBA.");
      while (true)
        VBlankIntrWait();
    }
  }
}
