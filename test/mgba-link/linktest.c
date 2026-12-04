// mGBA link test: two linked GBAs, headless, using mGBA's lockstep link cable.
//
//   Player 1 (master): the host ROM with the Cult-of-GBA BIOS, like on the
//                      Pocket. Button A is pressed (normal mode, real multiboot).
//   Player 2 (slave):  receiver.gba, a stand-in for the multiboot code of a
//                      real GBA BIOS (see receiver/source/main.c). It jumps into
//                      the received payload, which then reads the BIOS of the
//                      emulated GBA (mGBA's built-in HLE BIOS) and serves it.
//
// Usage:
//   linktest <host.gba> <cult_bios.bin> <receiver.gba> <outdir>
// Environment (all optional):
//   PAYLOAD=<payload_mb.gba>  compare the image the receiver got with this file
//   RCV_ST=<hex>              address of the receiver's `st` (arm-none-eabi-nm)
//   RCV_BOOTDELAY=<hex> BOOT_DELAY=<frames>  "switch the GBA on later"
//   PRESS_A=<frame>           frame at which A is pressed (default 90)
//   MAX_SECONDS=<n>           give up after n emulated seconds (default 180)
//   SAVE_MODE=1               the host is the SAVE dumper (pocket-gba-save-dumper)
//   SLAVE_SAVE_TYPE=<n> SLAVE_SAVE=<file>  save memory of the emulated
//                             cartridge (mGBA type: 1 SRAM, 2 FLASH512,
//                             3 FLASH1M, 4 EEPROM 8K, 5 EEPROM512) and its content
//   EXPECT_STATUS=<n>         save mode: status the host must report (default 1)
//   WRITE_MODE=1              save mode, write a save TO the cartridge:
//     HOST_SAV=<file>         128 KiB: the host's .sav before the run (the save to write)
//     HOST_UI=<hex>           address of the host's `uiStage` (arm-none-eabi-nm)
//     CONFIRM=A|B             on the confirmation screen: SELECT+A (write) or B
//     EXPECT_CART=<file>      the cartridge save after the run must be this
//     EXPECT_HOST=<file>      the host's .sav must start with this (the backup)
//     EXPECT_WS=<hex>         write state in the meta block (F1 = OK), if any
//     EXPECT_UI=<n>           final screen: 2 = write result, 3 = stopped (default 2)
//   FAST=1                    save mode: use the fast mode (v0.6.0). Needs HOST_UI and
//                             SLAVE_SKIP=<hex> (address of the payload's
//                             fastSkipPlugCheck: mGBA cannot turn the cable around).
//                             Without FAST=1 the host's fast screen is left with B
//                             (normal way), if HOST_UI is given.
//   METER_MODE=1              the host is the link meter (link-meter/host): A at
//                             PRESS_A, then START/A now and then on both sides
//                             (result pages, "turn the cable around"); ends when
//                             the host log says "== end ==" or "== part 2" (mGBA
//                             cannot turn the cable around: player 1 always stays
//                             the parent). PASS = that point was reached.
// Exit code: 0 = CRC OK and payload image identical, 1 = failed, 2 = usage.
// In SAVE_MODE: 0 = the host's .sav holds exactly SLAVE_SAVE.
//
// Build: see build-harness.sh. Links against libmgba (MPL-2.0).

#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/lockstep.h>
#include <mgba/core/thread.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/sio/lockstep.h>
#include <mgba-util/image/png-io.h>
#include <mgba-util/vfs.h>
#include <png.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define W 240
#define H 160

struct Player {
	struct mCore* core;
	struct mCoreThread thread;
	struct GBASIOLockstepDriver driver;
	struct mLockstepThreadUser user;
	int id;
	mColor* video;
	volatile int frame;
	volatile int done;
};

