// GBC boot ROM test, host: runs on the Analogue Pocket (openFPGA GBA core).
//
// 1. You pick one of the 8 combinations of the test bits b3 b2 b1 of the
//    undocumented GBA register 0x04000800.
// 2. The host sends the payload by multiboot (same as the BIOS dumper), with
//    the chosen bits patched in. The payload switches the GBA SP into GBC
//    mode with that setting when A is pressed on the GBA SP.
// 3. A small Game Boy program counts the non-zero bytes in GB memory
//    0x0000-0x08FF (where the GBC boot ROM would be) and shows the result on
//    the GBA SP screen.
//
// Up to v0.1.4 the result came back over the link cable in Normal (8-bit)
// serial mode. On real hardware the Pocket's GBA core neither sent nor
// received the clock in that mode (only Multi-Play works), so the result
// is now read from the GBA SP screen. See docs/GBC-BOOT-TEST.md.

#include <tonc.h>
#include <string.h>

#define LINK_CABLE_MULTIBOOT_ASYNC_DISABLE_NESTED_IRQ
#include "LinkCableMultiboot.hpp"
#include "payload_bin.h"   // generated from data/payload.bin (bin2o)

#define TEST_VERSION "0.2.0"

extern "C" {
__attribute__((used, aligned(4))) const char saveTypeTag[] = "SRAM_V113";
}

LinkCableMultiboot::Async* linkCableMultibootAsync =
    new LinkCableMultiboot::Async();

constexpr u32 MB_MAX = 32 * 1024;
static u8 mbBuffer[MB_MAX] EWRAM_BSS __attribute__((aligned(4)));

constexpr u32 TEST_REG_DEFAULT = 0x0D000020;

// --- SRAM layout (32 KiB): log at 0x6000-0x7FEF, self-test at 0x7FF0 -----
static vu8* const SRAM = (vu8*)0x0E000000;
constexpr u32 LOG_OFFSET = 0x6000;
constexpr u32 LOG_END = 0x7FF0;
constexpr u32 TEST_OFFSET = 0x7FF0;

static bool sramOk = false;
static u32 logPos = LOG_OFFSET;
static bool logFull = false;

// ===========================================================================
// Time: timers 2+3 cascaded (16384 Hz)
// ===========================================================================

static void timeStart() {
  REG_TM2CNT = 0;
  REG_TM3CNT = 0;
  REG_TM2D = 0;
  REG_TM3D = 0;
  REG_TM3CNT = TM_ENABLE | TM_CASCADE;
  REG_TM2CNT = TM_ENABLE | TM_FREQ_1024;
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

  cls();
  print("Bits ");
  printBits(variant);
  print(": payload sent.\n\n");
  print("Now press A on the GBA SP.\nIt beeps once and shows the\nresult as hex numbers:\n\n");
  print(" row 1: non-zero count, sum\n");
  print("        of GB 0000-08FF\n");
  print(" row 2: start registers\n");
  print(" row 3: FF4D FF50 FF6C FF70\n");
  print("        and the test bits\n");
  print(" rows 4-18: bytes 0000-0077\n\n");
  print("Take a photo of the GBA SP,\nthen switch it off.\n\nSTART: back to the menu");
  waitForKey(KEY_START);
}

static void drawMenu(u32 sel) {
  cls();
  print("Pocket GBC Boot ROM Test " TEST_VERSION "\n\n");
  print("Bits  Register value\n");
  for (u32 v = 0; v < 8; v++) {
    print(v == sel ? ">" : " ");
    printBits(v);
    print("   0x");
    printHex(TEST_REG_DEFAULT | (v << 1), 8);
    print(v == 4 ? "  baseline\n" : "\n");
  }
  print("\nUp/Down: choose bits\nA: send to the GBA SP\n   (link cable: purple plug\n   in the Pocket; GBA SP: no\n   cartridge, switch it on)\n");
  print("\n100 = known boot-ROM skip,\nrun it first as baseline.");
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
      drawMenu(sel);
    }
  }
}
