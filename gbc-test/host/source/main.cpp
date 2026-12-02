// GBC boot ROM test, host: runs on the Analogue Pocket (openFPGA GBA core +
// free Cult-of-GBA BIOS).
//
// 1. You pick one of the 8 combinations of the test bits b3 b2 b1 of the
//    undocumented GBA register 0x04000800.
// 2. The host sends the payload by multiboot (same as the BIOS dumper). The
//    payload switches the GBA SP into GBC mode with that setting.
// 3. A small Game Boy program then sends GB memory 0x0000-0x08FF (where the
//    GBC boot ROM would be) over the link cable. The host listens in Normal
//    mode (8 bit) as slave; the GB program sends the clock. The host checks
//    the frames (gbc-test/common/frame.h) and stores the result for this combination in SRAM. SRAM keeps all 8
//    results, the Pocket writes it to a .sav file when the core is quit.
//
// See docs/GBC-BOOT-TEST.md.

#include <tonc.h>
#include <string.h>

#define LINK_CABLE_MULTIBOOT_ASYNC_DISABLE_NESTED_IRQ
#include "LinkCableMultiboot.hpp"
#include "payload_bin.h"   // generated from data/payload.bin (bin2o)
#include "frame.h"

#define TEST_VERSION "0.1.4"

extern "C" {
__attribute__((used, aligned(4))) const char saveTypeTag[] = "SRAM_V113";
}

LinkCableMultiboot::Async* linkCableMultibootAsync =
    new LinkCableMultiboot::Async();

constexpr u32 MB_MAX = 32 * 1024;
static u8 mbBuffer[MB_MAX] EWRAM_BSS __attribute__((aligned(4)));
static GbctParser parser EWRAM_BSS;
static u8 firstBody[GBCT_BODY_LEN] EWRAM_BSS;

constexpr u32 TEST_REG_DEFAULT = 0x0D000020;
constexpr u32 RECEIVE_TIMEOUT_MS = 120000;   // includes swapping the cable ends
constexpr u32 FRAMES_WANTED = 3;

// --- SRAM layout (32 KiB) ---------------------------------------------------
// 0x0000 + n*0x0C00   slot n (n = test bits 0..7):
//   +0x000  frame body (GBCT_BODY_LEN bytes, see frame.h)
//   +0xB00  "GBCT", +0xB04 status, +0xB05 variant, +0xB08 register value,
//           +0xB0C good frames, +0xB0E bad frames, +0xB10 bytes received,
//           +0xB14 non-zero bytes in 0x0000-0x08FF, +0xB18 CRC32 of them,
//           +0xB20 last 16 bytes received (diagnostics)
// 0x6000-0x7FEF  log (ASCII, zero terminated)
// 0x7FF0-0x7FF7  SRAM self-test
static vu8* const SRAM = (vu8*)0x0E000000;
constexpr u32 SLOT_SIZE = 0x0C00;
constexpr u32 META = 0x0B00;
constexpr u32 LOG_OFFSET = 0x6000;
constexpr u32 LOG_END = 0x7FF0;
constexpr u32 TEST_OFFSET = 0x7FF0;

enum Status : u8 {
  ST_EMPTY = 0,
  ST_OK = 1,          // FRAMES_WANTED good frames, all identical
  ST_DIFFER = 2,      // good frames, but they differ
  ST_FEW = 3,         // only some good frames before the timeout
  ST_NO_DATA = 4,     // no good frame at all
};

static bool sramOk = false;
static u32 logPos = LOG_OFFSET;
static bool logFull = false;

// ===========================================================================
// Time: timers 2+3 cascaded (16384 Hz) for ms, timer 0 for the byte gap
// ===========================================================================

static void timeStart() {
  REG_TM2CNT = 0;
  REG_TM3CNT = 0;
  REG_TM2D = 0;
  REG_TM3D = 0;
  REG_TM3CNT = TM_ENABLE | TM_CASCADE;
  REG_TM2CNT = TM_ENABLE | TM_FREQ_1024;
  REG_TM0CNT = 0;
  REG_TM0D = 0;
  REG_TM0CNT = TM_ENABLE | TM_FREQ_64;   // 262144 Hz, 3.8 us per tick
}

