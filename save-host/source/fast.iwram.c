// Fast mode (v0.6.0), Pocket side: listen in Normal mode (external clock)
// while the GBA, now holding the small plug, sends the save three times
// (see save-payload/source/fast.iwram.c). Polls with interrupts off.
// ARM code in IWRAM (file name *.iwram.c).
#include <tonc.h>

#define R_SIODATA32 (*(vu32*)0x04000120)
#define R_SIOCNT    (*(vu16*)0x04000128)
#define R_RCNT      (*(vu16*)0x04000134)
#define R_TM0D      (*(vu16*)0x04000100)
#define R_TM0C      (*(vu16*)0x04000102)
#define R_TM1D      (*(vu16*)0x04000104)
#define R_TM1C      (*(vu16*)0x04000106)
#define R_KEYINPUT  (*(vu16*)0x04000130)

// Must match save-payload/source/fast.iwram.c
#define FAST_BLOCK   1024
#define FAST_HDR     0xB10C0000u
#define FAST_END     0xE11DE11Du
#define MAX_BLOCKS   128

#define NORMAL32_SLAVE 0x1000
#define SIO_START 0x0080
#define US(n) ((u32)(n) * 16777u / 1000u)

typedef struct {
  u32 words;      // words received
  u32 headers;    // block headers seen
  u32 good;       // blocks with a matching CRC
  u32 badCrc;     // blocks with a wrong CRC
  u32 junk;       // words outside a block
  u32 resyncs;    // re-armed after a cut-off word
  u32 rounds;     // checking pauses
  u32 ms;         // from the first word to the end
} FastStats;

typedef u32 (*CrcFn)(const u8* data, u32 len);

static u32 cycles(void) {
  u16 hi1, lo, hi2;
  do {
    hi1 = R_TM1D;
    lo = R_TM0D;
    hi2 = R_TM1D;
  } while (hi1 != hi2);
  return ((u32)hi1 << 16) | lo;
}

static void arm(void) {
  R_SIOCNT = NORMAL32_SLAVE;
  R_SIOCNT = NORMAL32_SLAVE | SIO_START;
}

// Returns 0 = all blocks OK, 1 = cancelled with B before any data,
// 2 = data stopped with blocks missing.
u32 fastReceive(u8* dst, u32 size, CrcFn crc, FastStats* st) {
  static u8 good[MAX_BLOCKS];
  static u8 pending[MAX_BLOCKS];
  static u32 pendCrc[MAX_BLOCKS];
  u32 blocks = (size + FAST_BLOCK - 1) / FAST_BLOCK;
  if (blocks == 0 || blocks > MAX_BLOCKS)
    return 2;
  for (u32 b = 0; b < MAX_BLOCKS; b++)
    good[b] = pending[b] = 0;
  st->words = st->headers = st->good = st->badCrc = st->junk = 0;
  st->resyncs = st->rounds = st->ms = 0;

  R_TM0C = 0;
  R_TM1C = 0;
  R_TM0D = 0;
  R_TM1D = 0;
  R_TM1C = 0x0084;
  R_TM0C = 0x0080;

  R_RCNT = 0;
  arm();

  enum { WAIT_HDR, DATA, CRC } state = WAIT_HDR;
  u32 cur = 0, pos = 0, need = 0, first = 0, last = 0;
  bool started = false, rearmed = true;
  while (1) {
    if (!(R_SIOCNT & SIO_START)) {
      u32 w = R_SIODATA32;
      R_SIOCNT = NORMAL32_SLAVE | SIO_START;   // re-arm first
      if (!started) {
        // Before the first block header everything is noise (for example
        // from turning the cable around): ignore it.
        if ((w & 0xFFFFFC00u) != FAST_HDR || (w & 0xFF) >= blocks)
          continue;
        started = true;
        first = cycles();
      }
      last = cycles();
      rearmed = false;
      st->words++;
      if (state == WAIT_HDR) {
        if ((w & 0xFFFFFC00u) == FAST_HDR && (w & 0xFF) < blocks) {
          cur = w & 0xFF;
          pos = 0;
          u32 len = size - cur * FAST_BLOCK;
          need = (len < FAST_BLOCK ? len : FAST_BLOCK) / 4;
          state = DATA;
          st->headers++;
        } else if (w == FAST_END) {
          break;
        } else {
          st->junk++;
        }
      } else if (state == DATA) {
        if (!good[cur])
          ((u32*)(dst + cur * FAST_BLOCK))[pos] = w;
        if (++pos == need)
          state = CRC;
      } else {
        if (!good[cur]) {
          pendCrc[cur] = w;
          pending[cur] = 1;
        }
        state = WAIT_HDR;
      }
      continue;
    }
    u32 idle = cycles() - last;
    if (!started) {
      // Waiting for the GBA (the user turns the cable and presses A there)
      if (!(R_KEYINPUT & KEY_B))
        return 1;
      continue;
    }
    if (idle > US(80) && !rearmed) {
      // Pause in the data: start a fresh word, so a cut-off word cannot
      // shift all the following ones. An unfinished block is dropped.
      rearmed = true;
      if (state != WAIT_HDR)
        st->resyncs++;
      state = WAIT_HDR;
      arm();
    }
    if (idle > US(30000)) {
      // Pause between two rounds: check the new blocks
      bool any = false;
      for (u32 b = 0; b < blocks; b++) {
        if (!pending[b])
          continue;
        any = true;
        pending[b] = 0;
        u32 len = size - b * FAST_BLOCK;
        if (len > FAST_BLOCK)
          len = FAST_BLOCK;
        if (crc(dst + b * FAST_BLOCK, len) == pendCrc[b]) {
          good[b] = 1;
          st->good++;
        } else {
          st->badCrc++;
        }
      }
      if (any)
        st->rounds++;
      if (st->good == blocks)
        break;
      if (idle > US(3000000))
        break;   // the GBA stopped sending
    }
  }
  // Check what arrived in the last round (if the END word cut it short)
  for (u32 b = 0; b < blocks; b++) {
    if (!pending[b])
      continue;
    u32 len = size - b * FAST_BLOCK;
    if (len > FAST_BLOCK)
      len = FAST_BLOCK;
    if (crc(dst + b * FAST_BLOCK, len) == pendCrc[b]) {
      good[b] = 1;
      st->good++;
    } else {
      st->badCrc++;
    }
  }
  R_SIOCNT = NORMAL32_SLAVE;
  st->ms = (cycles() - first) / 16777;
  return st->good == blocks ? 0 : 2;
}
