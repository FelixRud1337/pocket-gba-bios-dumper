// Feeds a received byte stream (from sm83_sim.py) into the Pocket's frame
// parser and checks the first good frame against the expected content.
#include <stdio.h>
#include <string.h>
#include "../common/frame.h"

static unsigned char stream[1 << 16], expect[4096];

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  // "lcd_on": the program may restart before it switches the LCD off, so the
  // saved registers are not the original ones; check variant and memory only.
  int skipRegs = argc > 3 && strcmp(argv[3], "lcd_on") == 0;
  int minGood = skipRegs ? 1 : 2;
  FILE* f = fopen(argv[1], "rb");
  size_t n = fread(stream, 1, sizeof stream, f);
  fclose(f);
  f = fopen(argv[2], "rb");
  size_t en = fread(expect, 1, sizeof expect, f);
  fclose(f);

  static GbctParser p;
  gbct_reset(&p);
  int good = 0, bad = 0, mismatch = 0;
  static unsigned char first[GBCT_BODY_LEN];
  for (size_t i = 0; i < n; i++) {
    int r = gbct_push(&p, stream[i]);
    if (r == 1) {
      if (good == 0) memcpy(first, p.body, GBCT_BODY_LEN);
      else if (memcmp(first, p.body, GBCT_OFS_IO) != 0) mismatch++;
      good++;
    } else if (r < 0) {
      bad++;
    }
  }
  int contentOk = good > 0 && first[0] == expect[0] &&
                  memcmp(first + GBCT_OFS_MEM, expect + GBCT_OFS_MEM, en - GBCT_OFS_MEM) == 0 &&
                  (skipRegs || memcmp(first, expect, GBCT_OFS_MEM) == 0);
  printf("  frames ok %d, bad checksum %d, differing %d, content %s\n", good, bad,
         mismatch, contentOk ? "OK" : "WRONG");
  return (good >= minGood && mismatch == 0 && contentOk) ? 0 : 1;
}