static struct Player players[2];
static struct GBASIOLockstepCoordinator coord;
static const char* outdir;
static int pressA = 90;
static int maxFrames = 60 * 180;
static uint32_t bootDelayAddr = 0, bootDelay = 0;
static volatile int hostStatus = 0;   // SRAM 0x4008: 1 = CRC OK, 2 = mismatch
static volatile int hostFrameAtStatus = 0;
static int saveMode = 0;
static uint8_t* expectedSave = NULL;
static long expectedSize = 0;
static int writeMode = 0;
static uint32_t hostUiAddr = 0;
static int confirmB = 0;
static volatile int uiFinal = 0;
static int confirmFrame = 0;
static int meterMode = 0;
static int fastMode = 0;
static uint32_t slaveSkipAddr = 0;
static volatile int hostUi = 0;

static uint8_t* hostFlash(void) {
	struct GBA* gba = players[0].core->board;
	return gba->memory.savedata.data;
}

// Save mode: 1 = OK, 2.. = failure status written by the host, 0 = not yet
static int saveModeStatus(void) {
	uint8_t* d = hostFlash();
	if (!d) {
		return 0;
	}
	if (memcmp(&d[0x10000], "PGSD", 4) == 0 && d[0x10004]) {
		return d[0x10004];
	}
	if (expectedSize == 0x20000 && memcmp(d, expectedSave, expectedSize) == 0) {
		return 1;   // a 128 KiB save fills the whole file, no meta block
	}
	return 0;
}

static uint32_t envHex(const char* name) {
	const char* v = getenv(name);
	return v ? strtoul(v, NULL, 16) : 0;
}

static int requestedId(struct mLockstepUser* u) {
	for (int i = 0; i < 2; i++) {
		if (&players[i].user.d == u) {
			return players[i].id;
		}
	}
	return -1;
}

static void savePng(struct Player* p, const char* name) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", outdir, name);
	struct VFile* vf = VFileOpen(path, O_CREAT | O_TRUNC | O_WRONLY);
	if (!vf) {
		return;
	}
	png_structp png = PNGWriteOpen(vf);
	png_infop info = PNGWriteHeader(png, W, H, mCOLOR_XBGR8);
	PNGWritePixels(png, W, H, W, p->video, mCOLOR_XBGR8);
	PNGWriteClose(png, info);
	vf->close(vf);
}

