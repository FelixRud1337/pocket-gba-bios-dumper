// Save dumper host: runs on the Analogue Pocket (openFPGA GBA core).
// Sends the save payload by multiboot to a real GBA that has a game
// cartridge inserted, pulls the cartridge's save over the link cable and
// stores it in this ROM's own 128 KiB Flash save, which the Pocket writes to
// Saves/gba/common/pocket-gba-save-dumper.sav when the core is quit.
// See docs/SAVE-DUMPER.md.

#include <tonc.h>
#include <string.h>

// No nested serial IRQs inside the library (see host/source/main.cpp).
#define LINK_CABLE_MULTIBOOT_ASYNC_DISABLE_NESTED_IRQ
#include "LinkCableMultiboot.hpp"
#include "payload_bin.h"   // generated from data/payload.bin (bin2o)

#define DUMPER_VERSION "0.4.0"

// --- Save type tag: makes the core give this ROM 128 KiB of Flash ----------
extern "C" {
__attribute__((used, aligned(4))) const char saveTypeTag[] = "FLASH1M_V103";
}

// --- Globals required by the gba-link-connection ISRs ----------------------
LinkCableMultiboot::Async* linkCableMultibootAsync =
    new LinkCableMultiboot::Async();
LinkRawCable* linkRawCable = new LinkRawCable();

// --- Protocol (must match save-payload/source/main.c) ----------------------
constexpr u16 CMD_HELLO = 0xC0DE;
constexpr u16 RPL_HELLO = 0xB5A7;
constexpr u16 RPL_BUSY = 0xB0B1;
constexpr u16 CMD_DONE = 0xD09E;
constexpr u16 CMD_PAGE = 0xA000;
constexpr u16 RPL_PAGE = 0xA000;
constexpr u32 PAGE_SIZE = 0x1000;
constexpr u32 INFO_SIZE = 64;
constexpr u32 SAVE_MAX = 0x20000;
constexpr u32 MAX_RETRIES = 200;
constexpr u32 HELLO_TIMEOUT_FRAMES = 60 * 15;   // only while nothing answers

enum SaveType : u8 {
  SAVE_NONE = 0,
  SAVE_SRAM_32K = 1,
  SAVE_FLASH_64K = 2,
  SAVE_FLASH_128K = 3,
  SAVE_EEPROM_512 = 4,
  SAVE_EEPROM_8K = 5,
};

// Result codes stored in the meta block
enum Status : u8 {
  ST_OK = 1,
  ST_CRC_MISMATCH = 2,
  ST_READS_DIFFER = 3,
  ST_NO_SAVE = 4,
  ST_FAILED = 5,
};

constexpr u32 MB_MAX = 32 * 1024;
static u8 mbBuffer[MB_MAX] EWRAM_BSS __attribute__((aligned(4)));
static u8 received[INFO_SIZE + SAVE_MAX] EWRAM_BSS __attribute__((aligned(4)));

// --- Flash layout of the .sav (see docs/SAVE-DUMPER.md) --------------------
//   save data at 0. If the save is 64 KiB or smaller, the second 64 KiB hold:
constexpr u32 META_OFFSET = 0x10000;   // "PGSD" + status + CRCs + info block
constexpr u32 LOG_OFFSET = 0x10100;    // zero-terminated ASCII text
constexpr u32 FLASH_SIZE = 0x20000;

// --- Log in RAM, written to Flash at the end of every attempt --------------
constexpr u32 LOG_MAX = 0x3000;
static char logBuf[LOG_MAX] EWRAM_BSS;
static u32 logPos = 0;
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
  R_TM3C = 0x0084;
  R_TM2C = 0x0083;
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

