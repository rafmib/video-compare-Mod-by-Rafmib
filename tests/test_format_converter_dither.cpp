// Integration test for FormatConverter dithering (needs the FFmpeg libs). Built by tests/tests.mk (make check) and tests/run_tests.sh
#include <cmath>
#include <cstdio>
#include <vector>
#include "format_converter.h"
extern "C" {
#include <libavutil/imgutils.h>
}

static AVFrame* make_frame(int w, int h, AVPixelFormat fmt) {
  AVFrame* f = av_frame_alloc();
  f->format = fmt;
  f->width = w;
  f->height = h;
  f->color_range = AVCOL_RANGE_JPEG;
  f->colorspace = AVCOL_SPC_BT709;
  av_frame_get_buffer(f, 32);
  return f;
}

int main() {
  int fails = 0;
  const int W = 1280, H = 128;
  // yuv420p10le: luma ramp spanning 4 8-bit levels (~16 10-bit codes), full range, neutral chroma
  AVFrame* src = make_frame(W, H, AV_PIX_FMT_YUV420P10LE);
  for (int y = 0; y < H; y++) {
    uint16_t* row = reinterpret_cast<uint16_t*>(src->data[0] + y * src->linesize[0]);
    for (int x = 0; x < W; x++) row[x] = static_cast<uint16_t>(400 + (x * 16) / W);
  }
  for (int p = 1; p < 3; p++)
    for (int y = 0; y < H / 2; y++) {
      uint16_t* row = reinterpret_cast<uint16_t*>(src->data[p] + y * src->linesize[p]);
      for (int x = 0; x < W / 2; x++) row[x] = 512;
    }
  src->pts = 0;

  AVFrame* d_on = make_frame(W, H, AV_PIX_FMT_RGB24);
  AVFrame* d_on2 = make_frame(W, H, AV_PIX_FMT_RGB24);
  AVFrame* d_off = make_frame(W, H, AV_PIX_FMT_RGB24);
  const int flags = SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND;
  FormatConverter on(W, H, W, H, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_RGB24, AVCOL_SPC_BT709, AVCOL_RANGE_JPEG, ConversionFit::Stretch, NONE, flags, true);
  FormatConverter off(W, H, W, H, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_RGB24, AVCOL_SPC_BT709, AVCOL_RANGE_JPEG, ConversionFit::Stretch, NONE, flags, false);
  on(src, d_on);
  on(src, d_on2);
  off(src, d_off);
  std::printf("10-bit src: dither_active on=%d off=%d\n", on.dither_active(), off.dither_active());
  if (!on.dither_active() || off.dither_active()) fails++;

  long diff_pixels = 0, repeat_diff = 0;
  double mean_on = 0, mean_off = 0;
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W * 3; x++) {
      const uint8_t a = d_on->data[0][y * d_on->linesize[0] + x];
      const uint8_t b = d_off->data[0][y * d_off->linesize[0] + x];
      const uint8_t c = d_on2->data[0][y * d_on2->linesize[0] + x];
      mean_on += a;
      mean_off += b;
      if (a != b) diff_pixels++;
      if (a != c) repeat_diff++;
    }
  mean_on /= W * 3.0 * H;
  mean_off /= W * 3.0 * H;
  std::printf("mean on=%.4f off=%.4f ; samples differing dither vs plain=%ld ; repeat mismatches=%ld\n", mean_on, mean_off, diff_pixels, repeat_diff);
  if (diff_pixels == 0 || repeat_diff != 0) fails++;

  // 8-bit source: no dither path
  AVFrame* src8 = make_frame(W, H, AV_PIX_FMT_YUV420P);
  for (int p = 0; p < 3; p++)
    for (int y = 0; y < (p ? H / 2 : H); y++)
      for (int x = 0; x < (p ? W / 2 : W); x++) src8->data[p][y * src8->linesize[p] + x] = p ? 128 : (100 + x / 64);
  FormatConverter c8(W, H, W, H, AV_PIX_FMT_YUV420P, AV_PIX_FMT_RGB24, AVCOL_SPC_BT709, AVCOL_RANGE_JPEG, ConversionFit::Stretch, NONE, flags, true);
  AVFrame* d8 = make_frame(W, H, AV_PIX_FMT_RGB24);
  src8->pts = 0;
  c8(src8, d8);
  std::printf("8-bit src: dither_active=%d\n", c8.dither_active());
  if (c8.dither_active()) fails++;

  std::printf(fails == 0 ? "ALL PASSED\n" : "FAILURES: %d\n", fails);
  return fails;
}
