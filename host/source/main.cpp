// Host: runs on the Analogue Pocket (openFPGA GBA core + free Cult-of-GBA
// BIOS). Sends the payload by multiboot, pulls the BIOS of the connected GBA
// and stores it in cartridge SRAM. Everything that happens is also written to
// a text log in SRAM (see docs/PROTOCOL.md, "Log").

#include <tonc.h>
#include <string.h>

// No nested serial IRQs inside the library: nesting is handled by the
// interrupt dispatcher below (isr_master_nest), and the library must not
// change REG_IME itself, because isr_master_nest restores whatever value the
// handler leaves behind.
#define LINK_CABLE_MULTIBOOT_ASYNC_DISABLE_NESTED_IRQ
#include "LinkCableMultiboot.hpp"
#include "payload_bin.h"   // generated from data/payload.bin (bin2o)

#define DUMPER_VERSION "0.3.1"

// --- Save type tag: makes the core give this ROM 32 KiB of SRAM -----------
extern "C" {
__attribute__((used, aligned(4))) const char saveTypeTag[] = "SRAM_V113";
}

// --- Globals required by the gba-link-connection ISRs ----------------------
LinkCableMultiboot::Async* linkCableMultibootAsync =
    new LinkCableMultiboot::Async();
LinkRawCable* linkRawCable = new LinkRawCable();

// --- Protocol (must match payload/source/main.c) ---------------------------
constexpr u32 BIOS_SIZE = 0x4000;
constexpr u32 SERVE_SIZE = BIOS_SIZE + 4;
constexpr u16 CMD_HELLO = 0xC0DE;
constexpr u16 RPL_HELLO = 0xB105;
constexpr u16 CMD_DONE = 0xD09E;
constexpr u32 MAX_RETRIES = 200;
constexpr u32 HELLO_TIMEOUT_FRAMES = 60 * 15;

constexpr u32 MB_MAX = 32 * 1024;   // payload is ~12 KiB; EWRAM is only 256 KiB
static u8 mbBuffer[MB_MAX] EWRAM_BSS __attribute__((aligned(4)));
static u8 received[SERVE_SIZE] EWRAM_BSS __attribute__((aligned(4)));

// --- SRAM layout -----------------------------------------------------------
static vu8* const SRAM = (vu8*)0x0E000000;
constexpr u32 META_OFFSET = 0x4000;   // "PGBD", CRC32, status
constexpr u32 LOG_OFFSET = 0x4100;    // zero-terminated ASCII text
constexpr u32 LOG_END = 0x7FF0;       // 0x7FF0..0x7FFF: SRAM self-test
constexpr u32 TEST_OFFSET = 0x7FF0;

static bool sramOk = false;
static u32 logPos = LOG_OFFSET;
static bool logFull = false;

// ===========================================================================
// Time (timer 2 + 3 cascaded, 16384 ticks per second)
// ===========================================================================

#define R_TM2D (*(vu16*)0x04000108)
#define R_TM2C (*(vu16*)0x0400010A)
#define R_TM3D (*(vu16*)0x0400010C)
#define R_TM3C (*(vu16*)0x0400010E)

static void timeStart() {
  R_TM2C = 0;
  R_TM3C = 0;
  R_TM2D = 0;
  R_TM3D = 0;
  R_TM3C = 0x0084;   // enable, cascade
  R_TM2C = 0x0083;   // enable, prescaler 1024 (16.78 MHz / 1024 = 16384 Hz)
}

static u32 timeMs() {
  u16 hi1, lo, hi2;
  do {
    hi1 = R_TM3D;
    lo = R_TM2D;
    hi2 = R_TM3D;
  } while (hi1 != hi2);
  u64 ticks = ((u64)hi1 << 16) | lo;
  return (u32)(ticks * 1000 / 16384);
}

// ===========================================================================
// Text helpers (screen + log)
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

// --- Log in SRAM ---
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
  // timestamp prefix "[   1234 ms] "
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

