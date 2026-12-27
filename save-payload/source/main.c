// Save dumper payload: runs on a real GBA (sent by multiboot) with a game
// cartridge inserted. It reads the cartridge's save memory and serves it to
// the link master byte by byte. See docs/SAVE-DUMPER.md.
//
// Reading (backup) changes nothing on the cartridge. What it sends:
//   - EEPROM read requests (they start with the bits "11"),
//   - for Flash: the chip ID command (which games send too) and, for
//     128 KiB Flash, the bank switch command. The ID command is sent before
//     anything else, so a "Flash" game on a reproduction cartridge that
//     really has SRAM is recognised: the three bytes the command wrote into
//     the SRAM are put back right away, and no bank switch is ever sent to it.
// SRAM is only read.
//
// Writing happens ONLY after the host sent the whole new save, its CRC32
// matched, and the host sent the COMMIT command (after the user confirmed
// on the Pocket). The host has a backup of the old save at that point.
// After writing, the save is read back and compared.
//
// The cartridge check (only when the host asks for it) sends "who are you"
// commands to the chip with the game, see cartcheck.c.
//
// Save type detection (ID strings in the ROM), the EEPROM read packets and the
// EEPROM size test follow FIX94's gba-link-cable-dumper, libSave.c (MIT,
// https://github.com/FIX94/gba-link-cable-dumper, originally SendSave by
// Chishm). See third_party/licenses/FIX94-gba-link-cable-dumper.txt.

#include <tonc.h>

#include "cartcheck.h"
#include "compare.h"
#include "ui.h"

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
// Write mode (host -> GBA), see docs/SAVE-DUMPER.md
#define CMD_WPAGE   0x9000   // 0x9000 | page: following data goes to this 4 KiB page
#define RPL_WPAGE   0x9000   // echo
#define CMD_WDATA   0x4000   // 0x4000 | (tag << 8) | byte, tag = position & 0x3F
#define RPL_WERR    0x3EEE   // data byte out of order (lost transfer)
#define CMD_WCRC    0xE000   // 0xE000 | (k << 8) | byte k of the CRC32 (k = 0..3)
#define CMD_COMMIT  0xE5A5   // write the received save to the cartridge
#define CMD_STATUS  0xE700   // reply 0xE700 | write state
#define RPL_STATUS  0xE700
// Fast mode (v0.6.0): the GBA sends the save in Normal mode after the cable
// has been turned around, see fast.iwram.c
#define CMD_FAST    0xFA57   // answer: same value
// Fast write (v0.7.0): the Pocket sends the new save in Normal mode, the
// cable stays as it is, see fast.iwram.c
#define CMD_FWRITE  0xFA5B   // answer: same value; then we listen in Normal mode
#define CMD_FQUERY  0x8800   // 0x8800 | page: did page arrive complete?
#define RPL_FQ_OK   0x0080   // answer 0x8800 | page, | 0x80 if it did
// Cartridge check (v0.9.0): is it a copy? Answer 0xE800 | result, result = 0
// until the check is done
#define CMD_CHECK   0xE800
#define CHECK_DONE  0x80
#define CHECK_ROM   0x01     // the game is on a chip that can be rewritten
#define CHECK_LOGO  0x02     // the logo in the header is not the usual one
#define CHECK_SAVE  0x04     // the save memory is not what the game expects
#define CHECK_NOSAVE 0x08    // no save memory found, or a Flash chip we do not know
// Compare (v0.10.0): the Pocket sent its save like for a write, but nothing is
// written: we look into both saves. 0xE900 | what will happen with them (CMP_JUST_LOOK,
// ...); answer 0xE900 until it is done, then CMP_READY, or CMP_FAILED if the save
// arrived damaged. The result is read as page CMP_PAGE.
#define CMD_COMPARE 0xE900
#define CMP_READY   0x80
#define CMP_FAILED  0xC0
#define CMP_PAGE    0x3F

// Write state (low byte of RPL_STATUS). 0..100 = progress in percent.
#define WS_IDLE        0xF0   // nothing written (yet)
#define WS_OK          0xF1   // written and verified
#define WS_CRC         0xF2   // received data does not match the CRC: refused
#define WS_ERASE       0xF3   // Flash erase failed
#define WS_PROGRAM     0xF4   // Flash / EEPROM program failed (timeout)
#define WS_VERIFY      0xF5   // read back differs
#define WS_UNSUPPORTED 0xF6   // this save memory cannot be written by this tool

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
  SAVE_SRAM_64K = 6,   // "Flash" game on a reproduction cartridge with SRAM
};