static void hostFrame(struct mCoreThread* t) {
	struct Player* p = t->userData;
	int f = ++p->frame;
	if (f == pressA - 10) {
		savePng(p, "host_start.png");
	}
	if (writeMode) {
		// R in the menu, A on the "save to write" screen, then on the
		// confirmation screen SELECT + A (or B).
		uint32_t keys = 0;
		int ui = p->core->rawRead8(p->core, hostUiAddr, -1);
		if (f >= pressA && f < pressA + 4) {
			keys = 1 << 8;   // R
		} else if (ui == 4 && f % 20 < 4) {
			keys = 1;        // A on the "save to write" screen
		}
		if (ui == 1 && !confirmFrame) {
			confirmFrame = f;
			savePng(p, "host_confirm.png");
		}
		if (confirmFrame && f >= confirmFrame + 10 && f < confirmFrame + 40) {
			if (confirmB) {
				keys = (f >= confirmFrame + 20 && f < confirmFrame + 24) ? 2 : 0;   // B
			} else {
				keys = 4 | ((f >= confirmFrame + 20 && f < confirmFrame + 24) ? 1 : 0);   // SELECT (+A)
			}
		}
		p->core->setKeys(p->core, keys);
		if ((ui == 2 || ui == 3) && !uiFinal) {
			uiFinal = ui;
			hostStatus = 1;
			hostFrameAtStatus = f;
		}
	} else if (saveMode && hostUiAddr) {
		// Read mode: A in the menu. On the fast screen (uiStage 5) either
		// wait for the GBA (FAST=1) or choose the normal way with B.
		uint32_t keys = (f >= pressA && f < pressA + 4) ? 1 : 0;
		hostUi = p->core->rawRead8(p->core, hostUiAddr, -1);
		if (hostUi == 5 && !fastMode && f % 20 < 4) {
			keys = 2;   // B
		}
		p->core->setKeys(p->core, keys);
	} else if (meterMode) {
		uint32_t keys = (f >= pressA && f < pressA + 4) ? 1 : 0;   // A
		if (f > pressA + 600 && f % 180 < 4) {
			keys = 8;   // START (leave the result pages)
		} else if (f > pressA + 600 && f % 180 >= 90 && f % 180 < 94) {
			keys = 1;   // A (next page / "yes, turn the cable around")
		}
		p->core->setKeys(p->core, keys);
		if (f % 60 == 0 && !hostStatus) {
			char buf[0x3F00];
			int n = 0;
			for (uint32_t a = 0x4100; a < 0x7FF0 && n < (int) sizeof(buf) - 1; a++, n++) {
				buf[n] = p->core->rawRead8(p->core, 0x0E000000 + a, -1);
				if (!buf[n]) {
					break;
				}
			}
			buf[n] = 0;
			if (strstr(buf, "== end ==") || strstr(buf, "== part 2")) {
				hostStatus = 1;
				hostFrameAtStatus = f;
			}
		}
	} else {
		p->core->setKeys(p->core, (f >= pressA && f < pressA + 4) ? 1 : 0);   // A
	}
	if (f % (meterMode ? 60 : 600) == 0) {
		char name[64];
		snprintf(name, sizeof(name), "host_%03ds.png", f / 60);
		savePng(p, name);
	}
	char magic[4];
	int status = 0;
	if (saveMode && !writeMode) {
		if (f % 30 == 0) {
			status = saveModeStatus();
		}
		memcpy(magic, "PGBD", 4);
	} else {
		for (int i = 0; i < 4; i++) {
			magic[i] = p->core->rawRead8(p->core, 0x0E004000 + i, -1);
		}
		status = p->core->rawRead8(p->core, 0x0E004008, -1);
	}
	if (!meterMode && !hostStatus && memcmp(magic, "PGBD", 4) == 0 && status >= 1) {
		hostStatus = status;
		hostFrameAtStatus = f;
	}
	if (!p->done && ((hostStatus && f > hostFrameAtStatus + 30) || f > maxFrames)) {
		savePng(p, "host_end.png");
		p->done = 1;
	}
}

static void slaveFrame(struct mCoreThread* t) {
	struct Player* p = t->userData;
	int f = ++p->frame;
	if (f == 10 && bootDelayAddr) {
		p->core->rawWrite32(p->core, bootDelayAddr, -1, bootDelay);
	}
	if (fastMode && hostUi == 5) {
		// "Cable turned around": skip the plug check, press A
		if (slaveSkipAddr) {
			p->core->rawWrite8(p->core, slaveSkipAddr, -1, 1);
		}
		p->core->setKeys(p->core, f % 30 < 4 ? 1 : 0);
	} else if (saveMode) {
		p->core->setKeys(p->core, 0);
	}
	if (meterMode) {
		// A now and then: "cable turned around" and the result pages
		p->core->setKeys(p->core, (f > 600 && f % 240 >= 120 && f % 240 < 124) ? 1 : 0);
	}
	if (f % 600 == 0) {
		char name[64];
		snprintf(name, sizeof(name), "gba_%03ds.png", f / 60);
		savePng(p, name);
	}
	if (players[0].done && !p->done) {
		savePng(p, "gba_end.png");
		p->done = 1;
	}
}

