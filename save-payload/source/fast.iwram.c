// Fast mode (v0.6.0): after the cable has been turned around (small plug in
// this GBA), the GBA is the clock master and sends the save in Normal mode,
// 32 bit, 2 MHz. The Pocket only listens: this direction has no way back.
// So the whole save is sent three times; the Pocket keeps every 1 KiB block
// whose CRC32 matches and takes missing ones from the next round.
// Measured with the link meter (link-meter/): 2000 of 2000 words arrived at
// 2 MHz without any pause, here we keep 5 us between words to be safe.
// ARM code in IWRAM (file name *.iwram.c), so the timing is exact.
#include <tonc.h>

#define R_SIODATA32 (*(vu32*)0x04000120)
#define R_SIOCNT    (*(vu16*)0x04000128)
#define R_RCNT      (*(vu16*)0x04000134)
#define R_TM0D      (*(vu16*)0x04000100)
#define R_TM0C      (*(vu16*)0x04000102)
#define R_TM1D      (*(vu16*)0x04000104)
#define R_TM1C      (*(vu16*)0x04000106)

// Must match save-host/source/fast.iwram.c
#define FAST_BLOCK   1024
#define FAST_HDR     0xB10C0000u   // | (round << 8) | block
#define FAST_END     0xE11DE11Du
#define FAST_ROUNDS  3

#define NORMAL32_MASTER_2MHZ 0x1003
#define SIO_START 0x0080

#define US(n) ((u32)(n) * 16777u / 1000u)

static u32 cycles(void) {
  u16 hi1, lo, hi2;
  do {
    hi1 = R_TM1D;
    lo = R_TM0D;
    hi2 = R_TM1D;
  } while (hi1 != hi2);
  return ((u32)hi1 << 16) | lo;
}

static void waitCycles(u32 c) {
  u32 t = cycles();
  while (cycles() - t < c) {
  }
}

static void sendWord(u32 w) {
  R_SIODATA32 = w;
  R_SIOCNT = NORMAL32_MASTER_2MHZ | SIO_START;
  // The master always finishes (it makes the clock); the guard is only a
  // safety net in case the link hardware misbehaves.
  for (u32 guard = 0; (R_SIOCNT & SIO_START) && guard < 100000; guard++) {
  }
  waitCycles(US(5));
}

// data: the save (size bytes, a multiple of 4, 4-byte aligned).
// blockCrc[b]: CRC32 of block b (computed by the caller).
void fastSend(const u8* data, u32 size, const u32* blockCrc) {
  R_TM0C = 0;
  R_TM1C = 0;
  R_TM0D = 0;
  R_TM1D = 0;
  R_TM1C = 0x0084;   // cascade
  R_TM0C = 0x0080;   // every CPU cycle

  R_RCNT = 0;
  R_SIOCNT = NORMAL32_MASTER_2MHZ;
  u32 blocks = (size + FAST_BLOCK - 1) / FAST_BLOCK;
  for (u32 r = 0; r < FAST_ROUNDS; r++) {
    for (u32 b = 0; b < blocks; b++) {
      u32 start = b * FAST_BLOCK;
      u32 len = size - start < FAST_BLOCK ? size - start : FAST_BLOCK;
      const u32* w = (const u32*)(data + start);
      sendWord(FAST_HDR | (r << 8) | b);
      for (u32 i = 0; i < len / 4; i++)
        sendWord(w[i]);
      sendWord(blockCrc[b]);
      waitCycles(US(300));   // lets the Pocket find the block start again
    }
    waitCycles(US(500000));  // the Pocket checks the blocks in this pause
  }
  sendWord(FAST_END);
  R_SIOCNT = 0;
}