// Chip class (info block byte 58)
enum {
  CHIP_NA = 0,          // SRAM / EEPROM game: no ID to read
  CHIP_FLASH = 1,       // Flash chip with a known ID
  CHIP_FLASH_UNKNOWN = 2,
  CHIP_SRAM_REPRO = 3,  // Flash ID string in the ROM, but the chip is SRAM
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
//  56  Flash ID: manufacturer (byte 56), device (byte 57); 0 if none
//  58  chip class (enum above)
//  59  1 = this tool can write this save memory
//  60  reserved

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

// Write mode. The new save is received into the save area of `served`
// (the backup there has already been sent to the host by then).
static volatile u32 wPage = 0;
static volatile u32 wPos = 0;
static volatile bool wStarted = false;
static volatile u32 wCrc = 0;          // CRC32 announced by the host
static volatile bool commitRequested = false;
static volatile u8 wState = WS_IDLE;

static volatile bool checkRequested = false;
static volatile u8 checkResult = 0;

static volatile bool compareRequested = false;
static volatile u8 compareFor = 0;
static volatile u8 compareResult = 0;
static CmpSide sides[2];               // cartridge, Pocket
static u8 compareText[CMP_TEXT_SIZE];

// Fast mode: set when the host asks for it, cleared by the next page request
static volatile bool fastRequested = false;
// mGBA link test only: mGBA cannot turn the cable around, so the test skips
// the "do I have the small plug?" check by setting this (test/mgba-link).
__attribute__((used)) volatile u8 fastSkipPlugCheck = 0;

IWRAM_CODE void fastSend(const u8* data, u32 size, const u32* blockCrc);
IWRAM_CODE u32 fastReceive(u8* dst, u32 size, u8* blockOk);

// Fast write: 1 = CMD_FWRITE seen, 2 = its answer went out (the next
// transfer), main() switches to Normal mode now
static volatile u8 fwArm = 0;
static u8 blockOk[SAVE_MAX / 1024];
static volatile u8 pageOk[SAVE_MAX / PAGE_SIZE];
static char fastLine[16] = "";   // result of the fast write, shown until the end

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

// Reads the EEPROM with and without a request, see eepromState()
#define ABSENT_BLOCKS 64
static int eepromCheck(int type) {
  static u8 blocks[ABSENT_BLOCKS * 8];
  u8 idle[8] = {0};
  u16 raw[68];
  for (u32 i = 0; i < ABSENT_BLOCKS; i++)
    eepromReadBlock(i, type == SAVE_EEPROM_512 ? 6 : 14, &blocks[i * 8]);
  u32 ime = REG_IME;
  REG_IME = 0;
  eepromDma((const void*)EEPROM_ADDR, raw, 68);
  REG_IME = ime;
  for (int i = 0; i < 64; i++)
    idle[i >> 3] |= (u8)((raw[4 + i] & 1) << (7 - (i & 7)));
  return eepromState(idle, blocks, ABSENT_BLOCKS);
}

// EEPROM write: request "1 0" + address + 64 data bits MSB first + "0".
// Then the chip is busy (reads 0) until the write is done (reads 1).
static bool eepromWriteBlock(u32 block, u32 addrBits, const u8* src) {
  u16 packet[2 + 14 + 64 + 1];
  u32 n = 0;
  packet[n++] = 1;
  packet[n++] = 0;
  for (int b = (int)addrBits - 1; b >= 0; b--)
    packet[n++] = (block >> b) & 1;
  for (int byte = 0; byte < 8; byte++)
    for (int bit = 7; bit >= 0; bit--)
      packet[n++] = (src[byte] >> bit) & 1;
  packet[n++] = 0;

  u32 ime = REG_IME;
  REG_IME = 0;
  eepromDma(packet, (void*)EEPROM_ADDR, n);
  REG_IME = ime;

  // About 6-10 ms per block on real chips. Generous timeout.
  for (u32 t = 0; t < 400000; t++) {
    if (*(vu16*)EEPROM_ADDR & 1)
      return true;
  }
  return false;
}

// ===========================================================================
// Flash
// ===========================================================================

static void flashCmd(u8 cmd) {
  SRAM8[0x5555] = 0xAA;
  SRAM8[0x2AAA] = 0x55;
  SRAM8[0x5555] = cmd;
}

static void flashBank(u32 bank) {
  flashCmd(0xB0);
  SRAM8[0x0000] = (u8)bank;
}

static u8 flashMfg = 0, flashDev = 0;
static int chipClass = CHIP_NA;

// Known chips (GBATEK "GBA Cart Backup Flash ROM"): manufacturer, device, size
static u32 flashChipSize(u8 mfg, u8 dev) {
  if (mfg == 0xBF && dev == 0xD4) return 0x10000;   // SST
  if (mfg == 0x1F && dev == 0x3D) return 0x10000;   // Atmel (128-byte pages)
  if (mfg == 0x32 && dev == 0x1B) return 0x10000;   // Panasonic
  if (mfg == 0xC2 && dev == 0x1C) return 0x10000;   // Macronix 64K
  if (mfg == 0xC2 && dev == 0x09) return 0x20000;   // Macronix 128K
  if (mfg == 0x62 && dev == 0x13) return 0x20000;   // Sanyo 128K
  return 0;
}

static void delayLoops(u32 n) {
  for (vu32 i = 0; i < n; i++)
    ;
}

// Sends the Flash ID command, BEFORE anything else touches the chip.
// A real Flash chip shows its ID and keeps its data. SRAM just stores the
// bytes of the command (0x55 at 0x2AAA, 0x90 at 0x5555): then we know it is
// SRAM and put the two old bytes back.
static void flashProbe(void) {
  u8 old2 = SRAM8[0x2AAA];
  u8 old5 = SRAM8[0x5555];
  u32 ime = REG_IME;
  REG_IME = 0;
  flashCmd(0x90);
  delayLoops(2000);
  u8 m = SRAM8[0x0000];
  u8 d = SRAM8[0x0001];
  u8 r2 = SRAM8[0x2AAA];
  u8 r5 = SRAM8[0x5555];
  flashCmd(0xF0);   // leave ID mode
  delayLoops(2000);
  REG_IME = ime;

  // The SRAM test comes first: mistaking SRAM for Flash would send erase and
  // bank commands into the save, mistaking Flash for SRAM only makes the
  // plain writes fail (a Flash chip ignores them) and the verify catch it.
  if (r2 == 0x55 && r5 == 0x90) {
    SRAM8[0x2AAA] = old2;   // the exit command wrote 0x55 / 0xF0 there
    SRAM8[0x5555] = old5;
    chipClass = CHIP_SRAM_REPRO;
  } else if (flashChipSize(m, d)) {
    flashMfg = m;
    flashDev = d;
    chipClass = CHIP_FLASH;
    if (m == 0xC2) {
      SRAM8[0x0000] = 0xF0;   // Macronix also wants a plain reset
      delayLoops(2000);
    }
  } else {
    flashMfg = m;
    flashDev = d;
    chipClass = CHIP_FLASH_UNKNOWN;
  }
  // Re-read after the exit: SRAM must hold what we put back.
  if (chipClass == CHIP_SRAM_REPRO &&
      (SRAM8[0x2AAA] != old2 || SRAM8[0x5555] != old5))
    chipClass = CHIP_FLASH_UNKNOWN;   // should not happen; do not write
}

// SRAM on a reproduction cartridge: 32 KiB chips repeat every 32 KiB.
static int sramReproType(void) {
  for (u32 i = 0; i < 0x8000; i++)
    if (SRAM8[i] != SRAM8[0x8000 + i])
      return SAVE_SRAM_64K;
  return SAVE_SRAM_32K;
}

// Waits until the byte at `off` reads `value` (Flash "data polling").
static bool flashWaitFor(u32 off, u8 value, u32 loops) {
  for (u32 n = 0; n < loops; n++)
    if (SRAM8[off] == value)
      return true;
  return false;
}

// Erases one 4 KiB sector of the current bank and checks it is empty.
static bool flashEraseSector(u32 sector) {
  for (int tries = 0; tries < 3; tries++) {
    u32 ime = REG_IME;
    REG_IME = 0;
    flashCmd(0x80);
    SRAM8[0x5555] = 0xAA;
    SRAM8[0x2AAA] = 0x55;
    SRAM8[sector] = 0x30;
    REG_IME = ime;
    bool ok = flashWaitFor(sector, 0xFF, 3000000);
    if (ok) {
      for (u32 i = 0; i < 0x1000; i++)
        if (SRAM8[sector + i] != 0xFF) {
          ok = false;
          break;
        }
    }
    if (ok)
      return true;
    flashCmd(0xF0);   // terminate (Sanyo needs this after a timeout)
    delayLoops(2000);
  }
  return false;
}

static bool flashProgramByte(u32 off, u8 value) {
  if (value == 0xFF)
    return true;   // erased bytes are already 0xFF
  for (int tries = 0; tries < 3; tries++) {
    u32 ime = REG_IME;
    REG_IME = 0;
    flashCmd(0xA0);
    SRAM8[off] = value;
    REG_IME = ime;
    if (flashWaitFor(off, value, 100000))
      return true;
    flashCmd(0xF0);
    delayLoops(2000);
  }
  return false;
}

// Atmel: no erase command; a 128-byte page is erased and written at once.
static bool atmelWritePage(u32 off, const u8* src) {
  for (int tries = 0; tries < 3; tries++) {
    u32 ime = REG_IME;
    REG_IME = 0;
    flashCmd(0xA0);
    for (u32 i = 0; i < 128; i++)
      SRAM8[off + i] = src[i];
    REG_IME = ime;
    if (flashWaitFor(off + 127, src[127], 1000000)) {
      bool same = true;
      for (u32 i = 0; i < 128; i++)
        if (SRAM8[off + i] != src[i]) {
          same = false;
          break;
        }
      if (same)
        return true;
    }
  }
  return false;
}

// ===========================================================================
// Reading the save
// ===========================================================================

static u32 saveSizeOf(int type) {
  switch (type) {
    case SAVE_SRAM_32K: return 0x8000;
    case SAVE_FLASH_64K: return 0x10000;
    case SAVE_SRAM_64K: return 0x10000;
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
    case SAVE_SRAM_64K:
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
// Writing the save (only after COMMIT, see main)
// ===========================================================================

static bool canWrite(int type) {
  switch (type) {
    case SAVE_SRAM_32K:
    case SAVE_SRAM_64K:
    case SAVE_EEPROM_512:
    case SAVE_EEPROM_8K:
      return true;
    case SAVE_FLASH_64K:
    case SAVE_FLASH_128K:
      // Only chips we know, and only if the chip size fits the game.
      return chipClass == CHIP_FLASH &&
             flashChipSize(flashMfg, flashDev) == saveSizeOf(type);
  }
  return false;
}

static void setProgress(u32 done_, u32 total) {
  u32 pct = done_ * 100 / total;
  wState = (u8)(pct > 100 ? 100 : pct);
  uiBar(pct);
}

// Writes `size` bytes from src. Returns a WS_ code.
static u8 writeSave(int type, const u8* src, u32 size) {
  switch (type) {
    case SAVE_SRAM_32K:
    case SAVE_SRAM_64K:
      for (u32 i = 0; i < size; i++) {
        SRAM8[i] = src[i];
        if ((i & 0xFFF) == 0)
          setProgress(i, size);
      }
      return WS_OK;
    case SAVE_EEPROM_512:
    case SAVE_EEPROM_8K: {
      u32 bits = type == SAVE_EEPROM_512 ? 6 : 14;
      for (u32 i = 0; i < size; i += 8) {
        if (!eepromWriteBlock(i >> 3, bits, &src[i]))
          return WS_PROGRAM;
        setProgress(i, size);
      }
      return WS_OK;
    }
    case SAVE_FLASH_64K:
    case SAVE_FLASH_128K: {
      bool atmel = flashMfg == 0x1F;
      for (u32 a = 0; a < size; a += 0x1000) {
        u32 bank = a >> 16;
        if (type == SAVE_FLASH_128K && (a & 0xFFFF) == 0)
          flashBank(bank);
        u32 off = a & 0xFFFF;
        if (atmel) {
          for (u32 p = 0; p < 0x1000; p += 128)
            if (!atmelWritePage(off + p, &src[a + p]))
              return WS_PROGRAM;
        } else {
          if (!flashEraseSector(off))
            return WS_ERASE;
          for (u32 i = 0; i < 0x1000; i++)
            if (!flashProgramByte(off + i, src[a + i]))
              return WS_PROGRAM;
        }
        setProgress(a, size);
      }
      if (type == SAVE_FLASH_128K)
        flashBank(0);
      return WS_OK;
    }
  }
  return WS_UNSUPPORTED;
}

// Reads the save back and compares it with src.
static bool verifySave(int type, const u8* src, u32 size) {
  static u8 tmp[256];
  bool same = true;
  currentBank = -1;
  for (u32 off = 0; off < size && same; off += sizeof(tmp)) {
    u32 len = size - off < sizeof(tmp) ? size - off : sizeof(tmp);
    readChunk(type, off, tmp, len);
    for (u32 i = 0; i < len; i++)
      if (tmp[i] != src[off + i]) {
        same = false;
        break;
      }
  }
  if (type == SAVE_FLASH_128K) {
    flashBank(0);
    currentBank = 0;
  }
  return same;
}

// ===========================================================================
// Serial (Multi-Play slave)
// ===========================================================================

static void serialIsr(void) {
  u16 req = R_SIOMULTI0;
  u32 size = servedSize;
  if (fwArm == 1 && req != CMD_FWRITE)
    fwArm = 2;
  if (req == CMD_HELLO) {
    helloSeen = true;
    R_SIOMLT_SEND = size ? RPL_HELLO : RPL_BUSY;
  } else if (req < PAGE_SIZE && page == CMP_PAGE) {
    R_SIOMLT_SEND = (u16)(((req & 0x7F) << 8) | compareText[req % CMP_TEXT_SIZE]);
  } else if (req < PAGE_SIZE) {
    u32 addr = page * PAGE_SIZE + req;
    u8 value = addr < size ? served[addr] : 0xFF;
    R_SIOMLT_SEND = (u16)(((req & 0x7F) << 8) | value);
    lastRequest = addr;
  } else if (req == CMD_FAST) {
    fastRequested = true;
    R_SIOMLT_SEND = CMD_FAST;
  } else if ((req & 0xFF00) == CMD_PAGE) {
    page = req & 0xFF;
    fastRequested = false;   // the Pocket chose the normal way
    R_SIOMLT_SEND = (u16)(RPL_PAGE | (req & 0xFF));
  } else if (req == CMD_FWRITE) {
    if (size && wState == WS_IDLE && !commitRequested) {
      fwArm = 1;
      R_SIOMLT_SEND = CMD_FWRITE;
    } else {
      R_SIOMLT_SEND = RPL_IDLE;
    }
  } else if ((req & 0xFF60) == CMD_FQUERY) {
    u32 p = req & 0x1F;
    R_SIOMLT_SEND = (u16)(CMD_FQUERY | p | (pageOk[p] ? RPL_FQ_OK : 0));
  } else if (req == CMD_DONE) {
    done = true;
    R_SIOMLT_SEND = RPL_DONE;
  } else if ((req & 0xC000) == CMD_WDATA) {
    // One byte of the new save. The tag proves no transfer got lost.
    u32 tag = (req >> 8) & 0x3F;
    u32 addr = wPage * PAGE_SIZE + wPos;
    if (wStarted && tag == (wPos & 0x3F) && wPos < PAGE_SIZE && addr < SAVE_MAX &&
        wState == WS_IDLE && !commitRequested) {
      served[INFO_SIZE + addr] = (u8)req;
      wPos++;
      R_SIOMLT_SEND = req;   // echo
    } else {
      R_SIOMLT_SEND = RPL_WERR;
    }
  } else if ((req & 0xFFE0) == CMD_WPAGE) {
    if (wState == WS_IDLE && !commitRequested) {
      wPage = req & 0x1F;
      wPos = 0;
      wStarted = true;
    }
    R_SIOMLT_SEND = req;
  } else if (req >= CMD_WCRC && req < CMD_WCRC + 0x400) {
    u32 k = (req >> 8) & 3;
    if (!commitRequested)
      wCrc = (wCrc & ~(0xFFu << (8 * k))) | ((u32)(req & 0xFF) << (8 * k));
    R_SIOMLT_SEND = req;
  } else if (req == CMD_COMMIT) {
    if (wStarted)
      commitRequested = true;
    R_SIOMLT_SEND = (u16)(RPL_STATUS | wState);
  } else if (req == CMD_STATUS) {
    R_SIOMLT_SEND = (u16)(RPL_STATUS | wState);
  } else if (req == CMD_CHECK) {
    if (size)
      checkRequested = true;
    R_SIOMLT_SEND = (u16)(CMD_CHECK | checkResult);
  } else if ((req & 0xFFFC) == CMD_COMPARE) {
    if (wStarted && !commitRequested && !compareRequested) {
      compareFor = req & 3;
      compareRequested = true;
    }
    R_SIOMLT_SEND = (u16)(CMD_COMPARE | compareResult);
  } else {
    R_SIOMLT_SEND = RPL_IDLE;
  }
}

// Signs of a copy, see CHECK_...
static u8 checkCartridge(int type) {
  u8 r = CHECK_DONE;
  u32 ime = REG_IME;
  REG_IME = 0;
  if (romIsRewritable())
    r |= CHECK_ROM;
  REG_IME = ime;
  if (!logoOk())
    r |= CHECK_LOGO;
  if (type == SAVE_NONE || chipClass == CHIP_FLASH_UNKNOWN)
    r |= CHECK_NOSAVE;
  else if (chipClass == CHIP_SRAM_REPRO ||
           (chipClass == CHIP_FLASH && flashChipSize(flashMfg, flashDev) != saveSizeOf(type)))
    r |= CHECK_SAVE;
  else if (type == SAVE_EEPROM_512 || type == SAVE_EEPROM_8K) {
    int state = eepromCheck(type);
    if (state == EEPROM_ABSENT)
      r |= CHECK_SAVE;
    else if (state == EEPROM_UNCLEAR)
      r |= CHECK_NOSAVE;
  }
  return r;
}

// Number without leading zeros, returns the end
static char* putNumber(char* p, u32 n) {
  if (n >= 100)
    *p++ = (char)('0' + (n / 100) % 10);
  if (n >= 10)
    *p++ = (char)('0' + (n / 10) % 10);
  *p++ = (char)('0' + n % 10);
  return p;
}

static const char* typeName(int type) {
  switch (type) {
    case SAVE_SRAM_32K: return "SRAM 32 KB";
    case SAVE_FLASH_64K: return "Flash 64 KB";
    case SAVE_FLASH_128K: return "Flash 128 KB";
    case SAVE_EEPROM_512: return "EEPROM 512 B";
    case SAVE_EEPROM_8K: return "EEPROM 8 KB";
    case SAVE_SRAM_64K: return "SRAM 64 KB";
  }
  return "No save memory";
}

static void showCrc(u32 crc) {
  char hex[9];
  hex32(hex, crc);
  uiText(COL_1, ROW_SAVE, "Save", MUTED);
  uiText(uiText(COL_2, ROW_SAVE, hex, INK) + 9, ROW_SAVE, "CRC32", MUTED);
}

static void showReads(bool same) {
  uiText(COL_1, ROW_CHECK, "Check", MUTED);
  uiText(COL_2, ROW_CHECK, same ? "Read twice, both the same" : "The two reads differ!", same ? GREEN : RED);
}

int main(void) {
  // isr_master_nest, serial first: see payload/source/main.c and
  // docs/PROTOCOL.md (a serial IRQ together with VBlank must not get lost).
  irq_init(isr_master_nest);
  irq_add(II_VBLANK, NULL);

  // Answer the Pocket right away ("busy"), so it knows the GBA is alive.
  R_RCNT = 0;
  R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200;
  R_SIOMLT_SEND = RPL_BUSY;
  irq_set(II_SERIAL, serialIsr, 0);   // slot 0 = highest priority
  R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200 | SIOCNT_IRQ;

  uiInit();
  uiScreen("Please wait");

  // Wait for a cartridge. Recommended: insert it BEFORE switching the GBA on
  // and hold START + SELECT while switching on (no hot swap needed).
  bool headerOk = cartHeaderOk();
  if (!headerOk) {
    uiFoot("No cartridge");
    uiText(COL_1, 38, "No cartridge found.", RED);
    uiText(COL_1, 54, "Switch the GBA off, put the game in.", INK);
    uiText(COL_1, 67, "Then hold START and SELECT and", INK);
    uiText(COL_1, 80, "switch the GBA on.", INK);
    // Diagnostics: show what the GBA actually reads from the cartridge bus.
    // Without a cartridge ("open bus") the halfwords count up (0x0050,
    // 0x0051, ... at 0xA0); with a cartridge the title and code appear.
    u32 frame = 0;
    u32 before[4] = {0, 0, 0, 0};
    while (!headerOk) {
      VBlankIntrWait();
      headerOk = cartHeaderOk();
      if (frame++ % 30 == 0) {
        u32 now[4];
        bool changed = false;
        for (int i = 0; i < 4; i++) {
          now[i] = ROM32[(0xA0 >> 2) + i];
          changed |= frame == 1 || now[i] != before[i];
          before[i] = now[i];
        }
        if (!changed)
          continue;
        char hex[9];
        uiClear(94, 132);
        int x = uiText(COL_1, 96, "Read at 0xA0: ", MUTED);
        for (int i = 0; i < 4; i++) {
          hex32(hex, now[i]);
          x = uiText(i == 1 ? COL_1 : x, i ? 108 : 96, hex, MUTED) + 4;
        }
        char t[17];
        for (int i = 0; i < 16; i++) {
          u8 ch = ROM8[0xA0 + i];
          t[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '.';
        }
        t[16] = '\0';
        u8 sum = 0;
        for (u32 i = 0xA0; i <= 0xBC; i++)
          sum += ROM8[i];
        hex32(hex, ((u32)ROM8[0xB2] << 16) | ((u32)ROM8[0xBD] << 8) | (u8)(0 - (0x19 + sum)));
        uiText(COL_1, ROW_2, t, MUTED);
        uiText(170, ROW_2, &hex[2], MUTED);   // B2, BD, checksum
      }
    }
    // Give the contacts a moment to settle.
    for (int f = 0; f < 60; f++)
      VBlankIntrWait();
    uiScreen("Please wait");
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
  uiGame(title, "Looking for the save");

  u32 rsize = romSize();
  put32(&info[16], rsize);
  int type = detectSaveType(rsize, &info[40]);
  if (type == SAVE_EEPROM_8K)
    type = (int)eepromSizeTest();
  if (type == SAVE_FLASH_64K || type == SAVE_FLASH_128K) {
    flashProbe();   // before any bank switch, see the top of this file
    if (chipClass == CHIP_SRAM_REPRO)
      type = sramReproType();
  }
  info[56] = flashMfg;
  info[57] = flashDev;
  info[58] = (u8)chipClass;
  info[59] = canWrite(type) ? 1 : 0;
  u32 size = saveSizeOf(type);
  info[4] = (u8)type;
  put32(&info[8], size);

  uiGame(title, typeName(type));
  if (chipClass == CHIP_SRAM_REPRO)
    uiText(COL_1, ROW_NOTE, "Reproduction cartridge with SRAM", MUTED);
  else if (chipClass == CHIP_FLASH_UNKNOWN)
    uiText(COL_1, ROW_NOTE, "Unknown Flash chip", MUTED);

  u32 crc = 0;
  bool same = true;
  if (size) {
    uiLines("Reading the save", INK, "Two times, to be safe.", MUTED);
    readSave(type, &served[INFO_SIZE], size);
    crc = ~crcUpdate(0xFFFFFFFF, &served[INFO_SIZE], size);
    u32 crc2 = readSaveCrc(type, size);
    same = crc == crc2;
    showCrc(crc);
    showReads(same);
  }
  bool minish = info[32] == 'B' && info[33] == 'Z' && info[34] == 'M';
  cmpRead(&sides[0], &served[INFO_SIZE], size, minish);   // before a new save arrives there
  info[5] = same ? 1 : 0;
  put32(&info[12], crc);

  servedSize = INFO_SIZE + size;   // from now on HELLO is answered with READY
  if (!size)
    uiLines("No game save found.", RED, "Look at the Pocket now.", MUTED);
  else if (!same)
    uiLines("Please clean the contacts.", RED, "Look at the Pocket now.", MUTED);
  else
    uiLines("Everything is ready.", INK, "Look at the Pocket now.", MUTED);
  uiFoot("Waiting for the Pocket");

  bool helloShown = false;
  bool fastShown = false;
  int barShows = 0;   // 1 = sending, 2 = receiving
  static u32 blockCrc[SAVE_MAX / 1024];
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (fastRequested && !fastShown) {
      fastShown = true;
      uiScreen("");
      uiTurn();
      uiFootA("Cable is turned");
      for (u32 b = 0; b * 1024 < size; b++) {
        u32 len = size - b * 1024 < 1024 ? size - b * 1024 : 1024;
        blockCrc[b] = ~crcUpdate(0xFFFFFFFF, &served[INFO_SIZE + b * 1024], len);
      }
    }
    if (fastShown && !fastRequested) {
      // The Pocket asked for a page: it chose the normal (slow) way.
      fastShown = false;
      uiScreen("Connected");
      uiGame(title, typeName(type));
      showCrc(crc);
      showReads(same);
      barShows = 0;
    }
    if (fastShown && key_hit(KEY_A)) {
      // Multi-Play: SI reads 0 only on the device with the small plug.
      if ((R_SIOCNT & 0x0004) && !fastSkipPlugCheck) {
        uiClear(116, 134);
        uiText(COL_1, ROW_2, "The small plug is not in this GBA.", RED);
      } else {
        REG_IE &= ~IRQ_SERIAL;
        R_SIOCNT = 0;
        uiScreen("Please wait");
        uiGame(title, typeName(type));
        uiLines("Sending the save", INK, "Three times, to be safe.", MUTED);
        REG_IME = 0;
        fastSend(&served[INFO_SIZE], size, blockCrc);
        REG_IME = 1;
        uiLines("Sent. Look at the Pocket now.", GREEN, "You can switch off this GBA.", INK);
        uiFoot("Finished");
        while (true)
          VBlankIntrWait();
      }
    }
    if (fwArm == 2) {
      // Fast write: listen in Normal mode, then back to Multi-Play
      fwArm = 0;
      // (little to draw: the Pocket starts to send after 50 ms)
      uiClear(ROW_1, 134);
      uiText(COL_1, ROW_1, "Receiving a save", INK);
      REG_IE &= ~IRQ_SERIAL;
      REG_IME = 0;
      R_SIOCNT = 0;
      for (u32 b = 0; b < SAVE_MAX / 1024; b++)
        blockOk[b] = 0;
      u32 blocks = (size + 1023) / 1024;
      u32 good = fastReceive(&served[INFO_SIZE], size, blockOk);
      for (u32 p = 0; p < SAVE_MAX / PAGE_SIZE; p++) {
        u8 ok = p * PAGE_SIZE < size;
        for (u32 b = p * 4; b < p * 4 + 4 && b < blocks; b++)
          if (!blockOk[b])
            ok = 0;
        pageOk[p] = ok;
      }
      wStarted = true;
      R_RCNT = 0;
      R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200;
      R_SIOMLT_SEND = RPL_IDLE;
      R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200 | SIOCNT_IRQ;
      REG_IF = IRQ_SERIAL;
      REG_IE |= IRQ_SERIAL;
      REG_IME = 1;
      char* f = putNumber(fastLine, good);
      for (const char* c = " of "; *c; c++)
        *f++ = *c;
      f = putNumber(f, blocks);
      for (const char* c = " KB"; *c; c++)
        *f++ = *c;
      *f = '\0';
      barShows = 0;
    }
    if (helloSeen && !helloShown) {
      uiFoot("Connected");
      helloShown = true;
    }
    if (checkRequested && !checkResult) {
      u8 r = checkCartridge(type);
      bool copy = r & (CHECK_ROM | CHECK_LOGO | CHECK_SAVE);
      uiLines(copy ? "This is probably a copy." : "No signs of a copy found.", copy ? RED : GREEN,
              "Look at the Pocket now.", INK);
      uiFoot("Finished");
      checkResult = r;
    }
    if (compareRequested && !compareResult) {
      u32 crcNew = ~crcUpdate(0xFFFFFFFF, &served[INFO_SIZE], size);
      if (crcNew == wCrc) {
        cmpRead(&sides[1], &served[INFO_SIZE], size, minish);
        cmpText(compareText, sides, minish, crcNew == crc, compareFor);
      }
      uiLines("Nothing was changed.", INK, "Look at the Pocket now.", INK);
      barShows = 2;
      compareResult = crcNew == wCrc ? CMP_READY : CMP_FAILED;
    }
    // Progress of a transfer byte by byte
    bool receiving = wStarted && !commitRequested && !compareRequested && (wPage || wPos);
    if (receiving || (helloShown && !done && !wStarted && !fastShown && lastRequest >= INFO_SIZE)) {
      int what = receiving ? 2 : 1;
      if (barShows != what) {
        uiClear(ROW_1 - 4, 134);
        uiBarStart(ROW_1, receiving ? "Receiving a save" : "Sending the save");
        barShows = what;
      }
      uiBar(receiving ? (wPage * PAGE_SIZE + wPos) * 100 / (size ? size : 1)
                      : (lastRequest + 1) * 100 / servedSize);
    }
    if (commitRequested && wState == WS_IDLE) {
      // The host confirmed: the user pressed the write keys on the Pocket.
      u32 crcNew = ~crcUpdate(0xFFFFFFFF, &served[INFO_SIZE], size);
      const char* result;
      uiScreen("Please wait");
      uiGame(title, typeName(type));
      if (!size || !canWrite(type)) {
        wState = WS_UNSUPPORTED;
        result = "This memory is not writable.";
      } else if (crcNew != wCrc) {
        wState = WS_CRC;
        result = "The save arrived damaged.";
      } else {
        wState = 0;
        uiLines("Do not switch off.", RED, "Do not touch the cartridge.", RED);
        uiBarStart(70, "Writing the cartridge");
        u8 r = writeSave(type, &served[INFO_SIZE], size);
        if (r == WS_OK) {
          uiBarStart(70, "Checking the cartridge");
          uiBar(100);
          wState = 100;
          r = verifySave(type, &served[INFO_SIZE], size) ? WS_OK : WS_VERIFY;
        }
        wState = r;
        result = r == WS_OK        ? "Written and checked: OK"
                 : r == WS_ERASE   ? "Erasing failed."
                 : r == WS_PROGRAM ? "Writing failed."
                                   : "The cartridge is different.";
      }
      bool ok = wState == WS_OK;
      uiClear(62, 134);
      showCrc(crcNew);
      uiText(COL_1, ROW_CHECK, "Check", MUTED);
      uiText(COL_2, ROW_CHECK, result, ok ? GREEN : RED);
      if (fastLine[0])
        uiText(uiText(COL_1, ROW_NOTE, "Fast transfer: ", MUTED), ROW_NOTE, fastLine, MUTED);
      uiLines(ok ? "Done!" : wState == WS_CRC || wState == WS_UNSUPPORTED ? "Nothing was changed." : "It did not work.",
              ok ? GREEN : RED, "Look at the Pocket now.", INK);
      uiFoot("Finished");
    }
    if (done && commitRequested) {
      while (true)
        VBlankIntrWait();
    }
    if (done) {
      uiLines("Done! Look at the Pocket now.", GREEN, "You can switch off this GBA.", INK);
      uiFoot("Finished");
      while (true)
        VBlankIntrWait();
    }
  }
}