static bool setup(struct Player* p, const char* rom, const char* bios, int id) {
	p->core = mCoreFind(rom);
	if (!p->core) {
		return false;
	}
	p->core->init(p->core);
	mCoreInitConfig(p->core, NULL);
	struct mCoreOptions opts = { .useBios = bios != NULL, .skipBios = true, .volume = 0x100 };
	mCoreConfigLoadDefaults(&p->core->config, &opts);
	mCoreLoadConfig(p->core);
	p->video = calloc(W * H, sizeof(mColor));
	p->core->setVideoBuffer(p->core, p->video, W);
	if (!mCoreLoadFile(p->core, rom)) {
		return false;
	}
	if (bios) {
		struct VFile* vf = VFileOpen(bios, O_RDONLY);
		if (!vf || !p->core->loadBIOS(p->core, vf, 0)) {
			return false;
		}
	}
	p->core->savedataRestore(p->core, NULL, 0, false);   // save stays in memory
	p->id = id;
	memset(&p->thread, 0, sizeof(p->thread));
	mLockstepThreadUserInit(&p->user, &p->thread);
	p->user.d.requestedId = requestedId;
	GBASIOLockstepDriverCreate(&p->driver, &p->user.d);
	p->thread.core = p->core;
	p->thread.userData = p;
	return true;
}