// ---------------------------------------------------------------------------
// Fast write (v0.7.0): the other direction. The cable stays as it is (small
// plug in the Pocket), the Pocket is the clock master and sends the new save
// in Normal mode, 32 bit, ~2 MHz; we only listen (our SI = its SO). Measured
// with the link meter: Pocket -> GBA works this way without turning the
// cable, only the way back is missing. So every 1 KiB block carries a CRC32
// and the Pocket asks afterwards, in Multi-Play, which pages arrived
// (main.c, CMD_FQUERY); the rest it sends the slow way.
//   header FASTW_HDR | block, the data words, CRC32 over header + data
//   (bytes in memory order), 5 us between words, 300 us between blocks,
//   FAST_END at the end.
#define FASTW_HDR        0xD47A0000u
#define NORMAL32_SLAVE   0x1000      // 32 bit, external clock (the Pocket's)

static u32 crcTab[256];

static void crcTabInit(void) {
  for (u32 i = 0; i < 256; i++) {
    u32 c = i;
    for (int k = 0; k < 8; k++)
      c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
    crcTab[i] = c;
  }
}

// CRC32 (reflected, like zlib) of the 4 bytes of w in memory order
static inline u32 crcWord(u32 c, u32 w) {
  c ^= w;
  c = (c >> 8) ^ crcTab[c & 0xFF];
  c = (c >> 8) ^ crcTab[c & 0xFF];
  c = (c >> 8) ^ crcTab[c & 0xFF];
  c = (c >> 8) ^ crcTab[c & 0xFF];
  return c;
}

static void armSlave(void) {
  R_SIOCNT = NORMAL32_SLAVE;          // also drops the bits of an unfinished word
  R_SIOCNT = NORMAL32_SLAVE | SIO_START;
}

// dst: where the save goes (4-byte aligned), size bytes.
// blockOk[b] is set to 1 for every block whose CRC matched. The words go
// straight to dst: copying a finished block took about as long as the 300 us
// pause (v0.7.0, v0.7.1), so the next block header got lost and only every
// second block arrived. A damaged block leaves wrong bytes in dst; the Pocket
// sends its page again, and the whole save is checked before writing.
// Returns the number of good blocks. Interrupts must be off.
u32 fastReceive(u8* dst, u32 size, u8* blockOk) {
  R_TM0C = 0;
  R_TM1C = 0;
  R_TM0D = 0;
  R_TM1D = 0;
  R_TM1C = 0x0084;   // cascade
  R_TM0C = 0x0080;   // every CPU cycle
  crcTabInit();

  u32 blocks = (size + FAST_BLOCK - 1) / FAST_BLOCK;
  u32 good = 0, state = 0, b = 0, n = 0, len = 0, crc = 0;
  u32* d = (u32*)dst;
  bool any = false, rearmed = true;
  R_RCNT = 0;
  armSlave();
  u32 last = cycles();
  while (true) {
    if (!(R_SIOCNT & SIO_START)) {
      u32 w = R_SIODATA32;
      R_SIOCNT = NORMAL32_SLAVE | SIO_START;   // ready for the next word at once
      last = cycles();
      any = true;
      rearmed = false;
      if (w == FAST_END)
        break;
      if (state == 0) {
        if ((w >> 16) == (FASTW_HDR >> 16) && (w & 0xFFFF) < blocks) {
          b = w & 0xFFFF;
          u32 rest = size - b * FAST_BLOCK;
          len = (rest < FAST_BLOCK ? rest : FAST_BLOCK) / 4;
          n = 0;
          d = (u32*)(dst + b * FAST_BLOCK);
          if (blockOk[b]) {   // will be overwritten, so it counts again
            blockOk[b] = 0;
            good--;
          }
          crc = crcWord(0xFFFFFFFF, w);
          state = 1;
        }
      } else if (state == 1) {
        d[n++] = w;
        crc = crcWord(crc, w);
        if (n == len)
          state = 2;
      } else {
        if (~crc == w) {
          blockOk[b] = 1;
          good++;
        }
        state = 0;
      }
    } else {
      u32 idle = cycles() - last;
      // nothing at all (the Pocket chose the slow way), or the end word got lost
      if (idle > (any ? US(100000) : US(150000)))
        break;
      if (!rearmed && idle > US(100)) {
        // pause between blocks: start on a clean word, so a lost clock
        // pulse cannot shift the next block
        armSlave();
        rearmed = true;
        state = 0;
      }
    }
  }
  R_SIOCNT = 0;
  return good;
}
