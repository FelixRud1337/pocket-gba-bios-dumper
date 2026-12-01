// "Fake GBA BIOS" multiboot receiver, for emulator tests only.
//
// A real GBA without a cartridge receives a multiboot program with code inside
// its BIOS. The only free GBA BIOS (Cult-of-GBA) does not contain that code,
// and Nintendo's BIOS may not be downloaded. So this ROM plays the slave side
// of the multiboot protocol exactly as described in GBATEK ("BIOS Multi Boot
// (Single Game Pak)"), written independently of the master library:
//   handshake, header (C0h bytes), palette/client data, handshake data,
//   length, decryption of the main block, CRC, then it jumps to 020000C0h
//   like the BIOS does.
// Run it as player 2 in mGBA, linked to the host ROM.

#include <tonc.h>

// Save dumper tests: the "cartridge" (this ROM) carries the ID string of a
// save library, like a real game, so the save payload detects the save type.
// The test harness gives the emulated cartridge the matching save memory.
#if defined(SAVE_TAG_ID)
#if SAVE_TAG_ID == 1
#define SAVE_TAG "SRAM_V113"
#elif SAVE_TAG_ID == 2
#define SAVE_TAG "FLASH512_V131"
#elif SAVE_TAG_ID == 3
#define SAVE_TAG "FLASH1M_V103"
#else
#define SAVE_TAG "EEPROM_V124"
#endif
__attribute__((used, aligned(4))) const char saveTag[] = SAVE_TAG;
#endif

#define R_SIOMULTI0   (*(vu16*)0x04000120)
#define R_SIOCNT      (*(vu16*)0x04000128)
#define R_SIOMLT_SEND (*(vu16*)0x0400012A)
#define R_RCNT        (*(vu16*)0x04000134)

enum {
  PH_DETECT = 0,
  PH_HEADER,
  PH_PALETTE,
  PH_LENGTH,
  PH_DATA,
  PH_END,
  PH_CRC,
  PH_BOOT,
  PH_FAILED
};

// Status block. The test harness reads it by symbol address.
typedef struct {
  u32 magic;            // "RCV1"
  u32 phase;
  u32 transfers;        // serial IRQs seen
  u32 headerLeft;
  u32 pp, cc, hh, rr;
  u32 hhExpected;
  u32 lengthWord;       // llll
  u32 size;             // total image size incl. header
  u32 ptr;
  u32 crcSlave;
  u32 crcMaster;
  u32 errors;
  u32 lastValue;
  u32 unexpected;       // commands that did not fit the phase
  u32 headerChecksumOk;
  u32 bootMode;
} RecvStatus;

volatile RecvStatus st;

static u16 lowHalf;
static bool haveLow;
static u32 m;   // keymul
static u32 c;   // checksum

#define EWRAM_BASE ((vu8*)0x02000000)

// Test knobs, written by the harness (linktest) at frame 10:
// isrDelay:  busy loop at the start of the serial handler (slow slave).
//            Note: mGBA's link emulation did not react to it, so it can not
//            measure the real timing margin.
// bootDelay: frames to wait before listening on the link port
//            ("GBA switched on later").
volatile u32 isrDelay = 0;
volatile u32 bootDelay = 0;

static IWRAM_CODE __attribute__((target("arm"))) void crcStep(u32 data) {
  c ^= data;
  for (int i = 0; i < 32; i++) {
    u32 carry = c & 1;
    c >>= 1;
    if (carry)
      c ^= 0xA517;
  }
}

static IWRAM_CODE __attribute__((target("arm"), noinline)) void serialIsr(void) {
  for (u32 d = isrDelay; d; d--)
    asm volatile("");
  u16 v = R_SIOMULTI0;
  st.transfers++;
  st.lastValue = v;

  switch (st.phase) {
    case PH_DETECT:
      if (v == 0x6200) {
        R_SIOMLT_SEND = 0x7202;            // "720x", x = bit 1 (slave 1)
      } else if ((v & 0xFFF0) == 0x6100 && (v & 0x2)) {
        st.headerLeft = 0x60;
        R_SIOMLT_SEND = 0x6002;            // "NN0x", NN = 60h
        st.phase = PH_HEADER;
      } else {
        st.unexpected++;
      }
      break;

    case PH_HEADER: {
      u32 idx = 0x60 - st.headerLeft;      // halfword index 0..5Fh
      ((vu16*)EWRAM_BASE)[idx] = v;
      st.headerLeft--;
      R_SIOMLT_SEND = (u16)((st.headerLeft << 8) | 0x02);
      if (st.headerLeft == 0)
        st.phase = PH_PALETTE;
      break;
    }

    case PH_PALETTE:
      if (v == 0x6200) {
        R_SIOMLT_SEND = 0x7202;            // GBATEK: 6200 -> 000x, then 720x
      } else if ((v & 0xFFF0) == 0x6200) {
        R_SIOMLT_SEND = 0x7202;            // 620y -> 720x
      } else if ((v & 0xFF00) == 0x6300) {
        st.pp = v & 0xFF;
        R_SIOMLT_SEND = (u16)(0x7300 | st.cc);   // "73cc"
      } else if ((v & 0xFF00) == 0x6400) {
        st.hh = v & 0xFF;
        st.hhExpected = (0x11 + st.cc + 0xFF + 0xFF) & 0xFF;
        if (st.hh != st.hhExpected)
          st.errors |= 1;
        R_SIOMLT_SEND = (u16)(0x7300 | st.rr);   // "73rr"
        st.phase = PH_LENGTH;
      } else {
        st.unexpected++;
      }
      break;

    case PH_LENGTH:
      if ((v & 0xFF00) == 0x6400) {        // repeated handshake data
        st.unexpected++;
        break;
      }
      st.lengthWord = v;
      st.size = (u32)v * 4 + 0x34 * 4 + 0xC0;   // llll = length/4 - 34h
      st.ptr = 0xC0;
      m = st.pp | (st.cc << 8) | 0xFFFF0000;   // dword(pp,cc,cc,cc), FFh = no slave
      c = 0xFFF8;
      haveLow = false;
      R_SIOMLT_SEND = 0x00C0;              // "nnnn" = low 16 bits of dest address
      st.phase = PH_DATA;
      break;

    case PH_DATA:
      if (!haveLow) {
        lowHalf = v;
        haveLow = true;
        R_SIOMLT_SEND = (u16)(st.ptr + 2);
      } else {
        R_SIOMLT_SEND = (u16)(st.ptr + 4);   // answer first, then decode
        u32 enc = (u32)lowHalf | ((u32)v << 16);
        m = m * 0x6F646573 + 1;
        u32 data = enc ^ (0xFE000000 - st.ptr) ^ m ^ 0x6465646F;
        *(vu32*)(EWRAM_BASE + st.ptr) = data;
        crcStep(data);
        st.ptr += 4;
        haveLow = false;
        if (st.ptr >= st.size)
          st.phase = PH_END;
      }
      break;

    case PH_END:
      if (v == 0x0065) {
        R_SIOMLT_SEND = 0x0075;            // ready for CRC
      } else if (v == 0x0066) {
        u32 f = st.hh | (st.rr << 8) | 0xFFFF0000;   // dword(hh,rr,rr,rr)
        crcStep(f);
        st.crcSlave = c & 0xFFFF;
        R_SIOMLT_SEND = (u16)st.crcSlave;
        st.phase = PH_CRC;
      } else {
        st.unexpected++;
      }
      break;

    case PH_CRC:
      st.crcMaster = v;
      if (v == st.crcSlave) {
        st.phase = PH_BOOT;
      } else {
        st.errors |= 2;
        st.phase = PH_FAILED;
      }
      break;

    default:
      break;
  }
}

