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

#define DUMPER_VERSION "0.6.0"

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
constexpr u16 CMD_FAST = 0xFA57;   // fast mode (v0.6.0), see fast.iwram.c

// Fast mode receiver (fast.iwram.c)
extern "C" {
struct FastStats {
  u32 words, headers, good, badCrc, junk, resyncs, rounds, ms;
};
typedef u32 (*CrcFn)(const u8* data, u32 len);
IWRAM_CODE u32 fastReceive(u8* dst, u32 size, CrcFn crc, FastStats* st);
}

enum SaveType : u8 {
  SAVE_NONE = 0,
  SAVE_SRAM_32K = 1,
  SAVE_FLASH_64K = 2,
  SAVE_FLASH_128K = 3,
  SAVE_EEPROM_512 = 4,
  SAVE_EEPROM_8K = 5,
  SAVE_SRAM_64K = 6,   // "Flash" game on a reproduction cartridge with SRAM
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

// Write mode: while true, our Flash still holds the save that is to be
// written, so an error must NOT store the log there (that would erase it).
static bool keepFlash = false;
// Where the write screens are, for the mGBA link test (test/mgba-link):
// 1 = confirmation screen, 2 = write result, 3 = stopped before writing,
// 4 = "save to write" screen (waits for A), 5 = fast mode: waiting for the
// GBA (cable turned around).
extern "C" {
__attribute__((used)) volatile u8 uiStage = 0;
}

// Extra meta block fields (write mode)
static u8 metaWriteState = 0;   // 0 = no write; else the payload's WS_ code
static u8 metaChip = 0;         // chip class from the info block
static u32 metaWrittenCrc = 0;  // CRC32 of the save written to the cartridge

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

// CRC32 with a table (the bitwise version needs over a second for 64 KiB).
static u32 crcTable[256];

static void crcInit() {
  for (u32 n = 0; n < 256; n++) {
    u32 c = n;
    for (int k = 0; k < 8; k++)
      c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
    crcTable[n] = c;
  }
}

static inline u32 crcByte(u32 crc, u8 b) {
  return crcTable[(crc ^ b) & 0xFF] ^ (crc >> 8);
}

static u32 crc32(const u8* data, u32 len) {
  u32 crc = 0xFFFFFFFF;
  for (u32 i = 0; i < len; i++)
    crc = crcByte(crc, data[i]);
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
    case SAVE_SRAM_64K: return "SRAM 64 KB";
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

// Meta block + log in the second 64 KiB (only when the save is 64 KiB or
// smaller). With `erase`, the sectors are erased first (used to update the
// meta block after a write, when the save itself must stay).
static bool writeMetaLog(Status status, u8 type, u32 saveSize, u32 crcPocket,
                         u32 crcGba, bool erase) {
  if (erase) {
    u32 end = LOG_OFFSET + logPos + 1;
    flashBank(1);
    for (u32 s = META_OFFSET; s < end; s += 0x1000) {
      if (!flashEraseSector(s & 0xFFFF)) {
        logLine("flash: sector erase failed (meta)");
        return false;
      }
    }
  }
  static u8 meta[0x100] __attribute__((aligned(4)));
  memset(meta, 0, sizeof(meta));
  meta[0] = 'P';
  meta[1] = 'G';
  meta[2] = 'S';
  meta[3] = 'D';
  meta[4] = status;
  meta[5] = type;
  meta[6] = metaWriteState;
  meta[7] = metaChip;
  for (int i = 0; i < 4; i++) {
    meta[8 + i] = (u8)(saveSize >> (8 * i));
    meta[12 + i] = (u8)(crcPocket >> (8 * i));
    meta[16 + i] = (u8)(crcGba >> (8 * i));
    meta[20 + i] = (u8)(metaWrittenCrc >> (8 * i));
  }
  memcpy(&meta[0x40], received, INFO_SIZE);
  bool ok = flashWrite(META_OFFSET, meta, sizeof(meta));
  // Log last, so it also contains the lines above.
  u32 len = logPos + 1;
  ok = flashWrite(LOG_OFFSET, (const u8*)logBuf, len) && ok;
  flashBank(0);
  return ok;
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

  if (!fullSave)
    ok = writeMetaLog(status, type, saveSize, crcPocket, crcGba, false) && ok;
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
  uiStage = 3;
  if (keepFlash) {
    // Write mode, before anything was written: the .sav still holds the
    // save the user wants to write. Do not replace it with the log.
    print("\nNothing was written. The\n.sav file is unchanged.");
    print("\n\nSTART: back to the menu");
  } else {
    bool stored = storeResult(status, 0, 0, 0, 0);
    print(stored ? "\nLog saved." : "\nLog NOT saved!");
    print("\n\nQuit the core to keep the\nlog, or START to try again.");
  }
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

// Result of reading the cartridge (info block + save in received[])
struct Cart {
  u8 type;
  u32 saveSize;
  u32 crcGba;
  u32 crcPocket;
  u8 chipClass;
  u8 flashMfg, flashDev;
  bool writable;
  char title[13];
  char code[5];
  bool usedFast;
};

enum { CHIP_NA = 0, CHIP_FLASH = 1, CHIP_FLASH_UNKNOWN = 2, CHIP_SRAM_REPRO = 3 };

static void printCart(const Cart& c) {
  print("Game: ");
  print(c.title);
  print("  (");
  print(c.code);
  print(")\nSave: ");
  print(typeName(c.type));
  if (c.chipClass == CHIP_SRAM_REPRO)
    print("\n(reproduction cartridge:\n SRAM instead of Flash)");
  else if (c.chipClass == CHIP_FLASH_UNKNOWN)
    print("\n(unknown Flash chip)");
  print("\n");
}

// Multiboot, connect, read the info block and the whole save (into
// received[INFO_SIZE...]) and check its CRC. On error it calls fail()
// (which respects keepFlash) and returns false.
static int tryFast(const Cart& c);

static bool connectAndRead(bool testMode, Cart& c, bool offerFast) {
  cls();
  if (!testMode) {
    print("Sending payload...\nNow switch the GBA on while\nholding START + SELECT.\n");
    if (!sendPayload())
      return false;
    print("\nPayload sent.");
  } else {
    print("TEST MODE - skipping multiboot\n");
  }

  if (!waitForPayload())
    return false;
  logLine("transfer: payload READY, reading info block");

  if (!readRange(0, INFO_SIZE, false)) {
    linkRawCable->deactivate();
    fail("could not read the info block");
    return false;
  }
  const u8* info = received;
  if (memcmp(info, "PGSI", 4) != 0) {
    linkRawCable->deactivate();
    fail("info block invalid");
    return false;
  }
  c.type = info[4];
  bool readsSame = info[5] == 1;
  c.saveSize = get32(&info[8]);
  c.crcGba = get32(&info[12]);
  c.flashMfg = info[56];
  c.flashDev = info[57];
  c.chipClass = info[58];
  c.writable = info[59] == 1;
  for (int i = 0; i < 12; i++) {
    u8 ch = info[20 + i];
    c.title[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : ' ';
  }
  c.title[12] = '\0';
  for (int i = 0; i < 4; i++) {
    u8 ch = info[32 + i];
    c.code[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '?';
  }
  c.code[4] = '\0';
  char idString[17];
  memcpy(idString, &info[40], 16);
  idString[16] = '\0';
  metaChip = c.chipClass;

  logStart();
  logS("info: game '");
  logS(c.title);
  logS("' code ");
  logS(c.code);
  logS(", ROM ");
  logN(get32(&info[16]) >> 20);
  logS(" MiB, ID string '");
  logS(idString);
  logS("', save ");
  logS(typeName(c.type));
  logS(", GBA CRC ");
  logH(c.crcGba, 8);
  logS(readsSame ? ", reads identical" : ", READS DIFFER");
  logEnd();
  logStart();
  logS("info: chip class ");
  logN(c.chipClass);
  logS(" (1 Flash, 2 unknown Flash, 3 SRAM on a repro), Flash ID ");
  logH(c.flashMfg, 2);
  logS(" ");
  logH(c.flashDev, 2);
  logS(c.writable ? ", writable" : ", NOT writable by this tool");
  logEnd();

  cls();
  printCart(c);

  if (c.type == SAVE_NONE || c.saveSize == 0 || c.saveSize > SAVE_MAX) {
    linkRawCable->deactivate();
    fail("no save memory found\non this cartridge", ST_NO_SAVE);
    return false;
  }
  if (!readsSame) {
    linkRawCable->deactivate();
    fail("the GBA read the save twice\nand got different data.\nClean the cartridge\ncontacts and try again",
         ST_READS_DIFFER);
    return false;
  }

  c.usedFast = false;
  if (offerFast) {
    int fr = tryFast(c);
    if (fr == 2) {
      fail("fast transfer incomplete.\nTurn the cable back (small\nplug into the Pocket) and\ntry again");
      return false;
    }
    c.usedFast = fr == 0;
    if (!c.usedFast) {
      cls();
      printCart(c);
    }
  }
  u32 t0 = timeMs();
  if (!c.usedFast) {
    print("\nReading the save...\n");
    if (!readRange(INFO_SIZE, c.saveSize, true)) {
      linkRawCable->deactivate();
      fail("transfer failed");
      return false;
    }
  }
  logStart();
  logS(c.usedFast ? "transfer (fast): complete, " : "transfer: complete, ");
  logN(c.saveSize);
  logS(" bytes in ");
  logN(timeMs() - t0);
  logS(" ms, retries total ");
  logN(retriesTotal);
  logEnd();

  c.crcPocket = crc32(&received[INFO_SIZE], c.saveSize);
  logStart();
  logS("crc: GBA ");
  logH(c.crcGba, 8);
  logS(", Pocket ");
  logH(c.crcPocket, 8);
  logS(c.crcPocket == c.crcGba ? " -> OK" : " -> MISMATCH");
  logEnd();
  return true;
}

static u32 crcForFast(const u8* data, u32 len) { return crc32(data, len); }

// Fast mode: the GBA sends the save in Normal mode after the cable has been
// turned around. Returns 0 = received, 1 = not used (normal way follows),
// 2 = failed.
static int tryFast(const Cart& c) {
  bool ack = false;
  for (int i = 0; i < 10 && !ack; i++) {
    exchange(CMD_FAST);
    Link::wait(2);
    ack = exchange(CMD_FAST) == CMD_FAST;
  }
  if (!ack) {
    logLine("fast: payload did not answer CMD_FAST, using the normal way");
    return 1;
  }
  cls();
  printCart(c);
  print("\nFAST MODE (under 2 seconds)\n");
  print("1. Pull out both cable plugs.\n");
  print("2. Turn the cable around:\n   SMALL (purple) plug into\n   the GBA, LARGE (grey) plug\n   into the Pocket.\n");
  print("3. Press A on the GBA.\n\n");
  print("B: normal way instead\n   (about 1 minute, do NOT\n   turn the cable)");
  logLine("fast: waiting for the GBA (cable turned around)");
  linkRawCable->deactivate();
  uiStage = 5;
  FastStats st;
  REG_IME = 0;
  u32 r = fastReceive(&received[INFO_SIZE], c.saveSize, crcForFast, &st);
  REG_IF = IRQ_VBLANK | IRQ_SERIAL | IRQ_TIMER0 | IRQ_TIMER1;
  REG_IME = 1;
  uiStage = 0;
  logStart();
  logS("fast: result ");
  logN(r);
  logS(" (0 OK, 1 B pressed, 2 incomplete), words ");
  logN(st.words);
  logS(", headers ");
  logN(st.headers);
  logS(", good blocks ");
  logN(st.good);
  logS(", bad CRC ");
  logN(st.badCrc);
  logS(", junk ");
  logN(st.junk);
  logS(", resyncs ");
  logN(st.resyncs);
  logS(", rounds ");
  logN(st.rounds);
  logS(", ");
  logN(st.ms);
  logS(" ms");
  logEnd();
  if (r == 1) {
    linkRawCable->activate(LinkRawCable::BaudRate::BAUD_RATE_3);
    return 1;
  }
  return r == 0 ? 0 : 2;
}

static void sendDone() {
  exchange(CMD_DONE);
  Link::wait(4);
  exchange(CMD_DONE);
  linkRawCable->deactivate();
}

// ===========================================================================
// Read mode (backup)
// ===========================================================================

static void doRead(bool testMode) {
  keepFlash = false;
  Cart c;
  if (!connectAndRead(testMode, c, true))
    return;
  if (!c.usedFast)
    sendDone();
  bool crcOk = c.crcPocket == c.crcGba;

  cls();
  printCart(c);
  print("\nCRC32 GBA:    ");
  printHex32(c.crcGba);
  print("\nCRC32 Pocket: ");
  printHex32(c.crcPocket);
  print(crcOk ? "\n\nCRC OK" : "\n\nCRC MISMATCH - try again");

  print("\nWriting save file...");
  bool stored = storeResult(crcOk ? ST_OK : ST_CRC_MISMATCH, c.type, c.saveSize,
                            c.crcPocket, c.crcGba);
  print(stored ? "\nSaved." : "\nWRITE FAILED!");
  if (stored && crcOk && c.saveSize == FLASH_SIZE)
    print("\n(128 KB: no log stored,\n note the CRC above)");
  print("\n\nNow quit the core (Analogue\nbutton > Quit) so the Pocket\nwrites the .sav file.");
  if (c.usedFast)
    print("\nTurn the cable back for next\ntime (small plug: Pocket).");
  print("\n\nSTART: run again");
  waitForKey(KEY_START);
}

// ===========================================================================
// Write mode (see docs/SAVE-DUMPER.md, "Writing a save")
// ===========================================================================

constexpr u16 CMD_WPAGE = 0x9000;
constexpr u16 CMD_WDATA = 0x4000;
constexpr u16 CMD_WCRC = 0xE000;
constexpr u16 CMD_COMMIT = 0xE5A5;
constexpr u16 CMD_STATUS = 0xE700;
constexpr u8 WS_IDLE = 0xF0, WS_OK = 0xF1, WS_CRC = 0xF2, WS_ERASE = 0xF3,
             WS_PROGRAM = 0xF4, WS_VERIFY = 0xF5, WS_UNSUPPORTED = 0xF6;
constexpr u32 COMMIT_TIMEOUT_MS = 5 * 60 * 1000;

enum SourceKind { SRC_NONE, SRC_PREPARED, SRC_BACKUP, SRC_RAW };

struct Source {
  SourceKind kind;
  u32 size;   // 0 = unknown (raw file): the cartridge's save size is used
  u32 crc;    // from the marker block (prepared file)
  const char* problem;
};

static u8 ownFlashByte(u32 addr) {
  flashBank(addr >> 16);
  return FLASH[addr & 0xFFFF];
}

static u32 ownFlashCrc(u32 size) {
  u32 crc = 0xFFFFFFFF;
  for (u32 bank = 0; bank * 0x10000 < size; bank++) {
    flashBank(bank);
    u32 end = size - bank * 0x10000;
    if (end > 0x10000)
      end = 0x10000;
    for (u32 i = 0; i < end; i++)
      crc = crcByte(crc, FLASH[i]);
  }
  flashBank(0);
  return ~crc;
}

static bool validSaveSize(u32 size) {
  return size == 0x200 || size == 0x2000 || size == 0x8000 || size == 0x10000 ||
         size == 0x20000;
}

// What is in our own .sav (the save that is to be written)?
//   "PGSW" at 0x10000: made by tools/prepare-write.ps1 (size + CRC32)
//   "PGSD" status OK:  the backup of a previous run (read or write)
//   "PGSD" other:      only an error log, nothing to write
//   anything else:     a raw save file (e.g. 128 KiB Pokemon), or empty
static Source inspectSource() {
  Source src = {SRC_NONE, 0, 0, nullptr};
  u8 meta[20];
  flashBank(1);
  for (int i = 0; i < 20; i++)
    meta[i] = FLASH[i];
  flashBank(0);
  if (memcmp(meta, "PGSW", 4) == 0) {
    src.kind = SRC_PREPARED;
    src.size = get32(&meta[8]);
    src.crc = get32(&meta[12]);
    if (!validSaveSize(src.size) || src.size > 0x10000)
      src.problem = "the marker block of the\n.sav file is damaged";
    else if (ownFlashCrc(src.size) != src.crc)
      src.problem = "the .sav file is damaged\n(CRC32 does not match)";
  } else if (memcmp(meta, "PGSD", 4) == 0) {
    if (meta[4] == ST_OK) {
      src.kind = SRC_BACKUP;
      src.size = get32(&meta[8]);
      if (!validSaveSize(src.size))
        src.problem = "the .sav file is damaged";
    } else {
      src.problem = "the .sav file only holds\nan error log, no save";
    }
  } else {
    bool empty = true;
    for (u32 a = 0; a < FLASH_SIZE && empty; a++)
      if (ownFlashByte(a) != 0xFF)
        empty = false;
    flashBank(0);
    if (empty)
      src.problem = "the .sav file is empty.\nPut the save to write there\nfirst (see the guide)";
    else
      src.kind = SRC_RAW;
  }
  return src;
}

static u16 dataWord(u32 pos, u8 value) {
  return (u16)(CMD_WDATA | ((pos & 0x3F) << 8) | value);
}

// Sends the save from our own Flash to the GBA, 4 KiB page by page. Every
// transfer's reply is the echo of the previous data word, so each byte is
// checked as it arrives; a page with a bad echo is sent again.
static bool uploadSave(u32 size) {
  static u8 page[PAGE_SIZE];
  for (u32 p = 0; p * PAGE_SIZE < size; p++) {
    u32 len = size - p * PAGE_SIZE;
    if (len > PAGE_SIZE)
      len = PAGE_SIZE;
    flashBank((p * PAGE_SIZE) >> 16);
    for (u32 i = 0; i < len; i++)
      page[i] = FLASH[(p * PAGE_SIZE + i) & 0xFFFF];
    flashBank(0);

    bool ok = false;
    for (u32 attempt = 0; attempt < 20 && !ok; attempt++) {
      u16 cmd = (u16)(CMD_WPAGE | p);
      exchange(cmd);
      Link::wait(2);
      if (exchange(cmd) != cmd) {
        retriesTotal++;
        Link::wait(4);
        continue;
      }
      Link::wait(2);
      exchange(dataWord(0, page[0]));
      Link::wait(2);
      ok = true;
      for (u32 i = 0; i < len; i++) {
        u16 next = i + 1 < len ? dataWord(i + 1, page[i + 1]) : CMD_STATUS;
        u16 reply = exchange(next);
        Link::wait(2);
        if (reply != dataWord(i, page[i])) {
          retriesTotal++;
          logBad(p * PAGE_SIZE + i, reply, (u16)(dataWord(i, page[i]) >> 8));
          ok = false;
          break;
        }
      }
    }
    if (!ok) {
      logStart();
      logS("upload: page ");
      logN(p);
      logS(" failed 20 times");
      logEnd();
      return false;
    }
    tte_set_pos(0, 8 * 17);
    print("Sending: ");
    printNum((p * PAGE_SIZE + len) * 100 / size);
    print("%  Retries: ");
    printNum(retriesTotal);
    print("   ");
  }
  return true;
}

static bool sendCrc(u32 crc) {
  for (u32 k = 0; k < 4; k++) {
    u16 w = (u16)(CMD_WCRC | (k << 8) | ((crc >> (8 * k)) & 0xFF));
    bool ok = false;
    for (u32 attempt = 0; attempt < MAX_RETRIES && !ok; attempt++) {
      exchange(w);
      Link::wait(2);
      ok = exchange(w) == w;
    }
    if (!ok)
      return false;
  }
  return true;
}

static u16 statusOf() {
  exchange(CMD_STATUS);
  Link::wait(2);
  return exchange(CMD_STATUS);
}

static const char* writeStateText(u8 st) {
  switch (st) {
    case WS_OK: return "written and checked: OK";
    case WS_CRC: return "refused: the GBA got\ndifferent data (CRC)";
    case WS_ERASE: return "Flash ERASE failed";
    case WS_PROGRAM: return "WRITE failed (chip did\nnot answer)";
    case WS_VERIFY: return "CHECK failed: the save on\nthe cartridge is different";
    case WS_UNSUPPORTED: return "this save memory cannot\nbe written";
  }
  return "no answer from the GBA";
}

// Hold SELECT and press A: write. B: cancel.
static bool confirmWrite() {
  uiStage = 1;
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_B))
      return false;
    if (key_hit(KEY_A) && key_is_down(KEY_SELECT))
      return true;
  }
}

static void writeAborted(const char* msg) {
  logStart();
  logS("write: not written: ");
  logS(msg);
  logEnd();
  sendDone();
  print("\n\n");
  print(msg);
  print("\n\nNothing was written. The\n.sav file is unchanged.\n\nSTART: back to the menu");
  uiStage = 3;
  waitForKey(KEY_START);
}

static void doWrite(bool testMode) {
  uiStage = 0;
  metaWriteState = 0;
  metaWrittenCrc = 0;
  keepFlash = true;

  cls();
  print("WRITE A SAVE TO THE CARTRIDGE\n\n");
  Source src = inspectSource();
  logStart();
  logS("write: source kind ");
  logN(src.kind);
  logS(" (1 prepared, 2 previous backup, 3 raw), size ");
  logN(src.size);
  logEnd();
  if (src.problem) {
    logStart();
    logS("write: source problem: ");
    logS(src.problem);
    logEnd();
    print("Cannot write:\n");
    print(src.problem);
    print("\n\nNothing was written.\n\nSTART: back to the menu");
    uiStage = 3;
    waitForKey(KEY_START);
    return;
  }
  print("Save to write (.sav file):\n");
  print(src.kind == SRC_PREPARED ? " prepared on the PC\n"
        : src.kind == SRC_BACKUP ? " backup from the last run\n"
                                 : " plain save file\n");
  if (src.size) {
    print(" size ");
    printNum(src.size);
    print(" bytes\n");
  }
  print("\nFirst the GBA reads the\ncartridge's save (backup).\nNothing is written before\nyou confirm.\n\n");
  print("1. Insert the game into the\n   GBA (GBA switched off)\n2. Press A here (B: back)\n3. Hold START + SELECT on the\n   GBA and switch it on");
  uiStage = 4;
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_B)) {
      keepFlash = false;
      return;
    }
    if (key_hit(KEY_A))
      break;
  }
  uiStage = 0;

  Cart c;
  if (!connectAndRead(testMode, c, false)) {
    keepFlash = false;
    return;
  }
  cls();
  printCart(c);
  if (c.crcPocket != c.crcGba) {
    writeAborted("The backup read failed\n(CRC mismatch). Try again.");
    keepFlash = false;
    return;
  }
  u32 size = c.saveSize;
  if (!c.writable) {
    writeAborted(c.chipClass == CHIP_FLASH_UNKNOWN
                     ? "Unknown Flash chip: this\ntool does not write it."
                     : "This save memory cannot\nbe written by this tool.");
    keepFlash = false;
    return;
  }
  if (src.size && src.size != size) {
    if (c.chipClass == CHIP_SRAM_REPRO && src.size == 0x20000)
      writeAborted("The file is 128 KB, the\ncartridge has 64 KB SRAM.\nThe save must be converted\nfor this cartridge first.");
    else
      writeAborted("The file and the cartridge\nsave have different sizes.");
    keepFlash = false;
    return;
  }
  u32 srcCrc = ownFlashCrc(size);
  logStart();
  logS("write: new save CRC ");
  logH(srcCrc, 8);
  logS(", cartridge now ");
  logH(c.crcGba, 8);
  logEnd();
  if (srcCrc == c.crcGba) {
    writeAborted("The cartridge already has\nexactly this save.");
    keepFlash = false;
    return;
  }

  print("\nCartridge now: ");
  printHex32(c.crcGba);
  print("\nNew save:      ");
  printHex32(srcCrc);
  print("\n");
  printNum(size);
  print(" bytes");
  if (src.kind == SRC_RAW)
    print("\n(size taken from the game)");
  print("\n\nOVERWRITE the save on the\ncartridge? The old save is\nkept in the .sav file.\n\n");
  print("Hold SELECT + press A: WRITE\nB: cancel, change nothing");
  if (!confirmWrite()) {
    writeAborted("Canceled.");
    keepFlash = false;
    return;
  }
  logLine("write: confirmed by the user");

  cls();
  printCart(c);
  print("\nSending the new save...\n");
  if (!uploadSave(size) || !sendCrc(srcCrc)) {
    writeAborted("Sending the new save to the\nGBA failed.");
    keepFlash = false;
    return;
  }
  logStart();
  logS("write: new save sent, retries ");
  logN(retriesTotal);
  logEnd();

  // Keep the backup BEFORE anything is written to the cartridge. This
  // replaces the new save in our .sav, which the GBA now holds in its RAM.
  print("\nStoring the backup...");
  metaWrittenCrc = srcCrc;
  bool fullSave = size == FLASH_SIZE;
  if (!storeResult(ST_OK, c.type, size, c.crcPocket, c.crcGba)) {
    keepFlash = false;
    sendDone();
    print("\nBACKUP COULD NOT BE STORED.\nNothing was written to the\ncartridge. Your .sav file\nmay be damaged: copy the\nsave there again.\n\nSTART: back to the menu");
    uiStage = 3;
    waitForKey(KEY_START);
    return;
  }
  keepFlash = false;
  print(" OK\n\nWRITING - do not switch off\nor touch the GBA!\n");
  logLine("write: backup stored, sending COMMIT");

  u8 st = 0;
  u32 t0 = timeMs();
  bool committed = false;
  u32 lastAnswer = t0;
  while (timeMs() - t0 < COMMIT_TIMEOUT_MS && timeMs() - lastAnswer < 10000) {
    if (!committed) {
      exchange(CMD_COMMIT);
      Link::wait(2);
    }
    u16 r = statusOf();
    if ((r & 0xFF00) == CMD_STATUS) {
      lastAnswer = timeMs();
      st = (u8)r;
      if (st != WS_IDLE)
        committed = true;
      if (st > 100 && st != WS_IDLE)
        break;
      if (st <= 100) {
        tte_set_pos(0, 8 * 16);
        print("Writing: ");
        printNum(st);
        print("%   ");
      }
    }
    VBlankIntrWait();
  }
  metaWriteState = st > 100 && st != WS_IDLE ? st : 0xFF;
  logStart();
  logS("write: result ");
  logH(st, 2);
  logS(" (F1 OK, F2 CRC, F3 erase, F4 program, F5 verify, F6 unsupported) after ");
  logN(timeMs() - t0);
  logS(" ms");
  logEnd();
  sendDone();

  bool ok = st == WS_OK;
  if (!fullSave)
    writeMetaLog(ST_OK, c.type, size, c.crcPocket, c.crcGba, true);

  cls();
  printCart(c);
  print("\nResult:\n");
  print(writeStateText(metaWriteState));
  if (ok) {
    print("\n\nNew save on the cartridge:\n CRC32 ");
    printHex32(srcCrc);
  }
  print("\nOld save (backup) in .sav:\n CRC32 ");
  printHex32(c.crcPocket);
  if (metaWriteState == WS_CRC || metaWriteState == WS_UNSUPPORTED)
    print("\n\nNothing was written to the\ncartridge.");
  else if (!ok)
    print("\n\nThe cartridge save may be\ndamaged. Keep the .sav file!\nWriting it back = restore.");
  print("\n\nQuit the core (Analogue\nbutton > Quit) so the Pocket\nwrites the .sav file.");
  uiStage = 2;
  waitForKey(KEY_START);
}

// ===========================================================================

int main() {
  (void)*(volatile const char*)saveTypeTag;

  timeStart();
  crcInit();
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
    print("BACK UP a cartridge save:\n");
    print("1. Cable: small purple plug\n   into the Pocket\n");
    print("2. Insert the game into the\n   GBA (GBA switched off)\n");
    print("3. Press A here\n");
    print("4. Hold START + SELECT on the\n   GBA and switch it on\n\n");
    print("R: WRITE the .sav file to\n   the cartridge (asks first)\n\n");
    print("L: test mode (no multiboot)");
    bool testMode = false;
    bool write = false;
    while (true) {
      VBlankIntrWait();
      key_poll();
      if (key_hit(KEY_A))
        break;
      if (key_hit(KEY_R)) {
        write = true;
        break;
      }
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
    logS(write ? " (write)" : "");
    logS(testMode ? " (test mode: no multiboot) ===" : " ===");
    logEnd();

    if (write)
      doWrite(false);
    else
      doRead(testMode);
  }
}
