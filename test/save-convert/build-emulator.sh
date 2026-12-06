#!/bin/sh
# Builds a patched libmgba ("REPRO64K" mode: a 64 KiB save chip that ignores
# the Flash bank switch, like many reproduction cartridges) and the small
# "play" program, which runs a ROM headless, presses keys from a script and
# writes PNG screenshots.
#
# Needs: git, cmake, gcc and the dev packages of libpng, zlib, liblzma and
# freetype. Your own ROM dump and save are given on the command line; no game
# files are part of this repository.
#
#   test/save-convert/build-emulator.sh
#   REPRO64K=1 test/save-convert/work/play game.gba converted-64k.sav keys.txt
#
# keys.txt lines: "<frame> keys <hex>", "<frame> shot <file.png>", "<frame> end"
# (A=1 B=2 SELECT=4 START=8 RIGHT=10 LEFT=20 UP=40 DOWN=80 R=100 L=200).
set -e
cd "$(dirname "$0")"
MGBA_REPO=https://github.com/mgba-emu/mgba
MGBA_COMMIT=134f58970928c8459f628e931f8ce00e70c4912f   # same as test/mgba-link
mkdir -p work
if [ ! -d work/mgba ]; then
  git clone --filter=blob:none "$MGBA_REPO" work/mgba
fi
git -C work/mgba checkout -q "$MGBA_COMMIT"
git -C work/mgba apply --check "$(pwd)/mgba-repro64k.patch" 2>/dev/null &&
  git -C work/mgba apply "$(pwd)/mgba-repro64k.patch"
cmake -S work/mgba -B work/mgba/build -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_STATIC=ON -DBUILD_SHARED=OFF -DBUILD_QT=OFF -DBUILD_SDL=OFF \
  -DBUILD_GL=OFF -DBUILD_GLES2=OFF -DBUILD_GLES3=OFF -DUSE_EPOXY=OFF \
  -DUSE_FFMPEG=OFF -DUSE_LUA=OFF -DUSE_ELF=OFF -DUSE_SQLITE3=OFF \
  -DUSE_DISCORD_RPC=OFF -DUSE_EDITLINE=OFF -DUSE_LIBZIP=OFF -DUSE_MINIZIP=OFF \
  -DUSE_DEBUGGERS=OFF > work/cmake.log
make -C work/mgba/build -j"$(nproc)" mgba > work/make.log
DEFS=$(sed -n 's/^C_DEFINES = //p' work/mgba/build/CMakeFiles/mgba.dir/flags.make)
# shellcheck disable=SC2086
gcc -O1 -std=gnu11 $DEFS -o work/play play.c \
  -Iwork/mgba/include -Iwork/mgba/build/include -Iwork/mgba/src \
  work/mgba/build/libmgba.a -lpng -lz -llzma -lfreetype -lpthread -lm
echo "Built: test/save-convert/work/play"
