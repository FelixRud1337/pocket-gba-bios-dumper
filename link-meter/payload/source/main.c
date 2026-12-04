// Link meter payload: runs on a real GBA / GBA SP (sent by multiboot, no
// cartridge needed). First it answers the Pocket's tests; after the cable has
// been turned around it runs the same tests itself. See link-meter/README.md.
#include "meter.h"

const char* deviceName = "GBA";

void out(const char* s) { tte_write(s); }
void cls(void) {
  tte_erase_screen();
  tte_set_pos(0, 0);
}
void note(const char* line) { (void)line; }   // the GBA has no log

void waitKey(u16 key) {
  while (1) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(key))
      return;
  }
}

int main(void) {
  irq_init(isr_master_nest);   // serial IRQ first, see docs/PROTOCOL.md
  irq_add(II_VBLANK, NULL);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));
  timeStart();

  if (runResponder() == 1) {
    // Part 2: the GBA becomes the sender
    cls();
    out("Link meter - part 2\n\n");
    out("1. Pull both cable plugs out.\n");
    out("2. Turn the cable around:\n");
    out("   SMALL (purple) plug into\n   this GBA, LARGE (grey)\n   plug into the Pocket.\n");
    out("3. Press A on this GBA.\n");
    waitKey(KEY_A);
    runController(0);
  }
  cls();
  out("Link meter: finished.\n\nYou can switch the GBA off.");
  while (1)
    VBlankIntrWait();
}
