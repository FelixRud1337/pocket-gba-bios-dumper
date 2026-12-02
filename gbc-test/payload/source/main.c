// GBC boot ROM test, GBA side (sent to a GBA / GBA SP by multiboot).
//
// 1. Shows which test-bit combination this run uses and waits for A.
// 2. Writes the small Game Boy program (gbc_prog.h) into IWRAM. After the
//    switch, IWRAM is the GBC's VRAM, and with no cartridge the GB CPU slides
//    through the empty cartridge area (all 0x00 = NOP) into VRAM at 0x8000
//    (gbdev wiki, "Gameboy and Gameboy Color special modes and features").
// 3. Writes 0x0D000020 | (bits << 1) to the undocumented register 0x04000800
//    and switches to GBC mode (switch.s). The GB program shows its result
//    on this GBA's screen.
//
// See docs/GBC-BOOT-TEST.md.

#include <tonc.h>
#include <string.h>
#include "gbc_prog.h"

// The Pocket host patches the byte after this marker before it sends the
// payload (0..7 = test bits b3 b2 b1). 0x04 (only bit 3) is the known
// "skip the boot ROM" setting and the baseline.
__attribute__((used, aligned(4)))
volatile const unsigned char variantSlot[16] = "PGBCVARIANT:\x04";
#define VARIANT_INDEX 12

#define REG_TESTCTRL_DEFAULT 0x0D000020u   // value the GBA BIOS sets at boot
#define SWITCH_ADDR 0x03006000u            // upper IWRAM, outside the GBC VRAM area

extern const u8 gbc_switch_code[], gbc_switch_code_end[];

static void hex(char* out, u32 v, int digits) {
  static const char d[] = "0123456789ABCDEF";
  for (int i = digits - 1; i >= 0; i--) {
    out[i] = d[v & 0xF];
    v >>= 4;
  }
  out[digits] = 0;
}

int main(void) {
  irq_init(NULL);
  irq_add(II_VBLANK, NULL);
  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));

  u32 variant = variantSlot[VARIANT_INDEX];
  if (variant > 7)
    variant = 4;
  u32 value = REG_TESTCTRL_DEFAULT | (variant << 1);

  char buf[9];
  tte_write("GBC boot ROM test (GBA side)\n\n");
  tte_write("Test bits b3 b2 b1: ");
  char bits[4] = {(char)('0' + ((variant >> 2) & 1)), (char)('0' + ((variant >> 1) & 1)),
                  (char)('0' + (variant & 1)), 0};
  tte_write(bits);
  tte_write("\n0x04000800 = 0x");
  hex(buf, value, 8);
  tte_write(buf);
  tte_write("\n\nPress A on this GBA SP to\nswitch. It beeps once, then\nshows the result as numbers.\n\n"
            "Afterwards switch this GBA\noff and on again.");
  while (1) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_A))
      break;
  }
  tte_write("\n\nSwitching to GBC mode...");
  for (int i = 0; i < 30; i++)
    VBlankIntrWait();

  // Sound: master on, GB channels (PSG) at 100 %, sampling setting as the
  // BIOS uses for GBC mode (SOUNDBIAS high byte 0xC2 with bias 0x200). The GB
  // program beeps as a sign of life.
  REG_SNDSTAT = SSTAT_ENABLE;
  REG_SNDDSCNT = SDS_DMG100;
  REG_SNDBIAS = 0xC200;

  // From here on: no interrupts, no library calls (IWRAM gets overwritten).
  REG_IME = 0;
  REG_IE = 0;
  REG_IF = 0xFFFF;

  // Game Boy program into IWRAM. Each 32-bit IWRAM word holds 4 GBC VRAM
  // bytes; GB address 0x8000 + k is in IWRAM word k. The wiki lists the
  // bytes as "AA BB CC DD" with AA = bank 0 0x8000, but it is not clear
  // whether AA is the lowest or the highest byte of the word. So the program
  // goes into byte 0 AND byte 3 of each word (byte 3 would otherwise be
  // bank 1 0x9000, which the program never uses), bytes 1 and 2 are 0.
  vu32* iwram = (vu32*)0x03000000;
  for (u32 k = 0; k < GBC_PROG_SIZE; k++) {
    u32 b = (k == GBC_PROG_VARIANT_OFFSET) ? variant : gbc_prog[k];
    iwram[k] = b | (b << 24);
  }
  // The rest of the 16 KiB that becomes VRAM is cleared: blank tiles, an
  // empty tile map (tile 0 = blank tile at GB 0x9000) and attribute map.
  for (u32 k = GBC_PROG_SIZE; k < 0x1000; k++)
    iwram[k] = 0;

  // Picture position, as the BIOS prepares it before its own switch: BG2,
  // 256x256, identity scaling, the 160x144 GBC picture centred.
  REG_BG2CNT = 0x4180;
  REG_BG2PA = 0x100;
  REG_BG2PB = 0;
  REG_BG2PC = 0;
  REG_BG2PD = 0x100;
  REG_BG2X = -40 << 8;
  REG_BG2Y = -8 << 8;

  // Switch routine into upper IWRAM and run it there (ARM state).
  u32 len = (u32)(gbc_switch_code_end - gbc_switch_code);
  vu32* dst = (vu32*)SWITCH_ADDR;
  const u32* src = (const u32*)gbc_switch_code;
  for (u32 i = 0; i < (len + 3) / 4; i++)
    dst[i] = src[i];
  void (*run)(u32) = (void (*)(u32))SWITCH_ADDR;
  run(value);
  while (1) {
  }
}
