// Link meter: the time-critical parts. Files named *.iwram.c are compiled as
// ARM code and run from IWRAM (fast 32-bit memory), so the loops below react
// within a few CPU cycles.
#include "meter.h"

// --- Time --------------------------------------------------------------------

u32 now(void) {
  u16 hi1, lo, hi2;
  do {
    hi1 = R_TM3D;
    lo = R_TM2D;
    hi2 = R_TM3D;
  } while (hi1 != hi2);
  return ((u32)hi1 << 16) | lo;
}

void waitCycles(u32 c) {
  u32 t = now();
  while (now() - t < c) {
  }
}

// --- Responder state (shared with meter.c) ----------------------------------
volatile u16 rsPending = 0;   // command waiting for the next NOP
volatile u16 rsAction = 0;    // command the main loop must carry out
volatile u16 rsBaud = 3;
volatile u32 rsLastIrq = 0;
volatile u32 rsIrqCount = 0;
u16 rsStats[ST_COUNT];

// Multi-Play child: called for every finished transfer. Whatever we write to
// SIOMLT_SEND goes out with the NEXT transfer.
void responderIsr(void) {
  u16 v = R_SIOMULTI0;   // what the parent sent
  u16 reply;
  rsLastIrq = now();
  rsIrqCount++;
  if (v < 0x8000) {
    reply = v ^ ECHO_XOR;
  } else if (v == CMD_HELLO) {
    reply = RPL_HELLO;
  } else if (v == CMD_NOP) {
    reply = RPL_IDLE;
    if (rsPending) {
      rsAction = rsPending;
      rsPending = 0;
    }
  } else {
    switch (v & 0xFF00) {
      case CMD_BAUD:
        reply = v;
        rsBaud = v & 3;
        R_SIOCNT = (R_SIOCNT & ~3) | (v & 3);   // between transfers: allowed
        break;
      case CMD_NORMAL:
      case CMD_SWAP:
      case CMD_DONE:
        reply = v;
        rsPending = v;
        break;
      case CMD_STAT: {
        u32 i = v & 0xFF;
        reply = i < ST_COUNT ? STAT_REPLY(i, rsStats[i]) : RPL_IDLE;
        break;
      }
      default:
        reply = RPL_IDLE;
    }
  }
  R_SIOMLT_SEND = reply;
}

// --- Normal mode, receiving side (external clock) ---------------------------
// Polls with interrupts off. After every word it re-arms at once (before it
// even looks at the word), so the gap the master needs is as small as possible.
void normalSlave(u32 nmax, u16* st) {
  u32 next = 0, rx = 0, ok = 0, bad = 0, miss = 0, flags = 0;
  R_RCNT = 0;
  R_SIOCNT = SIO_LEN32;
  R_SIODATA32 = ~testWord(0);
  R_SIOCNT = SIO_LEN32 | SIO_START;
  u32 last = now();
  u32 limit = 2 * CYCLES_PER_SEC;   // first word: up to 2 s
  while (1) {
    if (!(R_SIOCNT & SIO_START)) {
      u32 v = R_SIODATA32;
      R_SIODATA32 = ~testWord(next + 1);
      R_SIOCNT = SIO_LEN32 | SIO_START;
      rx++;
      last = now();
      limit = US(20000);   // then: 20 ms of silence = the master stopped
      if (v == END_WORD) {
        flags |= FL_END;
        break;
      }
      u32 idx = v >> 16;
      if ((v & 0xFFFF) == (testWord(idx) & 0xFFFF) && idx >= next && idx < nmax) {
        miss += idx - next;
        ok++;
        next = idx + 1;
      } else {
        bad++;
        next++;
      }
    } else if (now() - last > limit) {
      flags |= rx ? FL_TIMEOUT : FL_NOSTART;
      break;
    }
  }
  R_SIOCNT = SIO_LEN32 | SIO_IDLE_SO;   // start bit off = stop listening
  st[ST_RX] = rx;
  st[ST_OK] = ok;
  st[ST_BAD] = bad;
  st[ST_MISS] = miss;
  st[ST_FLAGS] = flags;
}

// --- Normal mode, sending side (internal clock) -----------------------------
void normalMaster(u32 fast, u32 gap, u32 n, NormalResult* r) {
  u32 cnt = SIO_LEN32 | SIO_INTCLK | (fast ? SIO_2MHZ : 0);
  r->cycles = r->hung = r->siHigh = 0;
  r->backZero = r->backOnes = r->backMatch = r->backOther = 0;
  R_RCNT = 0;
  R_SIOCNT = cnt;
  u32 t0 = now();
  for (u32 k = 0; k <= n; k++) {
    u32 w = k < n ? testWord(k) : END_WORD;
    if (R_SIOCNT & SIO_SI)
      r->siHigh++;
    R_SIODATA32 = w;
    R_SIOCNT = cnt | SIO_START;
    u32 guard = 0;
    while (R_SIOCNT & SIO_START) {
      if (++guard > 400000) {
        r->hung++;
        R_SIOCNT = cnt;
        break;
      }
    }
    u32 back = R_SIODATA32;
    u32 t = now();
    if (k == n)
      break;   // the END word is not part of the measurement
    r->cycles = t - t0;
    if (back == 0)
      r->backZero++;
    else if (back == 0xFFFFFFFFu)
      r->backOnes++;
    else if (back == ~w)
      r->backMatch++;
    else
      r->backOther++;
    if (gap)
      while (now() - t < gap) {
      }
  }
}

// --- Multi-Play, parent side ------------------------------------------------
// Sends n+1 values; for each of the last n, the child's answer to the
// previous value must arrive.
void multiMaster(u32 gap, u32 n, MultiResult* r) {
  u16 cnt = (R_SIOCNT & 3) | SIO_MULTI;
  r->cycles = r->ok = r->stale = r->none = r->other = r->errFlag = r->hung = 0;
  u16 prev = 0;
  u32 t0 = now();
  for (u32 k = 1; k <= n + 1; k++) {
    u16 v = (u16)(k & 0x7FFF);
    R_SIOMLT_SEND = v;
    R_SIOCNT = cnt | SIO_START;
    u32 guard = 0;
    while (R_SIOCNT & SIO_START) {
      if (++guard > 400000) {
        r->hung++;
        break;
      }
    }
    u16 c = R_SIOCNT;
    u16 back = R_SIOMULTI1;
    u32 t = now();
    if (k > 1) {
      if (c & SIO_ERROR)
        r->errFlag++;
      if (back == (prev ^ ECHO_XOR))
        r->ok++;
      else if (back == ((u16)(prev - 1) ^ ECHO_XOR))
        r->stale++;
      else if (back == 0xFFFF)
        r->none++;
      else
        r->other++;
      r->cycles = t - t0;
    } else {
      t0 = t;   // timing starts after the first transfer
    }
    prev = v;
    if (gap)
      while (now() - t < gap) {
      }
  }
}
