#!/bin/sh
# SDR colour-tag tests for the zscale SDR normalisation. Run from the repo root in Git Bash:
#   export PATH="$PWD/build-deps/w64devkit/bin:$PATH"; make -k -j8; sh tests/run_sdr_tag_tests.sh
# Generates small lossless clips with the bundled ffmpeg (deterministic nullsrc + geq, libx264 -qp 0, tags set with setparams), runs each
# through Demuxer -> VideoDecoder -> VideoFilterer -> FormatConverter (tests/tone_pipeline_capture.cpp) and checks them with tests/sdr_tag_tests.py.
set -e
FFD=${FFD:-ffmpeg-$(awk -F' := ' '$1 == "GYAN_FFMPEG_VERSION" { print $2 }' windows_deps.mk | tr -d ' ')-full_build-shared}
[ -d "$FFD" ] || FFD=$(ls -d ffmpeg-*-full_build-shared | tail -1)
# FFmpeg tree: the pinned version of windows_deps.mk, else the newest local tree (override: FFD=ffmpeg-...-full_build-shared)
SDL=SDL2-devel-2.32.10-mingw/SDL2-2.32.10/x86_64-w64-mingw32
TTF=SDL2_ttf-devel-2.24.0-mingw/SDL2_ttf-2.24.0/x86_64-w64-mingw32
D=tests/sdr_tag_data
mkdir -p $D

case "$(uname -s)" in MINGW*|MSYS*|Windows*) WINLIBS="-lshell32 -lole32 -luuid -lcomdlg32 -lwinhttp" ;; *) WINLIBS="" ;; esac  # settings_store.o and font_selection.o need them on Windows
OBJS=""
for f in src/*.o; do case "$f" in src/main.o|src/video_compare.o) ;; *) OBJS="$OBJS $f" ;; esac; done
g++ -O2 -std=c++14 -D__STDC_CONSTANT_MACROS -Wno-deprecated-declarations -Isrc -Ithird_party -I$FFD/include -I$SDL/include -I$SDL/include/SDL2 -I$TTF/include \
  tests/tone_pipeline_capture.cpp $OBJS -L$FFD/lib -L$SDL/lib -L$TTF/lib -lavformat -lavcodec -lavfilter -lavutil -lswscale -lswresample -lSDL2_ttf -lSDL2 $WINLIBS -o $D/capture.exe
PATH="$PWD/$FFD/bin:$PWD/$SDL/bin:$PWD/$TTF/bin:$PATH"
export PATH

python tests/sdr_tag_tests.py $D "$PWD/$D/capture.exe"
rm -f $D/*.raw
