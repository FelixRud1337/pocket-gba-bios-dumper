/* play: run a GBA ROM headless with a save file, press keys from a script,
   write PNG screenshots. Script lines: "<frame> keys <hex>" or "<frame> shot <name>" or "<frame> end". */
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba-util/image/png-io.h>
#include <mgba-util/vfs.h>
#include <png.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define W 240
#define H 160
static mColor video[W * H];
static void shot(const char* name) {
	struct VFile* vf = VFileOpen(name, O_CREAT | O_TRUNC | O_WRONLY);
	png_structp png = PNGWriteOpen(vf);
	png_infop info = PNGWriteHeader(png, W, H, mCOLOR_XBGR8);
	PNGWritePixels(png, W, H, W, video, mCOLOR_XBGR8);
	PNGWriteClose(png, info);
	vf->close(vf);
}
int main(int argc, char** argv) {
	if (argc < 4) { fprintf(stderr, "usage: play rom sav script\n"); return 2; }
	struct mCore* core = mCoreFind(argv[1]);
	core->init(core);
	mCoreInitConfig(core, NULL);
	struct mCoreOptions opts = { .useBios = false, .skipBios = true, .volume = 0 };
	mCoreConfigLoadDefaults(&core->config, &opts);
	mCoreLoadConfig(core);
	core->setVideoBuffer(core, video, W);
	if (!mCoreLoadFile(core, argv[1])) return 3;
	struct VFile* sv = VFileOpen(argv[2], O_RDWR);
	if (!sv || !core->loadSave(core, sv)) return 4;
	core->reset(core);
	FILE* s = fopen(argv[3], "r");
	char line[256];
	long next = -1; char cmd[32], arg[128];
	unsigned frame = 0;
	while (fgets(line, sizeof(line), s)) {
		arg[0] = 0;
		if (sscanf(line, "%ld %31s %127s", &next, cmd, arg) < 2) continue;
		while (frame < (unsigned) next) { core->runFrame(core); frame++; }
		if (!strcmp(cmd, "keys")) core->setKeys(core, strtoul(arg, NULL, 16));
		else if (!strcmp(cmd, "shot")) shot(arg);
		else if (!strcmp(cmd, "end")) break;
	}
	core->unloadROM(core);
	core->deinit(core);
	return 0;
}