static u32 headerChecksum(void) {
  u32 chk = 0;
  for (u32 i = 0xA0; i <= 0xBC; i++)
    chk -= EWRAM_BASE[i];
  return (chk - 0x19) & 0xFF;
}

static void hex(char* out, u32 v, int n) {
  static const char d[] = "0123456789ABCDEF";
  for (int i = n - 1; i >= 0; i--) {
    out[i] = d[v & 0xF];
    v >>= 4;
  }
  out[n] = 0;
}

// Direct IRQ handler (called by the BIOS via 03007FFCh), ARM code in IWRAM,
// like the short handler a real BIOS uses during multiboot.
static IWRAM_CODE __attribute__((target("arm"))) void irqHandler(void) {
  u16 flags = REG_IE & REG_IF;
  if (flags & IRQ_SERIAL)
    serialIsr();
  REG_IF = flags;
  *(vu16*)0x03007FF8 |= flags;   // BIOS flags for VBlankIntrWait
}

int main(void) {
#if defined(SAVE_TAG_ID)
  (void)*(volatile const char*)saveTag;
#endif
  st.magic = 0x31564352;   // "RCV1"
  st.phase = PH_DETECT;
  st.cc = 0x5A;            // the BIOS uses random values here
  st.rr = 0xC3;

  REG_IME = 0;
  *(vu32*)0x03007FFC = (u32)irqHandler;
  REG_IE = IRQ_VBLANK;
  REG_DISPSTAT = DSTAT_VBL_IRQ;
  REG_IME = 1;

  REG_DISPCNT = DCNT_MODE0 | DCNT_BG0;
  tte_init_se_default(0, BG_CBB(0) | BG_SBB(31));
  tte_write("Multiboot receiver (test)\nwaiting for master...\n");

  // Wait for the harness to set the knobs (frame 10), then bootDelay frames.
  // Busy-waiting on VCOUNT, because the harness pokes RAM between frames.
  for (u32 i = 0; i < bootDelay + 30; i++) {
    while (REG_VCOUNT >= 160) {}
    while (REG_VCOUNT < 160) {}
  }
  tte_write("listening now\n");

  R_RCNT = 0;
  R_SIOCNT = 0x2000 | 0x0003;      // Multi-Play, 115200 bps
  R_SIOMLT_SEND = 0x0000;          // "Slave entered correct mode"
  REG_IE |= IRQ_SERIAL;
  R_SIOCNT = 0x2000 | 0x0003 | 0x4000;

  u32 lastPhase = 0xFFFF;
  while (st.phase != PH_BOOT) {
    VBlankIntrWait();
    if (st.phase != lastPhase) {
      char h[9];
      tte_write("phase ");
      hex(h, st.phase, 1);
      tte_write(h);
      tte_write("\n");
      lastPhase = st.phase;
    }
    if (st.phase == PH_FAILED) {
      tte_write("CRC FAILED\n");
      while (1)
        VBlankIntrWait();
    }
  }

  // Like the BIOS: check the received header, mark the boot mode, start it.
  st.headerChecksumOk = headerChecksum() == EWRAM_BASE[0xBD];
  if (!st.headerChecksumOk) {
    st.errors |= 4;
    st.phase = PH_FAILED;
    tte_write("HEADER CHECKSUM WRONG\n");
    while (1)
      VBlankIntrWait();
  }
  REG_IME = 0;
  REG_IE = 0;
  REG_IF = 0xFFFF;
  R_SIOCNT = 0;
  EWRAM_BASE[0xC4] = 3;            // 03h = Multiplay mode
  st.bootMode = 3;
  REG_DISPCNT = 0;
  asm volatile(
      "ldr r0, =0x020000C0\n"
      "bx r0\n" ::: "r0");
  while (1) {
  }
}
