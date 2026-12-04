// Link meter host: runs on the Analogue Pocket (openFPGA GBA core).
// Sends the payload by multiboot to a real GBA (no cartridge), then measures
// what the link port can do. The results go to the screen and into this
// ROM's SRAM (Saves/gba/common/pocket-link-meter.sav when the core is quit;
// read it with tools/read-log.ps1). See link-meter/README.md.

#include <tonc.h>
#include <string.h>

#define LINK_CABLE_MULTIBOOT_ASYNC_DISABLE_NESTED_IRQ   // see host/source/main.cpp
#include "LinkCableMultiboot.hpp"
#include "meter.h"
#include "payload_bin.h"   // generated from data/payload.bin (bin2o)

// Makes the core give this ROM 32 KiB of battery SRAM
extern "C" {
__attribute__((used, aligned(4))) const char saveTypeTag[] = "SRAM_V113";
}

LinkCableMultiboot::Async* linkCableMultibootAsync =
    new LinkCableMultiboot::Async();

constexpr u32 MB_MAX = 64 * 1024;
static u8 mbBuffer[MB_MAX] EWRAM_BSS __attribute__((aligned(4)));

// --- Log: SRAM 0x4000 "PLMT", text from 0x4100 (same place as the BIOS
// dumper, so tools/read-log.ps1 can read it) -------------------------------
#define SRAM ((vu8*)0x0E000000)
constexpr u32 LOG_OFFSET = 0x4100;
constexpr u32 LOG_END = 0x7FF0;
static u32 logPos = LOG_OFFSET;

static void logRaw(const char* s) {
  while (*s && logPos < LOG_END - 1)
    SRAM[logPos++] = (u8)*s++;
  SRAM[logPos] = 0;
}

extern "C" {
const char* deviceName = "Pocket";

void out(const char* s) { tte_write(s); }
void cls(void) {
  tte_erase_screen();
  tte_set_pos(0, 0);
}
void note(const char* line) {
  logRaw(line);
  logRaw("\n");
}
void waitKey(u16 key) {
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(key))
      return;
  }
}
}

static void logNum(const char* label, u32 v) {
  char b[11];
  logRaw(label);
  logRaw(fmtNum(b, v));
  logRaw("\n");
}

static bool sendPayload() {
  u32 size = payload_bin_size;
  u32 padded = (size + 15) & ~15u;
  if (padded > MB_MAX)
    return false;
  memset(mbBuffer, 0, padded);
  memcpy(mbBuffer, payload_bin, size);
  logNum("multiboot: payload bytes ", padded);

  if (!linkCableMultibootAsync->sendRom(mbBuffer, padded)) {
    logNum("multiboot: sendRom() refused, result ",
           (u32)(int)linkCableMultibootAsync->getDetailedResult(false));
    return false;
  }
  char b[11];
  while (linkCableMultibootAsync->isSending()) {
    VBlankIntrWait();
    tte_set_pos(0, 8 * 12);
    out("Players: ");
    out(fmtNum(b, (u32)linkCableMultibootAsync->playerCount()));
    out("   Sent: ");
    out(fmtNum(b, linkCableMultibootAsync->getPercentage()));
    out("%   ");
    key_poll();
    if (key_hit(KEY_SELECT)) {
      linkCableMultibootAsync->reset();
      logRaw("multiboot: canceled\n");
      return false;
    }
  }
  auto result = linkCableMultibootAsync->getDetailedResult();
  logNum("multiboot: result (0 = SUCCESS) ", (u32)(int)result);
  linkCableMultibootAsync->reset();
  return result == LinkCableMultiboot::Async::Result::SUCCESS;
}

int main() {
  (void)*(volatile const char*)saveTypeTag;

  irq_init(isr_master_nest);
  irq_add(II_SERIAL, LINK_CABLE_MULTIBOOT_ASYNC_ISR_SERIAL);
  irq_add(II_VBLANK, LINK_CABLE_MULTIBOOT_ASYNC_ISR_VBLANK);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));
  timeStart();

  // Fresh log
  const char magic[] = "PLMT";
  for (u32 i = 0; i < 4; i++)
    SRAM[0x4000 + i] = (u8)magic[i];
  logRaw("Pocket Link Meter v" METER_VERSION " - log\n");

  cls();
  out("Pocket Link Meter v" METER_VERSION "\n\n");
  out("Measures the link port.\n\n");
  out("1. Cable: SMALL (purple) plug\n   into the Pocket, LARGE\n   (grey) plug into the GBA\n");
  out("2. NO cartridge in the GBA,\n   GBA switched off\n");
  out("3. Press A here\n");
  out("4. Switch the GBA on\n\n");
  out("R: only answer (no multiboot,\n   the other side measures)");

  bool responderOnly = false;
  while (true) {
    VBlankIntrWait();
    key_poll();
    if (key_hit(KEY_A))
      break;
    if (key_hit(KEY_R)) {
      responderOnly = true;
      break;
    }
  }

  if (!responderOnly) {
    cls();
    out("Sending the program to the\nGBA (multiboot)...\n\nSwitch the GBA on now.\n\nSELECT: cancel\n");
    if (!sendPayload()) {
      out("\n\nMultiboot FAILED.\nQuit the core and try again.");
      while (true)
        VBlankIntrWait();
    }
    irq_add(II_VBLANK, NULL);   // the library is done
    waitCycles(US(300000));     // let the payload start
    responderOnly = runController(1) == 1;
    if (responderOnly) {
      cls();
      out("Part 2: turn the cable\naround (see the GBA screen),\nthen press A on the GBA.\n");
      waitCycles(US(500000));
    }
  }
  if (responderOnly) {
    logRaw("== part 2: Pocket answers ==\n");
    runResponder();
  }
  logRaw("== end ==\n");
  cls();
  out("Link meter: finished.\n\nPhotograph the GBA screen\n(A shows the next page).\n\n");
  out("Then quit the core here\n(Analogue button -> Quit),\nso the log is saved.");
  while (true)
    VBlankIntrWait();
}
