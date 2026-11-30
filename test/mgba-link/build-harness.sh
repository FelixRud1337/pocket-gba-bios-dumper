#!/bin/sh
# Builds libmgba (pinned commit) and the linktest program into ./work/.
# Linux. Needs: git, cmake, gcc, and the dev packages of libpng, zlib,
# liblzma and freetype (Ubuntu: libpng-dev zlib1g-dev liblzma-dev libfreetype-dev).
set -e
cd "$(dirname "$0")"
MGBA_REPO=https://github.com/mgba-emu/mgba
MGBA_COMMIT=134f58970928c8459f628e931f8ce00e70c4912f   # master, 2026-11-30

mkdir -p work
if [ ! -d work/mgba ]; then
  git clone --filter=blob:none "$MGBA_REPO" work/mgba
fi
git -C work/mgba checkout -q "$MGBA_COMMIT"

cmake -S work/mgba -B work/mgba/build -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_STATIC=ON -DBUILD_SHARED=OFF -DBUILD_QT=OFF -DBUILD_SDL=OFF \
  -DBUILD_GL=OFF -DBUILD_GLES2=OFF -DBUILD_GLES3=OFF -DUSE_EPOXY=OFF \
  -DUSE_FFMPEG=OFF -DUSE_LUA=OFF -DUSE_ELF=OFF -DUSE_SQLITE3=OFF \
  -DUSE_DISCORD_RPC=OFF -DUSE_EDITLINE=OFF -DUSE_LIBZIP=OFF -DUSE_MINIZIP=OFF \
  -DUSE_DEBUGGERS=OFF > work/cmake.log
make -C work/mgba/build -j"$(nproc)" mgba > work/make.log

# Compile with exactly the defines libmgba was built with (struct layouts!)
DEFS=$(sed -n 's/^C_DEFINES = //p' work/mgba/build/CMakeFiles/mgba.dir/flags.make)
# shellcheck disable=SC2086
gcc -O1 -flto -std=gnu11 $DEFS -o work/linktest linktest.c \
  -Iwork/mgba/include -Iwork/mgba/build/include -Iwork/mgba/src \
  work/mgba/build/libmgba.a -lpng -lz -llzma -lfreetype -lpthread -lm
echo "Built: test/mgba-link/work/linktest"