static u32 timeMs() {
  u16 hi1, lo, hi2;
  do {
    hi1 = REG_TM3D;
    lo = REG_TM2D;
    hi2 = REG_TM3D;
  } while (hi1 != hi2);
  return (u32)((((u64)hi1 << 16) | lo) * 1000 / 16384);
}

// ===========================================================================
// Text helpers
// ===========================================================================

static void fmtHex(char* out, u32 v, int digits) {
  static const char hex[] = "0123456789ABCDEF";
  for (int i = digits - 1; i >= 0; i--) {
    out[i] = hex[v & 0xF];
    v >>= 4;
  }
  out[digits] = '\0';
}

static const char* fmtNum(char* out, u32 v) {
  int i = 10;
  out[i] = '\0';
  do {
    out[--i] = (char)('0' + v % 10);
    v /= 10;
  } while (v && i > 0);
  return &out[i];
}

static void logRaw(const char* s) {
  if (!sramOk || logFull)
    return;
  while (*s) {
    if (logPos >= LOG_END - 16) {
      const char* full = "\n[LOG FULL]\n";
      for (const char* p = full; *p && logPos < LOG_END - 1; p++)
        SRAM[logPos++] = (u8)*p;
      SRAM[logPos] = 0;
      logFull = true;
      return;
    }
    SRAM[logPos++] = (u8)*s++;
  }
  SRAM[logPos] = 0;
}

static void logStart() {
  char num[11];
  const char* n = fmtNum(num, timeMs());
  logRaw("[");
  for (int pad = 7 - (int)strlen(n); pad > 0; pad--)
    logRaw(" ");
  logRaw(n);
  logRaw(" ms] ");
}
static void logS(const char* s) { logRaw(s); }
static void logN(u32 v) {
  char num[11];
  logRaw(fmtNum(num, v));
}
static void logH(u32 v, int digits = 4) {
  char out[9];
  fmtHex(out, v, digits);
  logRaw("0x");
  logRaw(out);
}
static void logEnd() { logRaw("\n"); }
static void logLine(const char* s) {
  logStart();
  logS(s);
  logEnd();
}

static void cls() {
  tte_erase_screen();
  tte_set_pos(0, 0);
}
static void print(const char* s) { tte_write(s); }
static void printNum(u32 v) {
  char num[11];
  tte_write(fmtNum(num, v));
}
static void printHex(u32 v, int digits) {
  char out[9];
  fmtHex(out, v, digits);
  tte_write(out);
}
static void printBits(u32 variant) {
  char b[4] = {(char)('0' + ((variant >> 2) & 1)), (char)('0' + ((variant >> 1) & 1)),
               (char)('0' + (variant & 1)), 0};
  tte_write(b);
}

static u32 crc32(const u8* data, u32 len) {
  u32 crc = 0xFFFFFFFF;
  for (u32 i = 0; i < len; i++) {
    crc ^= data[i];
    for (int k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return ~crc;
}

static void waitForKey(u16 key) {
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(key))
      return;
  }
}

static void fail(const char* msg) {
  logStart();
  logS("ERROR: ");
  logS(msg);
  logEnd();
  print("\n\nERROR: ");
  print(msg);
  print("\n\nSTART: back to the menu");
  waitForKey(KEY_START);
}

// ===========================================================================
// SRAM
// ===========================================================================

static bool sramSelfTest() {
  const u8 pattern[8] = {0x50, 0x47, 0xA5, 0x5A, 0x00, 0xFF, 0x12, 0x34};
  for (u32 i = 0; i < 8; i++)
    SRAM[TEST_OFFSET + i] = pattern[i];
  for (u32 i = 0; i < 8; i++)
    if (SRAM[TEST_OFFSET + i] != pattern[i])
      return false;
  return true;
}

static void logInit() {
  for (u32 i = LOG_OFFSET; i < LOG_END; i++)
    SRAM[i] = 0;
  logPos = LOG_OFFSET;
  logFull = false;
  logRaw("Pocket GBC Boot ROM Test v" TEST_VERSION " - log\n");
  logStart();
  logS("boot, payload size ");
  logN(payload_bin_size);
  logS(" bytes, SRAM self-test OK");
  logEnd();
}

static u32 slotBase(u32 variant) { return variant * SLOT_SIZE; }

