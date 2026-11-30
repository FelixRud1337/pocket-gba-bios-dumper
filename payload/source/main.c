// Payload: runs on a real GBA (sent by multiboot), reads its BIOS and serves it
// to the link master byte by byte. See docs/PROTOCOL.md.
//
// BIOS read method: Dark Fader's "GBA BIOS Dumper", as used in FIX94's
// gba-link-cable-dumper (MIT, https://github.com/FIX94/gba-link-cable-dumper).

#include <tonc.h>

#define BIOS_SIZE   0x4000
#define SERVE_SIZE  (BIOS_SIZE + 4)   // BIOS + CRC32 (little endian)

#define CMD_HELLO   0xC0DE
#define RPL_HELLO   0xB105
#define CMD_DONE    0xD09E
#define RPL_DONE    0xD09E
#define RPL_IDLE    0xB0B0

// Serial registers (raw addresses, independent of library naming)
#define R_SIOMULTI0  (*(vu16*)0x04000120)   // data sent by the master
#define R_SIOCNT     (*(vu16*)0x04000128)
#define R_SIOMLT_SEND (*(vu16*)0x0400012A)
#define R_RCNT       (*(vu16*)0x04000134)

#define SIOCNT_115200   0x0003
#define SIOCNT_MULTI    0x2000
#define SIOCNT_IRQ      0x4000

static u8 buffer[SERVE_SIZE] __attribute__((aligned(4)));
static volatile u32 served = 0;
static volatile u32 lastRequest = 0;
static volatile bool helloSeen = false;
static volatile bool done = false;

// SWI 0x1F MidiKey2Freq(WaveData*, mk, fp). r0-r3 are clobbered by the BIOS.
static inline u32 swiMidiKey2Freq(u32 wa, u32 mk, u32 fp) {
  register u32 r0 asm("r0") = wa;
  register u32 r1 asm("r1") = mk;
  register u32 r2 asm("r2") = fp;
#if defined(__thumb__)
  asm volatile("swi 0x1F" : "+r"(r0), "+r"(r1), "+r"(r2) : : "r3", "memory");
#else
  asm volatile("swi 0x1F0000" : "+r"(r0), "+r"(r1), "+r"(r2) : : "r3", "memory");
#endif
  return r0;
}

static void dumpBios(void) {
  u32 ime = REG_IME;
  REG_IME = 0;
  for (u32 i = 0; i < BIOS_SIZE; i += 4) {
    // The lowest bits are inaccurate, so read every word four times
    // (method from FIX94's gba-link-cable-dumper).
    u32 a = swiMidiKey2Freq(i - 4, 180 - 12, 0) * 2;
    u32 b = swiMidiKey2Freq(i - 3, 180 - 12, 0) * 2;
    u32 c = swiMidiKey2Freq(i - 2, 180 - 12, 0) * 2;
    u32 d = swiMidiKey2Freq(i - 1, 180 - 12, 0) * 2;
    u32 w = (a >> 24 << 24) | (d >> 24 << 16) | (c >> 24 << 8) | (b >> 24);
    buffer[i + 0] = (u8)(w);
    buffer[i + 1] = (u8)(w >> 8);
    buffer[i + 2] = (u8)(w >> 16);
    buffer[i + 3] = (u8)(w >> 24);
  }
  REG_IME = ime;
}

static u32 crc32(const u8* data, u32 len) {
  u32 crc = 0xFFFFFFFF;
  for (u32 i = 0; i < len; i++) {
    crc ^= data[i];
    for (int k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return ~crc;
}

static void hex32(char* out, u32 v) {
  static const char digits[] = "0123456789ABCDEF";
  for (int i = 7; i >= 0; i--) {
    out[i] = digits[v & 0xF];
    v >>= 4;
  }
  out[8] = '\0';
}

static void serialIsr(void) {
  u16 req = R_SIOMULTI0;
  if (req == CMD_HELLO) {
    helloSeen = true;
    R_SIOMLT_SEND = RPL_HELLO;
  } else if (req < SERVE_SIZE) {
    R_SIOMLT_SEND = (u16)(((req & 0x7F) << 8) | buffer[req]);
    lastRequest = req;
    served++;
  } else if (req == CMD_DONE) {
    done = true;
    R_SIOMLT_SEND = RPL_DONE;
  } else {
    R_SIOMLT_SEND = RPL_IDLE;
  }
}

int main(void) {
  // isr_master_nest instead of the default isr_master: isr_master acknowledges
  // all pending interrupts but calls only one handler, so a serial interrupt
  // that arrives together with VBlank would be lost (see host/source/main.cpp).
  irq_init(isr_master_nest);
  irq_add(II_VBLANK, NULL);

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));
  tte_write("Pocket GBA BIOS Dumper\n(payload)\n\nReading BIOS...\n");

  dumpBios();
  u32 crc = crc32(buffer, BIOS_SIZE);
  buffer[BIOS_SIZE + 0] = (u8)(crc);
  buffer[BIOS_SIZE + 1] = (u8)(crc >> 8);
  buffer[BIOS_SIZE + 2] = (u8)(crc >> 16);
  buffer[BIOS_SIZE + 3] = (u8)(crc >> 24);

  char hex[9];
  hex32(hex, crc);
  tte_write("BIOS CRC32: ");
  tte_write(hex);
  tte_write("\n\nWaiting for Pocket...\n");

  // Multi-Play slave, 115200 bps, serial IRQ on every transfer
  R_RCNT = 0;
  R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200;
  R_SIOMLT_SEND = RPL_IDLE;
  irq_set(II_SERIAL, serialIsr, 0);   // slot 0 = highest priority
  R_SIOCNT = SIOCNT_MULTI | SIOCNT_115200 | SIOCNT_IRQ;

  bool helloShown = false;
  u32 lastShown = 0xFFFFFFFF;
  while (true) {
    VBlankIntrWait();
    if (helloSeen && !helloShown) {
      tte_write("Connected. Sending...\n");
      helloShown = true;
    }
    u32 pct = (lastRequest + 1) * 100 / SERVE_SIZE;
    if (helloShown && !done && pct != lastShown) {
      tte_set_pos(0, 8 * 9);
      tte_write("Progress: ");
      char p[4] = {(char)('0' + (pct / 100) % 10), (char)('0' + (pct / 10) % 10),
                   (char)('0' + pct % 10), '\0'};
      tte_write(p);
      tte_write("%");
      lastShown = pct;
    }
    if (done) {
      tte_set_pos(0, 8 * 9);
      tte_write("Progress: 100%");
      tte_set_pos(0, 8 * 11);
      tte_write("Done! Check the Pocket.\nYou can switch off this GBA.");
      while (true)
        VBlankIntrWait();
    }
  }
}
