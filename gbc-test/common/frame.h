// Frame format of the GBC boot ROM test and a small parser for it.
// Pure C without GBA headers, so it can also be tested on a PC
// (gbc-test/test/run-sim-test.sh). See docs/GBC-BOOT-TEST.md.
//
// The Game Boy program (gbc_prog.h) sends, forever:
//   "GBCT"                   magic (not part of the checksum)
//   variant         1 byte   test-bit combination (0..7), set by the GBA payload
//   registers      10 bytes  A F B C D E H L SPlo SPhi as found at start
//   memory       2304 bytes  GB address 0x0000-0x08FF (boot ROM area)
//   io            128 bytes  GB address 0xFF00-0xFF7F (I/O registers)
//   checksum        2 bytes  16-bit sum of the 2443 bytes above, little endian
#pragma once
#include <stdint.h>

#define GBCT_REGS_LEN   10
#define GBCT_MEM_LEN    0x900
#define GBCT_IO_LEN     0x80
#define GBCT_OFS_VARIANT 0
#define GBCT_OFS_REGS   1
#define GBCT_OFS_MEM    (GBCT_OFS_REGS + GBCT_REGS_LEN)
#define GBCT_OFS_IO     (GBCT_OFS_MEM + GBCT_MEM_LEN)
#define GBCT_OFS_SUM    (GBCT_OFS_IO + GBCT_IO_LEN)
#define GBCT_BODY_LEN   (GBCT_OFS_SUM + 2)   // 2445 bytes after the magic

typedef struct {
  uint8_t body[GBCT_BODY_LEN];
  uint32_t pos;      // bytes of body collected; 0 = searching for magic
  uint32_t window;   // last 4 bytes while searching
  int collecting;
} GbctParser;

static inline void gbct_reset(GbctParser* p) {
  p->pos = 0;
  p->window = 0;
  p->collecting = 0;
}

static inline uint16_t gbct_sum(const uint8_t* body) {
  uint16_t s = 0;
  for (uint32_t i = 0; i < GBCT_OFS_SUM; i++)
    s = (uint16_t)(s + body[i]);
  return s;
}

// Feed one received byte. Returns 0 while a frame is incomplete,
// 1 when a complete frame with a correct checksum is in p->body,
// -1 when a complete frame had a wrong checksum.
static inline int gbct_push(GbctParser* p, uint8_t b) {
  if (!p->collecting) {
    p->window = (p->window << 8) | b;
    if (p->window == 0x47424354u) {   // "GBCT"
      p->collecting = 1;
      p->pos = 0;
    }
    return 0;
  }
  p->body[p->pos++] = b;
  if (p->pos < GBCT_BODY_LEN)
    return 0;
  p->collecting = 0;
  p->window = 0;
  uint16_t want = (uint16_t)(p->body[GBCT_OFS_SUM] | (p->body[GBCT_OFS_SUM + 1] << 8));
  return gbct_sum(p->body) == want ? 1 : -1;
}