static u8 slotStatus(u32 variant) {
  u32 m = slotBase(variant) + META;
  if (SRAM[m] != 'G' || SRAM[m + 1] != 'B' || SRAM[m + 2] != 'C' || SRAM[m + 3] != 'T')
    return ST_EMPTY;
  return SRAM[m + 4];
}

static u32 sramRead32(u32 ofs) {
  return (u32)SRAM[ofs] | ((u32)SRAM[ofs + 1] << 8) | ((u32)SRAM[ofs + 2] << 16) |
         ((u32)SRAM[ofs + 3] << 24);
}
static void sramWrite32(u32 ofs, u32 v) {
  for (u32 i = 0; i < 4; i++)
    SRAM[ofs + i] = (u8)(v >> (8 * i));
}

// ===========================================================================
// Step 1: multiboot (Async variant, the Cult-of-GBA BIOS has no SWI 0x25)
// ===========================================================================

static bool patchVariant(u8* image, u32 size, u32 variant) {
  static const char marker[] = "PGBCVARIANT:";
  const u32 mlen = sizeof(marker) - 1;
  for (u32 i = 0; i + mlen < size; i++) {
    if (memcmp(image + i, marker, mlen) == 0) {
      image[i + mlen] = (u8)variant;
      return true;
    }
  }
  return false;
}

static bool sendPayload(u32 variant) {
  u32 size = payload_bin_size;
  if (size > MB_MAX) {
    fail("payload too large");
    return false;
  }
  u32 padded = (size + 15) & ~15u;
  memset(mbBuffer, 0, padded);
  memcpy(mbBuffer, payload_bin, size);
  if (!patchVariant(mbBuffer, size, variant)) {
    fail("variant marker not found in payload");
    return false;
  }

  logStart();
  logS("multiboot: start, ");
  logN(padded);
  logS(" bytes, variant ");
  logN(variant);
  logEnd();

  if (!linkCableMultibootAsync->sendRom(mbBuffer, padded)) {
    fail("could not start multiboot");
    return false;
  }

  int lastState = -1;
  while (linkCableMultibootAsync->isSending()) {
    VBlankIntrWait();
    int state = (int)linkCableMultibootAsync->getState();
    if (state != lastState && state > 2) {
      logStart();
      logS("multiboot: state ");
      logN((u32)state);
      logEnd();
    }
    lastState = state;
    tte_set_pos(0, 8 * 6);
    print("Players: ");
    printNum((u32)linkCableMultibootAsync->playerCount());
    print("   Sent: ");
    printNum(linkCableMultibootAsync->getPercentage());
    print("%   ");
    key_poll();
    if (key_hit(KEY_SELECT)) {
      linkCableMultibootAsync->reset();
      fail("multiboot canceled");
      return false;
    }
  }

  auto result = linkCableMultibootAsync->getDetailedResult();
  logStart();
  logS("multiboot: finished, result ");
  logN((u32)(int)result);
  logS(" (0 = SUCCESS)");
  logEnd();
  linkCableMultibootAsync->reset();
  if (result != LinkCableMultiboot::Async::Result::SUCCESS) {
    fail("multiboot failed");
    return false;
  }
  return true;
}

// ===========================================================================
// Step 2: receive frames, Normal mode 8 bit, Pocket = SLAVE (external clock)
//
// The GB program is the clock master (8192 Hz, ~1 ms pause between bytes).
// v0.1.3 used the Pocket as master, but its clock never reached the GBA SP.
// ===========================================================================

#define R_SIOCNT   (*(vu16*)0x04000128)
#define R_SIODATA8 (*(vu16*)0x0400012A)
#define R_RCNT     (*(vu16*)0x04000134)
constexpr u16 SIO_NORMAL8_EXTCLK = 0x0000;
constexpr u16 SIO_START = 0x0080;

static void normalModeOn() {
  REG_IE &= ~IRQ_SERIAL;
  R_RCNT = 0;
  R_SIOCNT = 0;
  R_SIOCNT = SIO_NORMAL8_EXTCLK;
}

