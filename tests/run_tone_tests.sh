#!/bin/sh
# Shared HDR -> SDR display transform checks. Run from the repo root in Git Bash:
#   export PATH="$PWD/build-deps/w64devkit/bin:$PATH"; make -k -j8; sh tests/run_tone_tests.sh
# (a) native transform vs float64 reference (tests/tone_reference.py)
# (b) identical PQ pixels with different HDR side data -> byte-identical converter output, per tone mode and bit depth
# (c) SDR non-regression: byte-identical to the captures taken before the redesign (tests/tone_data/before, never regenerate); the captures listed
#     in tests/tone_data/accuracy_expected/md5.txt (changed on purpose by the RGB accuracy fix) are compared by md5 instead
# (d) exposure unit test (+1 EV doubles linear light before the curve)
# plus a 4K timing of the per-pixel pass (8 threads).
set -e
FFD=${FFD:-ffmpeg-$(awk -F' := ' '$1 == "GYAN_FFMPEG_VERSION" { print $2 }' windows_deps.mk | tr -d ' ')-full_build-shared}
[ -d "$FFD" ] || FFD=$(ls -d ffmpeg-*-full_build-shared | tail -1)
# FFmpeg tree: the pinned version of windows_deps.mk, else the newest local tree (override: FFD=ffmpeg-...-full_build-shared)
SDL=SDL2-devel-2.32.10-mingw/SDL2-2.32.10/x86_64-w64-mingw32
TTF=SDL2_ttf-devel-2.24.0-mingw/SDL2_ttf-2.24.0/x86_64-w64-mingw32
D=tests/tone_data
mkdir -p $D/ref $D/after $D/identity

g++ -Ofast -std=c++14 -Wall -Wextra -Isrc -Ithird_party -I$FFD/include tests/test_tone_map.cpp src/tone_map.cpp -o $D/test_tone_map.exe
echo "== (d) unit"
./$D/test_tone_map.exe unit

echo "== (a) reference"
python tests/tone_reference.py gen $D/ref/in.u16
./$D/test_tone_map.exe dump $D/ref/in.u16 $D/ref
python tests/tone_reference.py check $D/ref/in.u16 $D/ref

# pipeline harness: links the application objects of the last make (all but main.o and video_compare.o)
case "$(uname -s)" in MINGW*|MSYS*|Windows*) WINLIBS="-lshell32 -lole32 -luuid -lcomdlg32 -lwinhttp" ;; *) WINLIBS="" ;; esac  # settings_store.o, font_selection.o and the update check (http_get.o) need them on Windows
OBJS=""
for f in src/*.o; do case "$f" in src/main.o|src/video_compare.o) ;; *) OBJS="$OBJS $f" ;; esac; done
g++ -O2 -std=c++14 -D__STDC_CONSTANT_MACROS -Wno-deprecated-declarations -Isrc -Ithird_party -I$FFD/include -I$SDL/include -I$SDL/include/SDL2 -I$TTF/include \
  tests/tone_pipeline_capture.cpp $OBJS -L$FFD/lib -L$SDL/lib -L$TTF/lib -lavformat -lavcodec -lavfilter -lavutil -lswscale -lswresample -lSDL2_ttf -lSDL2 $WINLIBS -o $D/capture.exe
PATH="$PWD/$FFD/bin:$PWD/$SDL/bin:$PWD/$TTF/bin:$PATH"
export PATH

# synthetic clips (deterministic: nullsrc + geq, lossless x265 for HDR)
SRC="nullsrc=s=640x360:r=1,format=yuv420p10le,geq=lum='64+(X/W)*876':cb='512+(Y/H-0.5)*600':cr='512+(0.5-X/W)*400'"
X="lossless=1:log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:range=limited"
MD="master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)"
[ -f $D/pq_plain.mkv ] || ffmpeg -hide_banner -loglevel error -y -f lavfi -i "$SRC" -frames:v 3 -c:v libx265 -x265-params "$X" $D/pq_plain.mkv
[ -f $D/pq_meta1000.mkv ] || ffmpeg -hide_banner -loglevel error -y -f lavfi -i "$SRC" -frames:v 3 -c:v libx265 -x265-params "$X:hdr10=1:$MD""L(10000000,1):max-cll=1000,400" $D/pq_meta1000.mkv
[ -f $D/pq_meta4000.mkv ] || ffmpeg -hide_banner -loglevel error -y -f lavfi -i "$SRC" -frames:v 3 -c:v libx265 -x265-params "$X:hdr10=1:$MD""L(40000000,50):max-cll=3500,900" $D/pq_meta4000.mkv

echo "== (b) identity across HDR side data"
fail=0
for mode in mobius bt2390 off; do
  for bits in 8 10; do
    for f in pq_plain pq_meta1000 pq_meta4000; do
      ./$D/capture.exe $D/$f.mkv $D/identity/${f}_${mode}_b${bits}.raw 3 $bits 1 $mode 0 1000 > /dev/null 2>&1
    done
    n=$(md5sum $D/identity/pq_*_${mode}_b${bits}.raw | cut -d' ' -f1 | sort -u | wc -l)
    echo "$mode ${bits}-bit: distinct outputs over 3 side-data variants = $n"
    [ "$n" -eq 1 ] || fail=1
  done
done

echo "== (c) SDR non-regression"
for clip in sdr8_709 sdr10_709 sdr8_untagged_sd; do
  for bits in 8 10; do
    for d in 1 0; do
      n=${clip}_b${bits}_d${d}.raw
      ./$D/capture.exe $D/$clip.mkv $D/after/$n 6 $bits $d > /dev/null 2>&1
      # captures that moved on purpose with the RGB accuracy fix (RGB48 white 65535 instead of 65283, rounding instead of truncation) are listed in
      # $D/accuracy_expected/md5.txt (see its README.txt) and compared by sum; every other capture must still equal before/ byte for byte
      want=$(grep " \*$n\$" $D/accuracy_expected/md5.txt | cut -d' ' -f1)
      if [ -n "$want" ]; then
        got=$(md5sum $D/after/$n | cut -d' ' -f1)
        if [ "$want" = "$got" ]; then echo "expected (RGB accuracy fix) $n"; else echo "DIFFERENT $n"; fail=1; fi
      elif cmp -s $D/before/$n $D/after/$n; then echo "identical $n"; else echo "DIFFERENT $n"; fail=1; fi
    done
  done
done

echo "== timing"
./$D/test_tone_map.exe bench 8

[ $fail -eq 0 ] && echo "ALL TONE TESTS PASSED" || { echo "TONE TESTS FAILED"; exit 1; }
