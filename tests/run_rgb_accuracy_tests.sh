#!/bin/sh
# RGB accuracy tests. Run from the repo root in Git Bash:
#   export PATH="$PWD/build-deps/w64devkit/bin:$PATH"; make -k -j8; sh tests/run_rgb_accuracy_tests.sh
#   sh tests/run_rgb_accuracy_tests.sh report [modes] [pix_fmts]    measurement tables instead of the pass/fail checks
#   sh tests/run_rgb_accuracy_tests.sh bench                         ms per 4K frame of the converter on a 10-bit source
# (a) Y'CbCr -> R'G'B' 16-bit accuracy against a float64 reference (10/12-bit, 4:2:0 / 4:4:4, BT.709 / 601 / 2020, limited / full, grey ramps +
#     saturated and random patches) for the converter and for the zscale normalisation chain
# (b) --no-dither 16 -> 8-bit step rounds (v * 255 + 32767) / 65535 instead of truncating; dither stays within 1 code
# (c) passthrough (709 tag, swscale) and normalised (601 tag, zscale) grey ramps agree (RGB48 within 64, 8-bit within 1 code)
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
  tests/rgb_convert.cpp $OBJS -L$FFD/lib -L$SDL/lib -L$TTF/lib -lavformat -lavcodec -lavfilter -lavutil -lswscale -lswresample -lSDL2_ttf -lSDL2 $WINLIBS -o $D/rgb_convert.exe
PATH="$PWD/$FFD/bin:$PWD/$SDL/bin:$PWD/$TTF/bin:$PATH"
export PATH

case "${1:-check}" in
  report)
    python tests/rgb_accuracy_tests.py report $D "$PWD/$D/rgb_convert.exe" ${2:-sws-accurate,sws-bilinear,conv-rgb48,conv-rgb48-fast,zscale} ${3:-yuv420p10le,yuv444p10le,yuv420p12le}
    ;;
  legacy)
    python tests/rgb_accuracy_tests.py legacy $D "$PWD/$D/rgb_convert.exe"
    ;;
  bench)
    python tests/rgb_accuracy_tests.py bench $D "$PWD/$D/rgb_convert.exe"
    ;;
  *)
    python tests/rgb_accuracy_tests.py check $D "$PWD/$D/rgb_convert.exe"
    ;;
esac
rm -f $D/*.raw $D/*.yuv
