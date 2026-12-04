// Link meter: the test sequence and the result screens. Shared by the
// Pocket ROM and the GBA payload. See link-meter/README.md.
#include "meter.h"
#include <string.h>

// --- What is measured --------------------------------------------------------
static const u16 gapUs[] = {0, 2, 5, 10, 20, 50, 100};
#define NORMAL_WORDS 2000

typedef struct {
  u8 baud;   // 0 = 9600, 1 = 38400, 2 = 57600, 3 = 115200 bps
  u8 gap;    // index into gapUs
  u16 n;     // transfers
} MultiCase;

static const MultiCase multiCases[] = {
    {3, 0, 2000}, {3, 3, 2000}, {3, 5, 2000}, {3, 6, 2000},
    {2, 4, 1000}, {1, 4, 500},  {0, 4, 150},
};
#define MULTI_COUNT (sizeof(multiCases) / sizeof(multiCases[0]))
static const u8 normalGaps[] = {0, 1, 2, 3, 4, 5};   // indexes into gapUs
#define NGAPS (sizeof(normalGaps) / sizeof(normalGaps[0]))

static const char* const baudName[] = {"9k6", "38k", "57k", "115k"};

// --- Text helpers ------------------------------------------------------------
char* fmtNum(char* buf, u32 v) {
  int i = 10;
  buf[i] = '\0';
  do {
    buf[--i] = (char)('0' + v % 10);
    v /= 10;
  } while (v && i > 0);
  return &buf[i];
}

// KB/s with one decimal ("12.3")
char* fmtRate(char* buf, u32 bytes, u32 cycles) {
  if (!cycles) {
    strcpy(buf, "-");
    return buf;
  }
  u32 r10 = (u32)((u64)bytes * CYCLES_PER_SEC * 10 / 1024 / cycles);
  char num[11];
  char* n = fmtNum(num, r10 / 10);
  strcpy(buf, n);
  u32 l = strlen(buf);
  buf[l] = '.';
  buf[l + 1] = (char)('0' + r10 % 10);
  buf[l + 2] = '\0';
  return buf;
}

// A line being built
static char line[128];
static void lc(const char* s) { strncat(line, s, sizeof(line) - strlen(line) - 1); }
static void ln(u32 v) {
  char b[11];
  lc(fmtNum(b, v));
}
static void lnPad(u32 v, int w) {
  char b[11];
  char* s = fmtNum(b, v);
  for (int pad = w - (int)strlen(s); pad > 0; pad--)
    lc(" ");
  lc(s);
}

// Result lines for the screen pages
#define MAX_LINES 40
static char lines[MAX_LINES][32];
static u8 pageStart[4];
static int lineCount = 0;

static void addLine(void) {
  note(line);
  if (lineCount < MAX_LINES) {
    u32 l = strlen(line);
    if (l > 30)
      l = 30;   // one screen row
    memcpy(lines[lineCount], line, l);
    lines[lineCount][l] = '\0';
    lineCount++;
  }
  line[0] = '\0';
}

void timeStart(void) {
  R_TM2C = 0;
  R_TM3C = 0;
  R_TM2D = 0;
  R_TM3D = 0;
  R_TM3C = 0x0084;   // count up when timer 2 overflows
  R_TM2C = 0x0080;   // every CPU cycle (16.78 MHz)
}

// ===========================================================================
// Controller (parent in Multi-Play, master in Normal mode)
// ===========================================================================

static u16 xfer(u16 v) {
  R_SIOMLT_SEND = v;
  R_SIOCNT = (R_SIOCNT & 3) | SIO_MULTI | SIO_START;
  u32 guard = 0;
  while ((R_SIOCNT & SIO_START) && ++guard < 400000) {
  }
  return R_SIOMULTI1;
}

// Command + NOP: the answer to the command comes back with the NOP.
static u16 ask(u16 cmd) {
  xfer(cmd);
  waitCycles(US(300));
  u16 r = xfer(CMD_NOP);
  waitCycles(US(300));
  return r;
}

static void multiMode(u32 baud) {
  R_RCNT = 0;
  R_SIOCNT = SIO_MULTI | baud;
}