// --- Screen ---
static void cls() {
  tte_erase_screen();
  tte_set_pos(0, 0);
}
static void print(const char* s) { tte_write(s); }
static void printNum(u32 v) {
  char num[11];
  tte_write(fmtNum(num, v));
}
static void printHex32(u32 v) {
  char out[9];
  fmtHex(out, v, 8);
  tte_write(out);
}

// ===========================================================================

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
  print("\n\nQuit the core to save the\nlog, or START to try again.");
  waitForKey(KEY_START);
}

// SRAM self-test: does the core give us persistent SRAM at all?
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
  logRaw("Pocket GBA BIOS Dumper v" DUMPER_VERSION " - log\n");
  logStart();
  logS("boot, payload size ");
  logN(payload_bin_size);
  logS(" bytes, SRAM self-test OK");
  logEnd();
}

// ===========================================================================
// Step 1: multiboot the payload (Async = no BIOS SWI 0x25 needed)
// ===========================================================================

static bool sendPayload() {
  u32 size = payload_bin_size;
  if (size > MB_MAX) {
    fail("payload too large");
    return false;
  }
  u32 padded = (size + 15) & ~15u;
  memset(mbBuffer, 0, padded);
  memcpy(mbBuffer, payload_bin, size);

  logStart();
  logS("multiboot: start, ");
  logN(padded);
  logS(" bytes (MULTI_PLAY, async)");
  logEnd();

  if (!linkCableMultibootAsync->sendRom(mbBuffer, padded)) {
    logStart();
    logS("multiboot: sendRom() refused, result ");
    logN((u32)(int)linkCableMultibootAsync->getDetailedResult(false));
    logEnd();
    fail("could not start multiboot");
    return false;
  }

  int lastState = -1;
  int lastPlayers = -1;
  u32 detectRounds = 0;
  constexpr u32 QUIET_AFTER_ROUNDS = 3;
  u32 lastPctLogged = 0;
  while (linkCableMultibootAsync->isSending()) {
    VBlankIntrWait();

    int state = (int)linkCableMultibootAsync->getState();
    int players = linkCableMultibootAsync->playerCount();
    u32 pct = linkCableMultibootAsync->getPercentage();
    if (state != lastState || players != lastPlayers) {
      // While no GBA answers, the library starts a new detection round about
      // once per second (state 1 -> 2 -> 1 ...). Logging every round filled
      // the log after about a minute, and the important lines (result, CRC)
      // were lost. So only the first rounds are logged, then a short note
      // every 30 rounds.
      bool idle = state <= 2 && lastState >= 0 && lastState <= 2;
      if (state == 1 && lastState >= 1)
        detectRounds++;
      if (!idle || detectRounds <= QUIET_AFTER_ROUNDS) {
        logStart();
        logS("multiboot: state ");
        logN((u32)state);
        logS(", players ");
        logN((u32)players);
        logS(", ");
        logN(pct);
        logS("%");
        logEnd();
      } else if (state == 1 && detectRounds % 30 == 0) {
        logStart();
        logS("multiboot: still waiting for the GBA, detection round ");
        logN(detectRounds);
        logEnd();
      }
      lastState = state;
      lastPlayers = players;
    }
    if (pct >= lastPctLogged + 25) {
      logStart();
      logS("multiboot: ");
      logN(pct);
      logS("% sent");
      logEnd();
      lastPctLogged = pct;
    }

    tte_set_pos(0, 8 * 8);
    print("Players: ");
    printNum((u32)players);
    print("   Sent: ");
    printNum(pct);
    print("%   ");
    key_poll();
    if (key_hit(KEY_SELECT)) {
      linkCableMultibootAsync->reset();
      fail("multiboot canceled by user");
      return false;
    }
  }

  auto result = linkCableMultibootAsync->getDetailedResult();
  logStart();
  logS("multiboot: finished, result ");
  logN((u32)(int)result);
  logS(" (0 = SUCCESS), detection rounds ");
  logN(detectRounds);
  logEnd();
  if (result != LinkCableMultiboot::Async::Result::SUCCESS) {
    print("\nMultiboot result: ");
    printNum((u32)(int)result);
    fail("multiboot failed");
    return false;
  }
  linkCableMultibootAsync->reset();
  return true;
}