// Arms the port as slave and waits up to ~20 ms for the partner's 8 clocks.
// Returns false if no byte arrived (the port stays armed; call again).
static bool armed = false;
static bool slaveReceive(u8* in) {
  if (!armed) {
    R_SIODATA8 = 0xFF;
    R_SIOCNT = SIO_NORMAL8_EXTCLK | SIO_START;
    armed = true;
  }
  u16 start = REG_TM0D;
  while (R_SIOCNT & SIO_START) {
    if ((u16)(REG_TM0D - start) > 5000)   // ~19 ms
      return false;
  }
  armed = false;
  *in = (u8)(R_SIODATA8 & 0xFF);
  return true;
}

struct RunResult {
  u32 good, bad, bytes, ffBytes, zeroBytes;
  bool differ;
  u8 last[16];
};

static void receiveFrames(RunResult& r) {
  memset(&r, 0, sizeof(r));
  gbct_reset(&parser);
  normalModeOn();
  armed = false;
  logLine("receive: Normal mode 8 bit, Pocket is slave (GBA SP sends the clock)");

  u32 start = timeMs();
  u32 lastShowMs = 0;
  while (r.good < FRAMES_WANTED && timeMs() - start < RECEIVE_TIMEOUT_MS) {
    u8 b;
    bool got = slaveReceive(&b);
    u32 now = timeMs();
    // Screen only while nothing arrives: drawing text takes long enough to
    // miss the start of the next byte.
    if (!got && now - lastShowMs >= 250) {
      lastShowMs = now;
      tte_set_pos(0, 8 * 17);
      print("Bytes: ");
      printNum(r.bytes);
      print("  good: ");
      printNum(r.good);
      print("  bad: ");
      printNum(r.bad);
      print("  ");
      key_poll();
      if (key_hit(KEY_SELECT))
        break;
    }
    if (!got)
      continue;
    r.last[r.bytes & 15] = b;
    r.bytes++;
    if (b == 0xFF)
      r.ffBytes++;
    if (b == 0x00)
      r.zeroBytes++;
    int res = gbct_push(&parser, b);
    if (res == 1) {
      if (r.good == 0) {
        memcpy(firstBody, parser.body, GBCT_BODY_LEN);
      } else if (memcmp(firstBody, parser.body, GBCT_OFS_IO) != 0) {
        // the I/O area may change between frames (serial, LY), the rest not
        r.differ = true;
      }
      r.good++;
      logStart();
      logS("receive: good frame ");
      logN(r.good);
      logS(" after ");
      logN(r.bytes);
      logS(" bytes");
      logEnd();
    } else if (res < 0) {
      r.bad++;
      if (r.bad <= 10) {
        logStart();
        logS("receive: checksum error after ");
        logN(r.bytes);
        logS(" bytes");
        logEnd();
      }
    }
  }
  R_SIOCNT = 0;
  logStart();
  logS("receive: end, bytes ");
  logN(r.bytes);
  logS(", good ");
  logN(r.good);
  logS(", bad ");
  logN(r.bad);
  logS(", 0xFF bytes ");
  logN(r.ffBytes);
  logS(", 0x00 bytes ");
  logN(r.zeroBytes);
  logEnd();
}

// ===========================================================================
// Step 3: store and show
// ===========================================================================

static void storeSlot(u32 variant, const RunResult& r, u8 status, u32 nonZero, u32 crc) {
  u32 base = slotBase(variant);
  for (u32 i = 0; i < GBCT_BODY_LEN; i++)
    SRAM[base + i] = r.good ? firstBody[i] : 0;
  u32 m = base + META;
  SRAM[m + 0] = 'G';
  SRAM[m + 1] = 'B';
  SRAM[m + 2] = 'C';
  SRAM[m + 3] = 'T';
  SRAM[m + 4] = status;
  SRAM[m + 5] = (u8)variant;
  sramWrite32(m + 0x08, TEST_REG_DEFAULT | (variant << 1));
  SRAM[m + 0x0C] = (u8)r.good;
  SRAM[m + 0x0D] = (u8)(r.good >> 8);
  SRAM[m + 0x0E] = (u8)r.bad;
  SRAM[m + 0x0F] = (u8)(r.bad >> 8);
  sramWrite32(m + 0x10, r.bytes);
  sramWrite32(m + 0x14, nonZero);
  sramWrite32(m + 0x18, crc);
  for (u32 i = 0; i < 16; i++)
    SRAM[m + 0x20 + i] = r.last[(r.bytes + i) & 15];
}