// Waits for the responder. quiet: first try for half a second without
// touching the screen. Returns 0 if the user pressed B.
static int connect(int quiet) {
  multiMode(3);
  for (u32 tries = 0;; tries++) {
    if (ask(CMD_HELLO) == RPL_HELLO)
      return 1;
    if (quiet && tries < 50) {
      waitCycles(US(10000));
      continue;
    }
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_B))
      return 0;
    if (tries % 30 == 0) {
      tte_set_pos(0, 8 * 15);
      if (R_SIOCNT & SIO_SI)
        out("This device has the LARGE\n(grey) plug. Turn the cable\naround!                    ");
      else
        out("Waiting for the other side \n(B = cancel)                \n                            ");
    }
  }
}

static int setBaud(u32 b) {
  xfer((u16)(CMD_BAUD | b));
  multiMode(b);
  waitCycles(US(3000));
  if (xfer(CMD_NOP) == (CMD_BAUD | b))
    return 1;
  // Something went wrong: both sides fall back to 115200 bps. The responder
  // does that on its own after 2 seconds without a transfer.
  multiMode(3);
  waitCycles(CYCLES_PER_SEC * 5 / 2);
  return 0;
}

static u32 bestMultiRate10 = 0, bestNormalRate10 = 0;
static u32 bestMultiCycles = 0, bestMultiBytes = 0;
static u32 bestNormalCycles = 0, bestNormalBytes = 0;
static int backWorks = 0, backNone = 0;

static u32 rate10(u32 bytes, u32 cycles) {
  return cycles ? (u32)((u64)bytes * CYCLES_PER_SEC * 10 / 1024 / cycles) : 0;
}

static void runMultiCase(const MultiCase* c) {
  char rb[16];
  MultiResult r;
  line[0] = '\0';
  lc("MP ");
  lc(baudName[c->baud]);
  lc(" g");
  lnPad(gapUs[c->gap], 3);
  lc(" ");
  if (c->baud != 3 && !setBaud(c->baud)) {
    lc("switch failed");
    addLine();
    return;
  }
  REG_IME = 0;
  multiMaster(US(gapUs[c->gap]), c->n, &r);
  REG_IME = 1;
  if (c->baud != 3 && !setBaud(3)) {
    connect(1);
  }
  lnPad(r.ok, 4);
  lc("/");
  ln(c->n);
  lc(" ");
  lc(fmtRate(rb, c->n * 2, r.cycles));
  addLine();
  if (r.ok != c->n || r.stale || r.none || r.other || r.errFlag || r.hung) {
    line[0] = '\0';
    lc("  late");
    ln(r.stale);
    lc(" none");
    ln(r.none);
    lc(" oth");
    ln(r.other);
    lc(" err");
    ln(r.errFlag + r.hung);
    addLine();
  } else {
    u32 rt = rate10(c->n * 2, r.cycles);
    if (rt > bestMultiRate10) {
      bestMultiRate10 = rt;
      bestMultiCycles = r.cycles;
      bestMultiBytes = c->n * 2;
    }
  }
}

static int readStats(u16* st) {
  for (u32 i = 0; i < ST_COUNT; i++) {
    int got = 0;
    for (int tries = 0; tries < 8 && !got; tries++) {
      u16 r = ask((u16)(CMD_STAT | i));
      if ((r & 0xF800) == (0xA000 | (i << 11))) {
        st[i] = r & 0x7FF;
        got = 1;
      }
    }
    if (!got)
      return 0;
  }
  return 1;
}