static void logRaw(const char* s) {
  if (logFull)
    return;
  while (*s) {
    if (logPos >= LOG_MAX - 16) {
      const char* full = "\n[LOG FULL]\n";
      for (const char* p = full; *p && logPos < LOG_MAX - 1; p++)
        logBuf[logPos++] = *p;
      logBuf[logPos] = 0;
      logFull = true;
      return;
    }
    logBuf[logPos++] = *s++;
  }
  logBuf[logPos] = 0;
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
static void printHex32(u32 v) {
  char out[9];
  fmtHex(out, v, 8);
  tte_write(out);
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

static u32 get32(const u8* p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void waitForKey(u16 key) {
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(key))
      return;
  }
}

static const char* typeName(u8 type) {
  switch (type) {
    case SAVE_SRAM_32K: return "SRAM 32 KB";
    case SAVE_FLASH_64K: return "Flash 64 KB";
    case SAVE_FLASH_128K: return "Flash 128 KB";
    case SAVE_EEPROM_512: return "EEPROM 512 B";
    case SAVE_EEPROM_8K: return "EEPROM 8 KB";
  }
  return "none found";
}

// ===========================================================================
// Our own Flash save (128 KiB, emulated by the Pocket core).
// This is the Flash of THIS ROM's save file, never the game cartridge.
// The functions run from IWRAM, as on real hardware code may not run from
// the cartridge ROM while it talks to the Flash chip.
// ===========================================================================

static vu8* const FLASH = (vu8*)0x0E000000;

IWRAM_CODE static void flashCmd(u8 cmd) {
  FLASH[0x5555] = 0xAA;
  FLASH[0x2AAA] = 0x55;
  FLASH[0x5555] = cmd;
}

IWRAM_CODE static u16 flashReadId() {
  flashCmd(0x90);
  for (vu32 d = 0; d < 2000; d++)
    ;
  u16 id = (u16)(FLASH[0] | (FLASH[1] << 8));
  flashCmd(0xF0);
  FLASH[0] = 0xF0;   // Macronix: plain reset
  for (vu32 d = 0; d < 2000; d++)
    ;
  return id;
}

IWRAM_CODE static void flashBank(u32 bank) {
  flashCmd(0xB0);
  FLASH[0] = (u8)bank;
}

// Erases one 4 KiB sector of the current bank. Returns true when it reads 0xFF.
IWRAM_CODE static bool flashEraseSector(u32 offset) {
  flashCmd(0x80);
  FLASH[0x5555] = 0xAA;
  FLASH[0x2AAA] = 0x55;
  FLASH[offset] = 0x30;
  for (u32 n = 0; n < 2000000; n++) {
    if (FLASH[offset] == 0xFF)
      return true;
  }
  return false;
}

IWRAM_CODE static bool flashProgram(u32 offset, u8 value) {
  if (value == 0xFF)
    return FLASH[offset] == 0xFF;   // erased bytes already read 0xFF
  flashCmd(0xA0);
  FLASH[offset] = value;
  for (u32 n = 0; n < 20000; n++) {
    if (FLASH[offset] == value)
      return true;
  }
  return false;
}

// Writes `len` bytes at the absolute flash address `addr` (sectors must
// already be erased).
static bool flashWrite(u32 addr, const u8* data, u32 len) {
  int bank = -1;
  for (u32 i = 0; i < len; i++) {
    u32 a = addr + i;
    if ((int)(a >> 16) != bank) {
      bank = (int)(a >> 16);
      flashBank((u32)bank);
    }
    if (!flashProgram(a & 0xFFFF, data[i])) {
      logStart();
      logS("flash: write FAILED at ");
      logH(a, 5);
      logEnd();
      return false;
    }
  }
  return true;
}

static bool flashVerify(u32 addr, const u8* data, u32 len) {
  int bank = -1;
  for (u32 i = 0; i < len; i++) {
    u32 a = addr + i;
    if ((int)(a >> 16) != bank) {
      bank = (int)(a >> 16);
      flashBank((u32)bank);
    }
    if (FLASH[a & 0xFFFF] != data[i]) {
      logStart();
      logS("flash: verify FAILED at ");
      logH(a, 5);
      logEnd();
      return false;
    }
  }
  return true;
}

// Chip erase, in case the core's Flash does not support sector erase.
IWRAM_CODE static bool flashEraseChip() {
  flashCmd(0x80);
  FLASH[0x5555] = 0xAA;
  FLASH[0x2AAA] = 0x55;
  FLASH[0x5555] = 0x10;
  for (u32 n = 0; n < 4000000; n++) {
    if (FLASH[0] == 0xFF)
      return true;
  }
  return false;
}

static bool flashIsErased() {
  for (u32 bank = 0; bank < 2; bank++) {
    flashBank(bank);
    for (u32 i = 0; i < 0x10000; i++)
      if (FLASH[i] != 0xFF)
        return false;
  }
  return true;
}

static bool flashEraseAll() {
  bool sectorsOk = true;
  for (u32 bank = 0; bank < 2 && sectorsOk; bank++) {
    flashBank(bank);
    for (u32 s = 0; s < 0x10000; s += 0x1000) {
      if (!flashEraseSector(s)) {
        logStart();
        logS("flash: sector erase failed, bank ");
        logN(bank);
        logS(" sector ");
        logH(s);
        logS(", trying chip erase");
        logEnd();
        sectorsOk = false;
        break;
      }
    }
  }
  if (sectorsOk && flashIsErased())
    return true;
  if (flashEraseChip() && flashIsErased()) {
    logLine("flash: chip erase OK");
    return true;
  }
  logLine("flash: erase FAILED");
  return false;
}

// Writes the result. With a save of 128 KiB the whole file is the save
// (no room for the log). Otherwise the second half holds meta data + log.
static bool storeResult(Status status, u8 type, u32 saveSize, u32 crcPocket,
                        u32 crcGba) {
  bool fullSave = status == ST_OK && saveSize == FLASH_SIZE;
  logStart();
  logS("flash: storing, status ");
  logN(status);
  logS(fullSave ? ", 128 KiB save fills the whole file (log not stored)" : "");
  logEnd();

  if (!flashEraseAll())
    return false;

  bool ok = true;
  if (status == ST_OK)
    ok = flashWrite(0, &received[INFO_SIZE], saveSize) &&
         flashVerify(0, &received[INFO_SIZE], saveSize);
  if (ok && status == ST_OK)
    logLine("flash: save written and verified");

  if (!fullSave) {
    static u8 meta[0x100] __attribute__((aligned(4)));
    memset(meta, 0, sizeof(meta));
    meta[0] = 'P';
    meta[1] = 'G';
    meta[2] = 'S';
    meta[3] = 'D';
    meta[4] = status;
    meta[5] = type;
    for (int i = 0; i < 4; i++) {
      meta[8 + i] = (u8)(saveSize >> (8 * i));
      meta[12 + i] = (u8)(crcPocket >> (8 * i));
      meta[16 + i] = (u8)(crcGba >> (8 * i));
    }
    memcpy(&meta[0x40], received, INFO_SIZE);
    ok = flashWrite(META_OFFSET, meta, sizeof(meta)) && ok;
    // Log last, so it also contains the lines above.
    u32 len = logPos + 1;
    ok = flashWrite(LOG_OFFSET, (const u8*)logBuf, len) && ok;
  }
  flashBank(0);
  return ok;
}

static void fail(const char* msg, Status status = ST_FAILED) {
  logStart();
  logS("ERROR: ");
  logS(msg);
  logEnd();
  print("\n\nERROR: ");
  print(msg);
  bool stored = storeResult(status, 0, 0, 0, 0);
  print(stored ? "\nLog saved." : "\nLog NOT saved!");
  print("\n\nQuit the core to keep the\nlog, or START to try again.");
  waitForKey(KEY_START);
}

// ===========================================================================
// Step 1: multiboot the payload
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
  while (linkCableMultibootAsync->isSending()) {
    VBlankIntrWait();
    int state = (int)linkCableMultibootAsync->getState();
    int players = linkCableMultibootAsync->playerCount();
    u32 pct = linkCableMultibootAsync->getPercentage();
    if (state != lastState || players != lastPlayers) {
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
// Step 2: transfer (see docs/SAVE-DUMPER.md)
// ===========================================================================

static u16 exchange(u16 value) {
  auto response = linkRawCable->transfer(value);
  return response.data[1];   // player 1 = the GBA
}

static u32 retriesTotal = 0;
static u32 badLogged = 0;

static void logBad(u32 addr, u16 reply, u16 want) {
  if (badLogged >= 20)
    return;
  logStart();
  logS("transfer: addr ");
  logN(addr);
  logS(" unexpected reply ");
  logH(reply);
  logS(" (want tag ");
  logH(want, 2);
  logS(")");
  logEnd();
  if (++badLogged == 20)
    logLine("transfer: (further unexpected replies not logged)");
}

static bool waitForPayload() {
  linkRawCable->activate(LinkRawCable::BaudRate::BAUD_RATE_3);
  logLine("transfer: raw cable active (115200 bps), sending HELLO");
  print("\nWaiting for GBA payload...\n(SELECT cancels)");

  u16 lastReply = 0;
  u32 silentFrames = 0;
  bool busyShown = false;
  for (u32 frame = 0;; frame++) {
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
      return true;
    if (reply == RPL_BUSY) {
      silentFrames = 0;
      if (!busyShown) {
        print("\n\nGBA is reading the\ncartridge...");
        busyShown = true;
      }
    } else if (++silentFrames > HELLO_TIMEOUT_FRAMES) {
      linkRawCable->deactivate();
      logStart();
      logS("transfer: no READY, last reply ");
      logH(lastReply);
      logS(" (0xFFFF = nothing connected)");
      logEnd();
      fail("no answer from the GBA payload");
      return false;
    }
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_SELECT)) {
      linkRawCable->deactivate();
      fail("canceled by user");
      return false;
    }
  }
}

static bool setPage(u32 page) {
  u16 cmd = (u16)(CMD_PAGE | page);
  u16 reply = 0;
  for (u32 attempt = 0; attempt < MAX_RETRIES; attempt++) {
    exchange(cmd);
    Link::wait(2);
    reply = exchange(cmd);
    if (reply == (u16)(RPL_PAGE | page))
      return true;
    retriesTotal++;
    logBad(page * PAGE_SIZE, reply, 0xA0);
    Link::wait(4);
  }
  return false;
}

// Slow but safe: ask for the byte twice, the second reply is the answer.
static bool readByteSafe(u32 addr, u8* out) {
  u16 off = (u16)(addr % PAGE_SIZE);
  u16 reply = 0;
  for (u32 attempt = 0; attempt < MAX_RETRIES; attempt++) {
    exchange(off);
    Link::wait(2);
    reply = exchange(off);
    if ((reply >> 8) == (off & 0x7F)) {
      *out = (u8)reply;
      return true;
    }
    retriesTotal++;
    logBad(addr, reply, off & 0x7F);
    Link::wait(4);
  }
  return false;
}

// Reads [start, start+len) of the served data into received[start...].
// Fast path: every transfer sends the next request and receives the answer
// to the previous one (the slave answers each request in its serial IRQ,
// and the answer travels with the next transfer). The tag (low 7 bits of
// the offset) shows whether the answer is the one we expect; if not, that
// byte is fetched again with the safe method.
static bool readRange(u32 start, u32 len, bool showProgress) {
  u32 end = start + len;
  u32 addr = start;
  while (addr < end) {
    u32 page = addr / PAGE_SIZE;
    if (!setPage(page)) {
      logStart();
      logS("transfer: page ");
      logN(page);
      logS(" not acknowledged");
      logEnd();
      return false;
    }
    u32 pageEnd = (page + 1) * PAGE_SIZE;
    if (pageEnd > end)
      pageEnd = end;

    u32 i = addr;
    exchange((u16)(i % PAGE_SIZE));
    Link::wait(2);
    while (i < pageEnd) {
      u16 off = (u16)(i % PAGE_SIZE);
      u16 next = (u16)((i + 1 < pageEnd ? i + 1 : i) % PAGE_SIZE);
      u16 reply = exchange(next);
      Link::wait(2);
      if ((reply >> 8) == (off & 0x7F)) {
        received[i] = (u8)reply;
      } else {
        retriesTotal++;
        logBad(i, reply, off & 0x7F);
        if (!readByteSafe(i, &received[i])) {
          logStart();
          logS("transfer: STUCK at addr ");
          logN(i);
          logS(", retries total ");
          logN(retriesTotal);
          logEnd();
          return false;
        }
        if (i + 1 < pageEnd) {
          exchange((u16)((i + 1) % PAGE_SIZE));   // restart the pipeline
          Link::wait(2);
        }
      }
      i++;
      if (showProgress && (i & 0x3FF) == 0) {
        tte_set_pos(0, 8 * 15);
        print("Progress: ");
        printNum((i - start) * 100 / len);
        print("%  Retries: ");
        printNum(retriesTotal);
        print("   ");
      }
    }
    if (showProgress && (pageEnd & 0x7FFF) == 0) {
      logStart();
      logS("transfer: ");
      logN(pageEnd - start);
      logS(" bytes, retries so far ");
      logN(retriesTotal);
      logEnd();
    }
    addr = pageEnd;
  }
  return true;
}

// ===========================================================================

int main() {
  (void)*(volatile const char*)saveTypeTag;

  timeStart();
  // isr_master_nest + serial first: see host/source/main.cpp
  irq_init(isr_master_nest);
  irq_add(II_SERIAL, LINK_CABLE_MULTIBOOT_ASYNC_ISR_SERIAL);
  irq_add(II_VBLANK, LINK_CABLE_MULTIBOOT_ASYNC_ISR_VBLANK);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));

  // Non-destructive check that the core gave us Flash (ID mode only).
  u16 flashId = flashReadId();
  bool flashOk = flashId != 0xFFFF && flashId != 0x0000 &&
                 flashId != (u16)(FLASH[0] | (FLASH[1] << 8));

  logRaw("Pocket GBA Save Dumper v" DUMPER_VERSION " - log\n");
  logStart();
  logS("boot, payload size ");
  logN(payload_bin_size);
  logS(" bytes, flash ID ");
  logH(flashId);
  logS(flashOk ? " (OK)" : " (no Flash chip answered!)");
  logEnd();

  u32 attempt = 0;
  while (true) {
    cls();
    print("Pocket GBA Save Dumper v" DUMPER_VERSION "\n");
    print(flashOk ? "Save memory: OK\n\n" : "Save memory: MISSING!\n\n");
    print("1. Cable: small purple plug\n   into the Pocket\n");
    print("2. Insert the game into the\n   GBA (GBA switched off)\n");
    print("3. Press A here\n");
    print("4. Hold START + SELECT on the\n   GBA and switch it on\n\n");
    print("Read only: the game's save\nis never changed.\n\n");
    print("L: test mode (no multiboot)");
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
    retriesTotal = 0;
    badLogged = 0;
    logStart();
    logS("=== attempt ");
    logN(attempt);
    logS(testMode ? " (test mode: no multiboot) ===" : " ===");
    logEnd();

    cls();
    if (!testMode) {
      print("Sending payload...\nNow switch the GBA on while\nholding START + SELECT.\n");
      if (!sendPayload())
        continue;
      print("\nPayload sent.");
    } else {
      print("TEST MODE - skipping multiboot\n");
    }

    if (!waitForPayload())
      continue;
    logLine("transfer: payload READY, reading info block");

    if (!readRange(0, INFO_SIZE, false)) {
      linkRawCable->deactivate();
      fail("could not read the info block");
      continue;
    }
    const u8* info = received;
    if (memcmp(info, "PGSI", 4) != 0) {
      linkRawCable->deactivate();
      fail("info block invalid");
      continue;
    }
    u8 type = info[4];
    bool readsSame = info[5] == 1;
    u32 saveSize = get32(&info[8]);
    u32 crcGba = get32(&info[12]);
    char title[13];
    for (int i = 0; i < 12; i++) {
      u8 ch = info[20 + i];
      title[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : ' ';
    }
    title[12] = '\0';
    char code[5] = {(char)info[32], (char)info[33], (char)info[34], (char)info[35], '\0'};
    for (int i = 0; i < 4; i++)
      if (code[i] < 0x20 || code[i] > 0x7E)
        code[i] = '?';
    char idString[17];
    memcpy(idString, &info[40], 16);
    idString[16] = '\0';

    logStart();
    logS("info: game '");
    logS(title);
    logS("' code ");
    logS(code);
    logS(", ROM ");
    logN(get32(&info[16]) >> 20);
    logS(" MiB, ID string '");
    logS(idString);
    logS("', save ");
    logS(typeName(type));
    logS(", GBA CRC ");
    logH(crcGba, 8);
    logS(readsSame ? ", reads identical" : ", READS DIFFER");
    logEnd();

    cls();
    print("Game: ");
    print(title);
    print("  (");
    print(code);
    print(")\nSave: ");
    print(typeName(type));
    print("\n");

    if (type == SAVE_NONE || saveSize == 0 || saveSize > SAVE_MAX) {
      linkRawCable->deactivate();
      fail("no save memory found\non this cartridge", ST_NO_SAVE);
      continue;
    }
    if (!readsSame) {
      linkRawCable->deactivate();
      fail("the GBA read the save twice\nand got different data.\nClean the cartridge\ncontacts and try again",
           ST_READS_DIFFER);
      continue;
    }

    print("\nReceiving save...\n");
    u32 t0 = timeMs();
    if (!readRange(INFO_SIZE, saveSize, true)) {
      linkRawCable->deactivate();
      fail("transfer failed");
      continue;
    }
    exchange(CMD_DONE);
    Link::wait(4);
    exchange(CMD_DONE);
    linkRawCable->deactivate();
    logStart();
    logS("transfer: complete, ");
    logN(saveSize);
    logS(" bytes in ");
    logN(timeMs() - t0);
    logS(" ms, retries total ");
    logN(retriesTotal);
    logEnd();

    u32 crcPocket = crc32(&received[INFO_SIZE], saveSize);
    bool crcOk = crcPocket == crcGba;
    logStart();
    logS("crc: GBA ");
    logH(crcGba, 8);
    logS(", Pocket ");
    logH(crcPocket, 8);
    logS(crcOk ? " -> OK" : " -> MISMATCH");
    logEnd();

    cls();
    print("Game: ");
    print(title);
    print("  (");
    print(code);
    print(")\nSave: ");
    print(typeName(type));
    print("\n\nCRC32 GBA:    ");
    printHex32(crcGba);
    print("\nCRC32 Pocket: ");
    printHex32(crcPocket);
    print(crcOk ? "\n\nCRC OK" : "\n\nCRC MISMATCH - try again");

    print("\nWriting save file...");
    bool stored = storeResult(crcOk ? ST_OK : ST_CRC_MISMATCH, type, saveSize,
                              crcPocket, crcGba);
    print(stored ? "\nSaved." : "\nWRITE FAILED!");
    if (stored && crcOk && saveSize == FLASH_SIZE)
      print("\n(128 KB: no log stored,\n note the CRC above)");
    print("\n\nNow quit the core (Analogue\nbutton > Quit) so the Pocket\nwrites the .sav file.");
    print("\n\nSTART: run again");
    waitForKey(KEY_START);
  }
}