static const char* statusText(u8 s) {
  switch (s) {
    case ST_OK: return "OK";
    case ST_DIFFER: return "DIFF";
    case ST_FEW: return "FEW";
    case ST_NO_DATA: return "NONE";
    default: return "-";
  }
}

static void showResult(u32 variant, const RunResult& r, u8 status, u32 nonZero, u32 crc) {
  cls();
  print("Bits ");
  printBits(variant);
  print(" (0x");
  printHex(TEST_REG_DEFAULT | (variant << 1), 8);
  print("): ");
  print(statusText(status));
  print("\nFrames good ");
  printNum(r.good);
  print(", bad ");
  printNum(r.bad);
  print(", bytes ");
  printNum(r.bytes);
  if (r.good == 0) {
    print("\n\nNo frame from the GBA SP.\nLast bytes: ");
    for (u32 i = 0; i < 8; i++) {
      printHex(r.last[(r.bytes + 8 + i) & 15], 2);
      print(" ");
    }
    print("\n(all FF = nothing sent;\n bits 0xx usually hang in\n the boot ROM, see guide)");
  } else {
    const u8* regs = firstBody + GBCT_OFS_REGS;
    print("\n\nStart registers:\nA ");
    printHex(regs[0], 2);
    print(" F ");
    printHex(regs[1], 2);
    print(" B ");
    printHex(regs[2], 2);
    print(" C ");
    printHex(regs[3], 2);
    print("\nD ");
    printHex(regs[4], 2);
    print(" E ");
    printHex(regs[5], 2);
    print(" H ");
    printHex(regs[6], 2);
    print(" L ");
    printHex(regs[7], 2);
    print(" SP ");
    printHex(regs[8] | (regs[9] << 8), 4);
    print("\n\n0000-08FF: ");
    printNum(nonZero);
    print(" non-zero bytes\nCRC32 ");
    printHex(crc, 8);
    print("\nFirst bytes: ");
    for (u32 i = 0; i < 8; i++) {
      printHex(firstBody[GBCT_OFS_MEM + i], 2);
      print(" ");
    }
    print(nonZero ? "\n\n** NEW DATA! Keep the .sav\n   private, do not share. **"
                  : "\n\nNothing visible (all 00).");
  }
  print("\n\nSwitch the GBA SP off, purple\nplug back into the Pocket.\nSTART: back to the menu");
}

static void runTest(u32 variant) {
  cls();
  print("Bits ");
  printBits(variant);
  print(": sending payload...\n");
  logStart();
  logS("=== test bits ");
  logN(variant);
  logS(", register value ");
  logH(TEST_REG_DEFAULT | (variant << 1), 8);
  logS(" ===");
  logEnd();
  if (!sendPayload(variant))
    return;

  tte_set_pos(0, 8 * 8);
  print("Payload sent.\n\nNOW SWAP THE CABLE ENDS:\n grey plug   -> Pocket\n purple plug -> GBA SP\nthen press A on the GBA SP.\n\n(waits up to 2 min,\n SELECT cancels)");
  RunResult r;
  receiveFrames(r);

  u32 nonZero = 0, crc = 0;
  u8 status;
  if (r.good == 0) {
    status = ST_NO_DATA;
  } else {
    for (u32 i = 0; i < GBCT_MEM_LEN; i++)
      if (firstBody[GBCT_OFS_MEM + i])
        nonZero++;
    crc = crc32(firstBody + GBCT_OFS_MEM, GBCT_MEM_LEN);
    status = r.differ ? ST_DIFFER : (r.good >= FRAMES_WANTED ? ST_OK : ST_FEW);
    if (firstBody[GBCT_OFS_VARIANT] != variant)
      logLine("WARNING: frame variant differs from the selected one");
  }
  logStart();
  logS("result: status ");
  logN(status);
  logS(", non-zero bytes ");
  logN(nonZero);
  logS(", CRC32 ");
  logH(crc, 8);
  logEnd();
  if (sramOk)
    storeSlot(variant, r, status, nonZero, crc);
  showResult(variant, r, status, nonZero, crc);
  waitForKey(KEY_START);
}