// ===========================================================================
// Step 2: pull the BIOS byte by byte (see docs/PROTOCOL.md)
// ===========================================================================

static u16 exchange(u16 value) {
  auto response = linkRawCable->transfer(value);
  return response.data[1];   // player 1 = the GBA
}

static bool receiveBios() {
  linkRawCable->activate(LinkRawCable::BaudRate::BAUD_RATE_3);
  logLine("transfer: raw cable active (115200 bps), sending HELLO");

  print("\nWaiting for GBA payload...");
  bool ready = false;
  u16 lastReply = 0;
  u32 frame = 0;
  for (; frame < HELLO_TIMEOUT_FRAMES && !ready; frame++) {
    exchange(CMD_HELLO);
    Link::wait(4);
    u16 reply = exchange(CMD_HELLO);
    if (reply != lastReply || frame == 0) {
      logStart();
      logS("transfer: HELLO reply ");
      logH(reply);
      logS(" after ");
      logN(frame);
      logS(" frames");
      logEnd();
      lastReply = reply;
    }
    if (reply == RPL_HELLO)
      ready = true;
    VBlankIntrWait();
  }
  if (!ready) {
    linkRawCable->deactivate();
    logStart();
    logS("transfer: no READY after ");
    logN(frame);
    logS(" frames, last reply ");
    logH(lastReply);
    logS(" (0xFFFF = nothing connected)");
    logEnd();
    fail("no answer from the GBA payload");
    return false;
  }
  logLine("transfer: payload READY, receiving bytes");

  print("\nReceiving BIOS...\n");
  u32 retriesTotal = 0;
  u32 badLogged = 0;
  for (u32 i = 0; i < SERVE_SIZE; i++) {
    bool ok = false;
    u16 reply = 0;
    for (u32 attempt = 0; attempt < MAX_RETRIES; attempt++) {
      exchange((u16)i);
      Link::wait(2);
      reply = exchange((u16)i);
      if ((reply >> 8) == (i & 0x7F)) {
        received[i] = (u8)(reply & 0xFF);
        ok = true;
        break;
      }
      retriesTotal++;
      if (badLogged < 20) {
        logStart();
        logS("transfer: byte ");
        logN(i);
        logS(" unexpected reply ");
        logH(reply);
        logS(" (want tag ");
        logH(i & 0x7F, 2);
        logS(")");
        logEnd();
        badLogged++;
        if (badLogged == 20)
          logLine("transfer: (further unexpected replies not logged)");
      }
      Link::wait(4);
    }
    if (!ok) {
      linkRawCable->deactivate();
      logStart();
      logS("transfer: STUCK at byte ");
      logN(i);
      logS(", last reply ");
      logH(reply);
      logS(", retries total ");
      logN(retriesTotal);
      logEnd();
      print("\nStuck at byte ");
      printNum(i);
      fail("transfer failed");
      return false;
    }
    if ((i & 0x1FF) == 0) {
      tte_set_pos(0, 8 * 12);
      print("Progress: ");
      printNum(i * 100 / SERVE_SIZE);
      print("%  Retries: ");
      printNum(retriesTotal);
      print("   ");
    }
    if ((i & 0xFFF) == 0xFFF) {
      logStart();
      logS("transfer: ");
      logN(i + 1);
      logS(" bytes, retries so far ");
      logN(retriesTotal);
      logEnd();
    }
  }
  exchange(CMD_DONE);
  Link::wait(4);
  exchange(CMD_DONE);
  linkRawCable->deactivate();
  logStart();
  logS("transfer: complete, ");
  logN(SERVE_SIZE);
  logS(" bytes, retries total ");
  logN(retriesTotal);
  logEnd();
  return true;
}

// ===========================================================================
// Step 3: store in SRAM (Pocket saves it as .sav when the core is quit)
// ===========================================================================