static void runNormalCase(u32 fast, u32 gi) {
  char rb[16];
  NormalResult r;
  u16 st[ST_COUNT];
  u32 cfg = (fast ? CFG_FAST : 0) | gi;
  line[0] = '\0';
  lc(fast ? "N 2M " : "N256k");
  lc(" g");
  lnPad(gapUs[gi], 2);
  lc(" ");
  if (ask((u16)(CMD_NORMAL | cfg)) != (CMD_NORMAL | cfg)) {
    lc("no answer");
    addLine();
    connect(1);
    return;
  }
  waitCycles(US(30000));   // the responder switches to Normal mode
  REG_IME = 0;
  normalMaster(fast, US(gapUs[gi]), NORMAL_WORDS, &r);
  REG_IME = 1;
  waitCycles(US(60000));   // it stops after END (or 20 ms without words)
  if (!connect(1) || !readStats(st)) {
    lc("no stats");
    addLine();
    return;
  }
  lc("ok");
  lnPad(st[ST_OK], 4);
  if (st[ST_OK] == NORMAL_WORDS && !st[ST_BAD] && !st[ST_MISS] && !r.hung) {
    lc(" ");
    lc(fmtRate(rb, NORMAL_WORDS * 4, r.cycles));
    u32 rt = rate10(NORMAL_WORDS * 4, r.cycles);
    if (rt > bestNormalRate10) {
      bestNormalRate10 = rt;
      bestNormalCycles = r.cycles;
      bestNormalBytes = NORMAL_WORDS * 4;
    }
  } else {
    lc(" bad");
    ln(st[ST_BAD]);
    lc(" mis");
    ln(st[ST_MISS]);
  }
  addLine();
  // Details: only into the log
  line[0] = '\0';
  lc("   detail: rx ");
  ln(st[ST_RX]);
  lc(" flags ");
  ln(st[ST_FLAGS]);
  lc(" hung ");
  ln(r.hung);
  lc(" siHigh ");
  ln(r.siHigh);
  lc(" back zero/ones/match/other ");
  ln(r.backZero);
  lc("/");
  ln(r.backOnes);
  lc("/");
  ln(r.backMatch);
  lc("/");
  ln(r.backOther);
  lc(" time ");
  ln(r.cycles / 16777);
  lc(" ms");
  note(line);
  line[0] = '\0';
  if (r.backMatch == NORMAL_WORDS)
    backWorks++;
  if (r.backZero == NORMAL_WORDS || r.backOnes == NORMAL_WORDS)
    backNone++;
}

static void secondsFor128k(u32 bytes, u32 cycles) {
  if (!bytes) {
    lc(" -");
    return;
  }
  // 131072 bytes take cycles * 131072 / bytes
  u32 s10 = (u32)((u64)cycles * 131072 * 10 / bytes / CYCLES_PER_SEC);
  lc(" (128 KB: ");
  ln(s10 / 10);
  lc(".");
  ln(s10 % 10);
  lc(" s)");
}

static void showPages(const char* footer) {
  int pages = 3;
  int page = 0;
  while (1) {
    cls();
    int from = pageStart[page], to = page + 1 < pages ? pageStart[page + 1] : lineCount;
    for (int i = from; i < to && i - from < 17; i++) {
      out(lines[i]);
      out("\n");
    }
    tte_set_pos(0, 8 * 18);
    out("A: next page  ");
    out(footer);
    while (1) {
      VBlankIntrWait();
      key_poll();
      if (key_hit(KEY_A)) {
        page = (page + 1) % pages;
        break;
      }
      if (key_hit(KEY_START))
        return;
    }
  }
}

int runController(int allowSwap) {
  char rb[16];
  lineCount = 0;
  bestMultiRate10 = bestNormalRate10 = 0;
  bestMultiCycles = bestMultiBytes = bestNormalCycles = bestNormalBytes = 0;
  backWorks = backNone = 0;
  REG_IE &= ~IRQ_SERIAL;   // the controller does not use the serial IRQ

  cls();
  out("Link meter: ");
  out(deviceName);
  out(" sends\n\n");
  if (!connect(0))
    return 0;
  out("Connected. Measuring...\n(takes about 30 seconds)\n\n");

  line[0] = '\0';
  lc("== measured by ");
  lc(deviceName);
  lc(" ==");
  note(line);

  pageStart[0] = (u8)lineCount;
  line[0] = '\0';
  lc("Multi-Play 16 bit  ok   KB/s");
  addLine();
  for (u32 i = 0; i < MULTI_COUNT; i++) {
    out(".");
    runMultiCase(&multiCases[i]);
  }

  pageStart[1] = (u8)lineCount;
  line[0] = '\0';
  lc("Normal 32 bit: ");
  lc(deviceName);
  lc(" sends");
  addLine();
  for (u32 f = 0; f < 2; f++)
    for (u32 g = 0; g < NGAPS; g++) {
      out(".");
      runNormalCase(f, normalGaps[g]);
    }

  pageStart[2] = (u8)lineCount;
  line[0] = '\0';
  lc("Summary (fastest error-free)");
  addLine();
  line[0] = '\0';
  lc("Multi-Play: ");
  lc(bestMultiRate10 ? fmtRate(rb, bestMultiBytes, bestMultiCycles) : "none");
  lc(" KB/s");
  addLine();
  line[0] = '\0';
  secondsFor128k(bestMultiBytes, bestMultiCycles);
  addLine();
  line[0] = '\0';
  lc("Normal 32: ");
  lc(bestNormalRate10 ? fmtRate(rb, bestNormalBytes, bestNormalCycles) : "none");
  lc(" KB/s");
  addLine();
  line[0] = '\0';
  secondsFor128k(bestNormalBytes, bestNormalCycles);
  addLine();
  line[0] = '\0';
  lc("Way back (other -> ");
  lc(deviceName);
  lc("):");
  addLine();
  line[0] = '\0';
  if (backWorks)
    lc(" WORKS in Normal mode");
  else if (backNone)
    lc(" nothing arrived");
  else
    lc(" unclear (see log)");
  addLine();

  if (allowSwap) {
    showPages("START: on");
    cls();
    out("Next: the same test the\nother way round (the GBA\nsends, the cable is turned\naround).\n\n");
    out("A: yes, do it\nB: no, finish here");
    while (1) {
      VBlankIntrWait();
      key_poll();
      if (key_hit(KEY_A)) {
        ask(CMD_SWAP);
        return 1;
      }
      if (key_hit(KEY_B)) {
        ask(CMD_DONE);
        return 0;
      }
    }
  }
  ask(CMD_DONE);
  showPages("START: end");
  return 0;
}