// ===========================================================================
// Diagnostics: listen only, no multiboot. Shows what the Pocket reads in
// Normal mode when nothing (or a switched-off GBA) is connected, and the
// level of the SI line (SIOCNT bit 2).
// ===========================================================================

static void listenTest() {
  cls();
  print("Listen only (no multiboot)\n\nNormal mode 8 bit, Pocket is\nslave (external clock)\n10 seconds...\n");
  logLine("=== listen only ===");
  normalModeOn();
  armed = false;
  u32 zero = 0, ff = 0, other = 0, siHigh = 0, siLow = 0, bytes = 0;
  u8 last[8] = {0};
  u32 start = timeMs();
  while (timeMs() - start < 10000) {
    if (R_SIOCNT & 0x0004)
      siHigh++;
    else
      siLow++;
    u8 b;
    if (!slaveReceive(&b))
      continue;
    last[bytes & 7] = b;
    bytes++;
    if (b == 0x00)
      zero++;
    else if (b == 0xFF)
      ff++;
    else
      other++;
  }
  R_SIOCNT = 0;
  logStart();
  logS("listen: bytes ");
  logN(bytes);
  logS(", 00 ");
  logN(zero);
  logS(", FF ");
  logN(ff);
  logS(", other ");
  logN(other);
  logS(", SI high ");
  logN(siHigh);
  logS(", SI low ");
  logN(siLow);
  logEnd();
  print("\nBytes: ");
  printNum(bytes);
  print("\n  00:    ");
  printNum(zero);
  print("\n  FF:    ");
  printNum(ff);
  print("\n  other: ");
  printNum(other);
  print("\nSI line high: ");
  printNum(siHigh);
  print("\nSI line low:  ");
  printNum(siLow);
  print("\nLast: ");
  for (u32 i = 0; i < 8; i++) {
    printHex(last[(bytes + i) & 7], 2);
    print(" ");
  }
  print("\n\nSTART: back to the menu");
  waitForKey(KEY_START);
}

// ===========================================================================

static void drawMenu(u32 sel) {
  cls();
  print("Pocket GBC Boot ROM Test " TEST_VERSION "\n");
  print(sramOk ? "" : "SRAM MISSING - no results!\n");
  print("Bits  Value     Result  Data\n");
  for (u32 v = 0; v < 8; v++) {
    print(v == sel ? ">" : " ");
    printBits(v);
    print("  ");
    printHex(TEST_REG_DEFAULT | (v << 1), 8);
    print("  ");
    u8 s = sramOk ? slotStatus(v) : ST_EMPTY;
    const char* t = statusText(s);
    print(t);
    for (int pad = 8 - (int)strlen(t); pad > 0; pad--)
      print(" ");
    if (s == ST_OK || s == ST_DIFFER || s == ST_FEW)
      printNum(sramRead32(slotBase(v) + META + 0x14));
    print("\n");
  }
  print("\nUp/Down: choose bits\nA: run test   (GBA SP: no\n   cartridge, switch it on)\nB: listen only (diagnostics)\n");
  print("100 = known boot-ROM skip,\nrun it first as baseline.");
}

int main() {
  (void)*(volatile const char*)saveTypeTag;
  timeStart();
  irq_init(isr_master_nest);
  irq_add(II_SERIAL, LINK_CABLE_MULTIBOOT_ASYNC_ISR_SERIAL);
  irq_add(II_VBLANK, LINK_CABLE_MULTIBOOT_ASYNC_ISR_VBLANK);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));

  sramOk = sramSelfTest();
  if (sramOk)
    logInit();

  u32 sel = 4;
  drawMenu(sel);
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_UP)) {
      sel = (sel + 7) & 7;
      drawMenu(sel);
    } else if (key_hit(KEY_DOWN)) {
      sel = (sel + 1) & 7;
      drawMenu(sel);
    } else if (key_hit(KEY_A)) {
      runTest(sel);
      // serial IRQ back on for the next multiboot
      REG_IE |= IRQ_SERIAL;
      drawMenu(sel);
    } else if (key_hit(KEY_B)) {
      listenTest();
      REG_IE |= IRQ_SERIAL;
      drawMenu(sel);
    }
  }
}
