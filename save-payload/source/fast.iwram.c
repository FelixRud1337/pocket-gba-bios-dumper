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