int main(int argc, char** argv) {
	if (argc < 5) {
		fprintf(stderr, "usage: linktest host.gba cult_bios.bin receiver.gba outdir\n");
		return 2;
	}
	outdir = argv[4];
	if (getenv("PRESS_A")) {
		pressA = atoi(getenv("PRESS_A"));
	}
	if (getenv("MAX_SECONDS")) {
		maxFrames = 60 * atoi(getenv("MAX_SECONDS"));
	}
	bootDelayAddr = envHex("RCV_BOOTDELAY");
	if (getenv("BOOT_DELAY")) {
		bootDelay = strtoul(getenv("BOOT_DELAY"), NULL, 0);
	}

	if (!setup(&players[0], argv[1], argv[2][0] ? argv[2] : NULL, 0) || !setup(&players[1], argv[3], NULL, 1)) {
		fprintf(stderr, "could not load the ROMs or the BIOS\n");
		return 2;
	}
	saveMode = getenv("SAVE_MODE") && atoi(getenv("SAVE_MODE"));
	meterMode = getenv("METER_MODE") && atoi(getenv("METER_MODE"));
	fastMode = getenv("FAST") && atoi(getenv("FAST"));
	slaveSkipAddr = envHex("SLAVE_SKIP");
	hostUiAddr = envHex("HOST_UI");
	writeMode = getenv("WRITE_MODE") && atoi(getenv("WRITE_MODE"));
	if (writeMode) {
		saveMode = 1;
		hostUiAddr = envHex("HOST_UI");
		confirmB = getenv("CONFIRM") && getenv("CONFIRM")[0] == 'B';
	}
	if (saveMode) {
		// The Pocket core gives the save dumper 128 KiB Flash (FLASH1M_V103 tag)
		GBASavedataForceType(&((struct GBA*) players[0].core->board)->memory.savedata, GBA_SAVEDATA_FLASH1M);
		const char* type = getenv("SLAVE_SAVE_TYPE");
		const char* file = getenv("SLAVE_SAVE");
		if (!type || !file) {
			fprintf(stderr, "SAVE_MODE needs SLAVE_SAVE_TYPE and SLAVE_SAVE\n");
			return 2;
		}
		struct GBASavedata* sd = &((struct GBA*) players[1].core->board)->memory.savedata;
		GBASavedataForceType(sd, atoi(type));
		FILE* ef = fopen(file, "rb");
		if (!ef) {
			return 2;
		}
		expectedSave = malloc(0x20000);
		expectedSize = fread(expectedSave, 1, 0x20000, ef);
		fclose(ef);
		struct VFile* vf = VFileOpen(file, O_RDONLY);
		if (!vf || !GBASavedataLoad(sd, vf)) {
			fprintf(stderr, "could not load %s into the cartridge save\n", file);
			return 2;
		}
		vf->close(vf);
		if (writeMode) {
			struct VFile* hv = VFileOpen(getenv("HOST_SAV"), O_RDONLY);
			if (!hv || !GBASavedataLoad(&((struct GBA*) players[0].core->board)->memory.savedata, hv)) {
				fprintf(stderr, "could not load HOST_SAV\n");
				return 2;
			}
			hv->close(hv);
		}
	}
	players[0].thread.frameCallback = hostFrame;
	players[1].thread.frameCallback = slaveFrame;

	GBASIOLockstepCoordinatorInit(&coord);
	for (int i = 0; i < 2; i++) {
		GBASIOLockstepCoordinatorAttach(&coord, &players[i].driver);
		players[i].core->setPeripheral(players[i].core, mPERIPH_GBA_LINK_PORT, &players[i].driver.d);
	}
	mCoreThreadStart(&players[0].thread);
	mCoreThreadStart(&players[1].thread);

	int waits = 0;
	int swapped = 0;
	while (!(players[0].done && players[1].done)) {
		usleep(20000);
		if (fastMode && !swapped && hostUi == 5) {
			// The user turns the cable around: the GBA becomes player 0
			swapped = 1;
			mCoreThreadInterrupt(&players[0].thread);
			mCoreThreadInterrupt(&players[1].thread);
			// In mGBA's Normal mode only player 0 can send. Unplug the host
			// and plug it in again as player 1 (like turning the cable).
			players[0].id = 1;
			players[1].id = 0;
			GBASIOLockstepCoordinatorDetach(&coord, &players[0].driver);
			GBASIOLockstepCoordinatorAttach(&coord, &players[0].driver);
			players[0].driver.lockstepId = 0;   // register again as a new player
			players[0].driver.d.reset(&players[0].driver.d);
			mCoreThreadContinue(&players[1].thread);
			mCoreThreadContinue(&players[0].thread);
			printf("(cable turned around: the GBA is player 0 now)\n");
		}
		if (players[0].done && ++waits > 100) {
			break;   // the slave may sleep in lockstep once the master is done
		}
	}

	// --- results from the host (Pocket side) ---
	mCoreThreadInterrupt(&players[0].thread);
	struct mCore* h = players[0].core;
	char path[512];
	if (saveMode) {
		uint8_t* d = hostFlash();
		snprintf(path, sizeof(path), "%s/host.sav", outdir);
		FILE* sf = fopen(path, "wb");
		fwrite(d, 1, 0x20000, sf);
		fclose(sf);
		if (memcmp(&d[0x10000], "PGSD", 4) == 0) {
			printf("--- host log (Flash 0x10100) ---\n%.*s--- end of host log ---\n", 0xFF00, (const char*) &d[0x10100]);
			printf("meta: status %d, type %d, size %u\n", d[0x10004], d[0x10005],
			       d[0x10008] | d[0x10009] << 8 | d[0x1000A] << 16);
		} else {
			printf("(128 KiB save: no meta block / log in the host's .sav)\n");
		}
		if (writeMode) {
			mCoreThreadInterrupt(&players[1].thread);
			struct GBASavedata* sd = &((struct GBA*) players[1].core->board)->memory.savedata;
			snprintf(path, sizeof(path), "%s/cart.sav", outdir);
			FILE* cf = fopen(path, "wb");
			fwrite(sd->data, 1, GBASavedataSize(sd), cf);
			fclose(cf);
			bool pass = true;
			const char* names[2] = { "EXPECT_CART", "EXPECT_HOST" };
			for (int k = 0; k < 2; k++) {
				const char* file = getenv(names[k]);
				if (!file) {
					continue;
				}
				FILE* xf = fopen(file, "rb");
				static uint8_t want[0x20000];
				long n = xf ? (long) fread(want, 1, sizeof(want), xf) : 0;
				if (xf) {
					fclose(xf);
				}
				const uint8_t* have = k == 0 ? sd->data : d;
				bool same = n > 0 && (k == 1 || (long) GBASavedataSize(sd) >= n) && memcmp(have, want, n) == 0;
				printf("%s (%ld bytes): %s\n", names[k], n, same ? "MATCH" : "DIFFERENT");
				pass = pass && same;
			}
			int expectUi = getenv("EXPECT_UI") ? atoi(getenv("EXPECT_UI")) : 2;
			printf("final screen: %d (2 = write result, 3 = stopped), expected %d\n", uiFinal, expectUi);
			pass = pass && uiFinal == expectUi;
			if (getenv("EXPECT_WS")) {
				int ws = memcmp(&d[0x10000], "PGSD", 4) == 0 ? d[0x10006] : -1;
				int want = (int) envHex("EXPECT_WS");
				printf("meta write state: 0x%02X, expected 0x%02X\n", ws & 0xFF, want);
				pass = pass && ws == want;
			}
			printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
			fflush(stdout);
			_exit(pass ? 0 : 1);
		}
		bool same = memcmp(d, expectedSave, expectedSize) == 0;
		printf("host .sav first %ld bytes %s the cartridge save\n", expectedSize, same ? "MATCH" : "DO NOT MATCH");
		int expect = getenv("EXPECT_STATUS") ? atoi(getenv("EXPECT_STATUS")) : 1;
		bool pass = hostStatus == expect && (expect != 1 || same);
		printf("host status: %d (1 = OK, 4 = no save found, 5 = failed), expected %d\nRESULT: %s\n", hostStatus, expect, pass ? "PASS" : "FAIL");
		fflush(stdout);
		_exit(pass ? 0 : 1);
	}
	snprintf(path, sizeof(path), "%s/host.sav", outdir);
	FILE* f = fopen(path, "wb");
	for (uint32_t a = 0; a < 0x8000; a++) {
		fputc(h->rawRead8(h, 0x0E000000 + a, -1), f);
	}
	fclose(f);
	printf("--- host log (SRAM 0x4100) ---\n");
	for (uint32_t a = 0x4100; a < 0x7FF0; a++) {
		int ch = h->rawRead8(h, 0x0E000000 + a, -1);
		if (!ch) {
			break;
		}
		putchar(ch);
	}
	printf("--- end of host log ---\n");

	// --- results from the emulated GBA ---
	mCoreThreadInterrupt(&players[1].thread);
	struct mCore* s = players[1].core;
	uint32_t stAddr = envHex("RCV_ST");
	if (stAddr && s->rawRead32(s, stAddr, -1) == 0x31564352) {
		// Only readable if the payload did not start (it overwrites IWRAM).
		static const char* names[] = { "magic", "phase", "transfers", "headerLeft", "pp", "cc", "hh", "rr",
			                           "hhExpected", "lengthWord", "size", "ptr", "crcSlave", "crcMaster",
			                           "errors", "lastValue", "unexpected", "headerChecksumOk", "bootMode" };
		printf("--- receiver status (payload did not start) ---\n");
		for (int i = 0; i < 19; i++) {
			printf("%-17s 0x%08X\n", names[i], s->rawRead32(s, stAddr + 4 * i, -1));
		}
	}
	bool imageOk = true;
	const char* payloadPath = getenv("PAYLOAD");
	if (payloadPath) {
		FILE* pf = fopen(payloadPath, "rb");
		long diffs = 0, size = 0;
		int ch;
		while (pf && (ch = fgetc(pf)) != EOF) {
			uint8_t got = s->rawRead8(s, 0x02000000 + size, -1);
			// 0xC4 is the boot mode byte, written by the BIOS (3 = Multi-Play)
			if (size != 0xC4 && got != (uint8_t) ch) {
				diffs++;
			}
			size++;
		}
		if (pf) {
			fclose(pf);
		}
		imageOk = pf && diffs == 0;
		printf("payload image in GBA RAM: %ld bytes, %ld differences\n", size, diffs);
	}

	bool pass = hostStatus == 1 && imageOk;
	printf("host SRAM status: %d (1 = CRC OK, 2 = CRC mismatch, 0 = no result)\n", hostStatus);
	printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
	fflush(stdout);
	// Tearing down two lockstepped threads is not needed here.
	_exit(pass ? 0 : 1);
}
