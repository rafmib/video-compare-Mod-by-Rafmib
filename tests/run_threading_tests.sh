#!/bin/sh
# FormatConverter threading tests. Run from the repo root in Git Bash:
#   export PATH="$PWD/build-deps/w64devkit/bin:$PATH"; make -k -j8; sh tests/run_threading_tests.sh
#   sh tests/run_threading_tests.sh bench [-n frames] [threads...]    ms per 4K frame, 1 converter and 2 concurrent ones (default threads: 1 2 4 8 16)
# check: byte-for-byte comparison of the threaded converter (2, 3, 7 and 16 threads) against the single-threaded one (threads = 1: the original
# sws_getContext / sws_scale path with an inline quantiser) over 8-bit direct, > 8-bit via RGB48 + dither / rounding, tone modes (PQ / HLG, Mobius /
# BT.2390, RGB24 and 10-bit display mode), both swscale flag sets, odd sizes, scaling and a mid-stream flag change.
set -e
FFD=${FFD:-ffmpeg-$(awk -F' := ' '$1 == "GYAN_FFMPEG_VERSION" { print $2 }' windows_deps.mk | tr -d ' ')-full_build-shared}
[ -d "$FFD" ] || FFD=$(ls -d ffmpeg-*-full_build-shared | tail -1)
# FFmpeg tree: the pinned version of windows_deps.mk, else the newest local tree (override: FFD=ffmpeg-...-full_build-shared)
SDL=SDL2-devel-2.32.10-mingw/SDL2-2.32.10/x86_64-w64-mingw32
TTF=SDL2_ttf-devel-2.24.0-mingw/SDL2_ttf-2.24.0/x86_64-w64-mingw32
D=tests/rgb_data
mkdir -p $D

case "$(uname -s)" in MINGW*|MSYS*|Windows*) WINLIBS="-lshell32 -lole32 -luuid -lcomdlg32 -lwinhttp" ;; *) WINLIBS="" ;; esac  # settings_store.o and font_selection.o need them on Windows
OBJS=""
for f in src/*.o; do case "$f" in src/main.o|src/video_compare.o) ;; *) OBJS="$OBJS $f" ;; esac; done
g++ -O2 -std=c++14 -D__STDC_CONSTANT_MACROS -Wall -Wextra -Wno-deprecated-declarations -Isrc -Ithird_party -I$FFD/include -I$SDL/include -I$SDL/include/SDL2 -I$TTF/include \
  tests/threading_tests.cpp $OBJS -L$FFD/lib -L$SDL/lib -L$TTF/lib -lavformat -lavcodec -lavfilter -lavutil -lswscale -lswresample -lSDL2_ttf -lSDL2 $WINLIBS -o $D/threading_tests.exe
PATH="$PWD/$FFD/bin:$PWD/$SDL/bin:$PWD/$TTF/bin:$PATH"
export PATH

MODE="${1:-check}"
[ $# -gt 0 ] && shift
./$D/threading_tests.exe "$MODE" "$@"