// ===========================================================================
// Responder (child in Multi-Play, slave in Normal mode)
// ===========================================================================

int runResponder(void) {
  char nb[11];
  cls();
  out("Link meter: ");
  out(deviceName);
  out(" answers\n\nKeep both devices switched on.\n\n");

  rsPending = rsAction = 0;
  rsBaud = 3;
  rsLastIrq = now();
  R_RCNT = 0;
  R_SIOCNT = SIO_MULTI | 3;
  R_SIOMLT_SEND = RPL_IDLE;
  irq_set(II_SERIAL, responderIsr, 0);   // slot 0 = highest priority
  R_SIOCNT = SIO_MULTI | 3 | SIO_IRQ;

  u32 runs = 0, lastCount = 0, row = 2;
  while (1) {
    u16 act = rsAction;
    if (act) {
      rsAction = 0;
      if ((act & 0xFF00) == CMD_SWAP)
        return 1;
      if ((act & 0xFF00) == CMD_DONE)
        return 0;
      if ((act & 0xFF00) == CMD_NORMAL) {
        u32 cfg = act & 0xFF;
        REG_IME = 0;
        normalSlave(NORMAL_WORDS, rsStats);
        // back to Multi-Play child, 115200 bps
        R_SIOCNT = SIO_MULTI | 3;
        R_SIOMLT_SEND = RPL_IDLE;
        rsBaud = 3;
        REG_IF = IRQ_SERIAL;
        R_SIOCNT = SIO_MULTI | 3 | SIO_IRQ;
        rsLastIrq = now();
        REG_IME = 1;
        runs++;
        line[0] = '\0';
        lc((cfg & CFG_FAST) ? "RX N 2M " : "RX N256k");
        lc(" g");
        lnPad(gapUs[(cfg & 0xF) < 7 ? (cfg & 0xF) : 0], 2);
        lc(" ok");
        lnPad(rsStats[ST_OK], 4);
        lc(" b");
        ln(rsStats[ST_BAD]);
        lc(" m");
        ln(rsStats[ST_MISS]);
        lc(" f");
        ln(rsStats[ST_FLAGS]);
        note(line);
        if (row > 17) {
          cls();
          row = 0;
        }
        tte_set_pos(0, 8 * row++);
        out(line);
        line[0] = '\0';
      }
    }
    // Watchdog: a failed speed change must not strand us
    if (rsBaud != 3 && now() - rsLastIrq > 2 * CYCLES_PER_SEC) {
      R_SIOCNT = SIO_MULTI | 3 | SIO_IRQ;
      rsBaud = 3;
      note("RX baud watchdog: back to 115200");
    }
    if (rsIrqCount - lastCount > 4096 || (runs == 0 && rsIrqCount != lastCount)) {
      lastCount = rsIrqCount;
      tte_set_pos(0, 8 * 19);
      out("transfers: ");
      out(fmtNum(nb, lastCount));
    }
  }
}
