Expected captures that changed on purpose with the RGB accuracy fix (2026-11-11).

tests/tone_data/before/ is never regenerated: it still holds the captures taken before the tone-mapping redesign. Four groups of captures moved on
purpose, because swscale's YUV -> RGB48 white is now 65535 instead of 65283 (limited range; the same gain for every source depth, 8-bit included) and
the --no-dither 16 -> 8-bit step rounds instead of truncating. Differences are after - before:
  sdr10_709_b10_d0 / _d1        RGB48 (10-bit display mode), 10-bit source: -1..+255 codes at 16 bits, mean +114; not dithered, so d0 == d1
  sdr8_709_b10_d0 / _d1         RGB48, 8-bit source: -1..+254, mean +119 (8-bit and 10-bit sources now agree in the 10-bit display mode)
  sdr8_untagged_sd_b10_d0 / _d1 RGB48, 8-bit SD source: -4..+257, mean +90
  sdr10_709_b8_d1               RGB24 with blue-noise dither, 10-bit source: -1..+1 per sample, mean +0.444 codes (the 0.4% gain)
  sdr10_709_b8_d0               RGB24 --no-dither, 10-bit source: -1..+1 per sample, mean 0.000 (rounding instead of the old direct swscale step)
md5.txt holds the md5 of the new captures (md5sum format). tests/run_tone_tests.sh (c) compares those captures against these sums and every other
one against before/ byte for byte (8-bit source -> RGB24 stays the unmodified direct swscale path: sdr8_709_b8_*, sdr8_untagged_sd_b8_* are identical).
The values themselves are checked against a float64 reference by tests/run_rgb_accuracy_tests.sh.