static bool storeInSram(u32 crc, bool crcOk) {
  for (u32 i = 0; i < BIOS_SIZE; i++)
    SRAM[i] = received[i];
  const u8 magic[4] = {'P', 'G', 'B', 'D'};
  for (u32 i = 0; i < 4; i++) {
    SRAM[META_OFFSET + i] = magic[i];
    SRAM[META_OFFSET + 4 + i] = (u8)(crc >> (8 * i));
  }
  SRAM[META_OFFSET + 8] = crcOk ? 1 : 2;

  for (u32 i = 0; i < BIOS_SIZE; i++) {
    if (SRAM[i] != received[i]) {
      logStart();
      logS("sram: verify FAILED at offset ");
      logH(i);
      logEnd();
      return false;
    }
  }
  logLine("sram: BIOS written and verified");
  return true;
}

// ===========================================================================

int main() {
  (void)*(volatile const char*)saveTypeTag;

  timeStart();
  // Interrupt dispatcher: isr_master_nest, NOT the default isr_master.
  // isr_master acknowledges every pending interrupt but calls only the first
  // handler. When the end of a serial transfer and VBlank happen at the same
  // moment, the serial interrupt was lost, the multiboot stopped and
  // restarted after 1 second (seen in the mGBA link test, see
  // test/mgba-link/README.md). isr_master_nest acknowledges only the interrupt it
  // handles, so the other one runs right after.
  // Order = priority: SERIAL first, so VBlank never delays a transfer.
  irq_init(isr_master_nest);
  irq_add(II_SERIAL, LINK_CABLE_MULTIBOOT_ASYNC_ISR_SERIAL);
  irq_add(II_VBLANK, LINK_CABLE_MULTIBOOT_ASYNC_ISR_VBLANK);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));

  sramOk = sramSelfTest();
  if (sramOk)
    logInit();

  u32 attempt = 0;
  while (true) {
    cls();
    print("Pocket GBA BIOS Dumper v" DUMPER_VERSION "\n\n");
    print(sramOk ? "SRAM: OK (log active)\n\n"
                 : "SRAM: MISSING - no save/log!\n\n");
    print("1. GBA cable: small purple\n   plug into the Pocket\n");
    print("2. GBA: NO cartridge,\n   switch it on\n\n");
    print("Press A to start\n(SELECT cancels)\n\nL: test mode (skip multiboot,\n   payload already running)");
    bool testMode = false;
    while (true) {
      VBlankIntrWait();
      key_poll();
      if (key_hit(KEY_A))
        break;
      if (key_hit(KEY_L)) {
        testMode = true;
        break;
      }
    }

    attempt++;
    logStart();
    logS("=== attempt ");
    logN(attempt);
    logS(testMode ? " (test mode: no multiboot) ===" : " ===");
    logEnd();

    cls();
    if (!testMode) {
      print("Sending payload...\n");
      if (!sendPayload())
        continue;
      print("\nPayload sent.");
      for (int f = 0; f < 60; f++)
        VBlankIntrWait();
    } else {
      print("TEST MODE - skipping multiboot\n");
    }

    if (!receiveBios())
      continue;

    u32 crcLocal = crc32(received, BIOS_SIZE);
    u32 crcRemote = (u32)received[BIOS_SIZE] | ((u32)received[BIOS_SIZE + 1] << 8) |
                    ((u32)received[BIOS_SIZE + 2] << 16) |
                    ((u32)received[BIOS_SIZE + 3] << 24);
    bool crcOk = crcLocal == crcRemote;
    logStart();
    logS("crc: GBA ");
    logH(crcRemote, 8);
    logS(", Pocket ");
    logH(crcLocal, 8);
    logS(crcOk ? " -> OK" : " -> MISMATCH");
    logEnd();

    cls();
    print("Transfer complete\n\nCRC32 GBA:    ");
    printHex32(crcRemote);
    print("\nCRC32 Pocket: ");
    printHex32(crcLocal);
    print(crcOk ? "\n\nCRC OK" : "\n\nCRC MISMATCH - try again");

    bool stored = sramOk && storeInSram(crcLocal, crcOk);
    print(stored ? "\nSaved to SRAM." : "\nSRAM write FAILED!");
    print("\n\nNow quit the core (Analogue\nbutton > Quit) so the Pocket\nwrites the .sav file.");
    print("\n\nSTART: run again");
    waitForKey(KEY_START);
  }
}
