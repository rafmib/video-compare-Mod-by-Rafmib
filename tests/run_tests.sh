#!/bin/sh
# Rebuild and run the dither tests. Run from the repo root in a shell with build-deps/w64devkit/bin on PATH.
set -e
FF=${FF:-ffmpeg-$(awk -F' := ' '$1 == "GYAN_FFMPEG_VERSION" { print $2 }' windows_deps.mk | tr -d ' ')-full_build-shared}
[ -d "$FF" ] || FF=$(ls -d ffmpeg-*-full_build-shared | tail -1)
# FFmpeg tree: the pinned version of windows_deps.mk, else the newest local tree (override: FF=ffmpeg-...-full_build-shared)
g++ -O2 -std=c++14 -Wall -Wextra -Isrc -Ithird_party tests/test_dither.cpp -o tests/test_dither.exe
./tests/test_dither.exe
# links against the application objects from the last `make` (everything except main.o)
OBJS=$(ls src/*.o | grep -v '/main.o')
SDL=SDL2-devel-2.32.10-mingw/SDL2-2.32.10/x86_64-w64-mingw32
TTF=SDL2_ttf-devel-2.24.0-mingw/SDL2_ttf-2.24.0/x86_64-w64-mingw32
g++ -O2 -std=c++14 -D__STDC_CONSTANT_MACROS -Wall -Wextra -Wno-deprecated-declarations -Isrc -Ithird_party -I$FF/include tests/test_format_converter_dither.cpp $OBJS -L$FF/lib -L$SDL/lib -L$TTF/lib -lavformat -lavcodec -lavfilter -lavutil -lswscale -lswresample -lSDL2_ttf -lSDL2 -o tests/test_format_converter_dither.exe
PATH="$FF/bin:$SDL/bin:$TTF/bin:$PATH" ./tests/test_format_converter_dither.exe
