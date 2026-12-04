// Link meter: measures what the link port can do between two GBA-compatible
// devices (Analogue Pocket GBA core <-> real GBA / GBA SP).
// Shared by the Pocket ROM (host/) and the multiboot payload (payload/).
// See link-meter/README.md.
#ifndef LINK_METER_H
#define LINK_METER_H

#include <tonc.h>

#ifdef __cplusplus
extern "C" {
#endif

#define METER_VERSION "0.1.0"

// --- Registers --------------------------------------------------------------
#define R_SIODATA32   (*(vu32*)0x04000120)
#define R_SIOMULTI0   (*(vu16*)0x04000120)
#define R_SIOMULTI1   (*(vu16*)0x04000122)
#define R_SIOCNT      (*(vu16*)0x04000128)
#define R_SIOMLT_SEND (*(vu16*)0x0400012A)
#define R_RCNT        (*(vu16*)0x04000134)
#define R_TM2D        (*(vu16*)0x04000108)
#define R_TM2C        (*(vu16*)0x0400010A)
#define R_TM3D        (*(vu16*)0x0400010C)
#define R_TM3C        (*(vu16*)0x0400010E)

// SIOCNT bits
#define SIO_START     0x0080
#define SIO_IRQ       0x4000
#define SIO_MULTI     0x2000   // Multi-Play mode
#define SIO_LEN32     0x1000   // Normal mode, 32-bit (bit 13 = 0)
#define SIO_INTCLK    0x0001   // Normal mode: we make the clock (master)
#define SIO_2MHZ      0x0002   // Normal mode: 2 MHz instead of 256 kHz
#define SIO_SI        0x0004   // read: SI pin (Multi-Play: 0 = we are the parent)
#define SIO_SD        0x0008   // Multi-Play read: 1 = all devices ready
#define SIO_IDLE_SO   0x0008   // Normal mode write: SO level while idle
#define SIO_ERROR     0x0040   // Multi-Play read: error

#define CYCLES_PER_SEC 16777216u
#define US(n) ((u32)(n) * 16777u / 1000u)   // microseconds -> CPU cycles

// --- Protocol (Multi-Play, 16-bit). The child answers in its serial IRQ;
// the answer travels with the NEXT transfer. --------------------------------
#define CMD_HELLO   0xC0DE
#define RPL_HELLO   0x4C4D
#define CMD_NOP     0x8000
#define RPL_IDLE    0xF1D1
#define CMD_BAUD    0x8100   // | baud (0..3); answer: same value
#define CMD_NORMAL  0x8200   // | cfg; answer: same value; NOP then starts it
#define CMD_STAT    0x8300   // | index; answer: STAT_REPLY(index, value)
#define CMD_SWAP    0x8400   // roles change (cable is turned around)
#define CMD_DONE    0x8500
#define STAT_REPLY(i, v) ((u16)(0xA000 | ((i) << 11) | ((v) > 2047 ? 2047 : (v))))
// Any value below 0x8000 is test data; the answer is value ^ ECHO_XOR.
#define ECHO_XOR    0x2AAA

// cfg of CMD_NORMAL: bit 4 = 2 MHz, bits 0-3 = index of the gap
#define CFG_FAST    0x10

// Normal mode test words: index in the high half, check value in the low half
#define END_WORD    0xE11DE11Du
static inline u32 testWord(u32 k) {
  return (k << 16) | (((k * 0x9E37u) ^ 0x5AC3u) & 0xFFFFu);
}

// Statistics the receiving side keeps for one Normal-mode run
enum { ST_RX = 0, ST_OK, ST_BAD, ST_MISS, ST_FLAGS, ST_COUNT };
#define FL_END      1   // the END word arrived
#define FL_NOSTART  2   // not a single word arrived
#define FL_TIMEOUT  4   // words stopped without END

// Master-side result of one Normal-mode run
typedef struct {
  u32 cycles;        // time for all words (incl. gaps)
  u32 hung;          // transfers that never finished
  u32 siHigh;        // SI was high before a start ("slave busy" seen)
  u32 backZero, backOnes, backMatch, backOther;   // what came back on SI
} NormalResult;

// Master-side result of one Multi-Play run
typedef struct {
  u32 cycles;
  u32 ok, stale, none, other, errFlag, hung;
} MultiResult;

// --- Time (timers 2 + 3, CPU cycles, wraps after 256 s) --------------------
void timeStart(void);
IWRAM_CODE u32 now(void);
IWRAM_CODE void waitCycles(u32 c);

// --- Time-critical parts (link.iwram.c, ARM code in IWRAM) -----------------
IWRAM_CODE void normalMaster(u32 fast, u32 gap, u32 n, NormalResult* r);
IWRAM_CODE void normalSlave(u32 n, u16* stats);
IWRAM_CODE void multiMaster(u32 gap, u32 n, MultiResult* r);
IWRAM_CODE void responderIsr(void);
extern volatile u16 rsPending, rsAction, rsBaud;
extern volatile u32 rsLastIrq, rsIrqCount;
extern u16 rsStats[ST_COUNT];

// --- Test sequence (meter.c) ------------------------------------------------
// Controller = the device holding the small (purple) plug: it runs all tests.
// Returns 0 when done, 1 when the user chose the cable swap test.
int runController(int allowSwap);
// Responder = the other device: answers. Returns when the controller sends
// CMD_SWAP (1) or CMD_DONE (0).
int runResponder(void);

// Text output; each side implements these (screen, log)
void out(const char* s);
void outNum(u32 v);
void cls(void);
void waitKey(u16 key);
// Called for every finished result line (the Pocket also writes it to its log)
void note(const char* line);
extern const char* deviceName;   // "Pocket" / "GBA"

// Small helpers
char* fmtNum(char* out, u32 v);
char* fmtRate(char* out, u32 bytes, u32 cycles);   // "123.4"

#ifdef __cplusplus
}
#endif
#endif
