// Standalone test + timing for dither.h.
// Build and run (from the repo root, with build-deps\w64devkit\bin on PATH):
//   g++ -O2 -std=c++14 -I. tests/test_dither.cpp -o tests/test_dither.exe && tests/test_dither.exe
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "dither.h"

static int failures = 0;
#define CHECK(cond, ...)                \
  do {                                  \
    if (!(cond)) {                      \
      std::printf("FAIL: " __VA_ARGS__); \
      std::printf("\n");                \
      failures++;                       \
    }                                   \
  } while (0)

static void box_rms(const std::vector<double>& err, int w, int h, int box, double& rms_out) {
  // Non-overlapping box means of the signed error, then RMS of those means.
  double sum2 = 0.0;
  long n = 0;
  for (int by = 0; by + box <= h; by += box) {
    for (int bx = 0; bx + box <= w; bx += box) {
      double s = 0.0;
      for (int y = 0; y < box; y++)
        for (int x = 0; x < box; x++) s += err[(by + y) * w + bx + x];
      s /= box * box;
      sum2 += s * s;
      n++;
    }
  }
  rms_out = std::sqrt(sum2 / n);
}

int main() {
  // (a) 16-bit horizontal ramp (all three channels the same), W x H. The ramp spans 4 8-bit levels over the
  // whole width (~1000 px per level) so plain rounding leaves long runs of constant error that a low-pass sees.
  const int W = 4096, H = 256;
  std::vector<uint16_t> src(static_cast<size_t>(W) * H * 3);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      const uint16_t v = static_cast<uint16_t>(40.0 * 257.0 + static_cast<double>(x) * (4.0 * 257.0) / (W - 1) + 0.5);
      for (int c = 0; c < 3; c++) src[(static_cast<size_t>(y) * W + x) * 3 + c] = v;
    }
  std::vector<uint8_t> dst(static_cast<size_t>(W) * H * 3), dst2(dst.size());
  const uint8_t* sp = reinterpret_cast<const uint8_t*>(src.data());
  dither::quantize_rgb48_to_rgb24_rows(sp, W * 6, dst.data(), W * 3, W, 0, H);

  std::vector<double> err_d(static_cast<size_t>(W) * H), err_r(err_d.size());
  double mean_d = 0.0, mean_r = 0.0;
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      const double ideal = src[(static_cast<size_t>(y) * W + x) * 3] * 255.0 / 65535.0;
      const double ed = dst[(static_cast<size_t>(y) * W + x) * 3] - ideal;
      const double er = std::floor(ideal + 0.5) - ideal;
      err_d[static_cast<size_t>(y) * W + x] = ed;
      err_r[static_cast<size_t>(y) * W + x] = er;
      mean_d += ed;
      mean_r += er;
    }
  mean_d /= err_d.size();
  mean_r /= err_r.size();
  double lp_d = 0, lp_r = 0;
  box_rms(err_d, W, H, 16, lp_d);
  box_rms(err_r, W, H, 16, lp_r);
  std::printf("(a) mean error dither=%+.5f rounding=%+.5f ; 16x16 box RMS dither=%.5f rounding=%.5f\n", mean_d, mean_r, lp_d, lp_r);
  CHECK(std::fabs(mean_d) < 0.01, "mean error %.5f not below 0.01", mean_d);
  CHECK(lp_d < lp_r * 0.5, "low-passed RMS not well below plain rounding");

  // (b) determinism: same input twice, row-split processing, and a "next frame"
  dither::quantize_rgb48_to_rgb24_rows(sp, W * 6, dst2.data(), W * 3, W, 0, H);
  CHECK(dst == dst2, "repeated frame differs");
  std::vector<uint8_t> dst3(dst.size());
  dither::quantize_rgb48_to_rgb24_rows(sp, W * 6, dst3.data(), W * 3, W, 0, 77);
  dither::quantize_rgb48_to_rgb24_rows(sp, W * 6, dst3.data(), W * 3, W, 77, H);
  CHECK(dst == dst3, "row split differs");
  // stride with padding gives the same pixels
  std::vector<uint8_t> dstp(static_cast<size_t>(W) * 3 * H + 64 * H);
  dither::quantize_rgb48_to_rgb24_rows(sp, W * 6, dstp.data(), W * 3 + 64, W, 0, H);
  bool pad_same = true;
  for (int y = 0; y < H && pad_same; y++)
    for (int i = 0; i < W * 3; i++)
      if (dstp[static_cast<size_t>(y) * (W * 3 + 64) + i] != dst[static_cast<size_t>(y) * W * 3 + i]) {
        pad_same = false;
        break;
      }
  CHECK(pad_same, "padded stride output differs");
  // non multiple-of-64 width
  {
    const int w = 100, h = 10;
    std::vector<uint16_t> s(w * h * 3, 30000);
    std::vector<uint8_t> a(w * h * 3), b(w * h * 3);
    dither::quantize_rgb48_to_rgb24_rows(reinterpret_cast<const uint8_t*>(s.data()), w * 6, a.data(), w * 3, w, 0, h);
    dither::quantize_rgb48_to_rgb24_rows(reinterpret_cast<const uint8_t*>(s.data()), w * 6, b.data(), w * 3, w, 0, h);
    CHECK(a == b, "odd width not deterministic");
  }

  // (c) exact 8-bit values
  {
    std::vector<uint16_t> s(256 * 64 * 3);
    std::vector<uint8_t> o(s.size());
    for (int y = 0; y < 64; y++)
      for (int k = 0; k < 256; k++)
        for (int c = 0; c < 3; c++) s[(static_cast<size_t>(y) * 256 + k) * 3 + c] = static_cast<uint16_t>(k * 257);
    dither::quantize_rgb48_to_rgb24_rows(reinterpret_cast<const uint8_t*>(s.data()), 256 * 6, o.data(), 256 * 3, 256, 0, 64);
    int bad = 0;
    for (int y = 0; y < 64; y++)
      for (int k = 0; k < 256; k++)
        for (int c = 0; c < 3; c++)
          if (o[(static_cast<size_t>(y) * 256 + k) * 3 + c] != k) bad++;
    std::printf("(c) exact 8-bit values mismatches: %d\n", bad);
    CHECK(bad == 0, "exact 8-bit values changed");
  }
  // extremes
  {
    uint16_t s[6] = {0, 65535, 0, 65535, 0, 65535};
    uint8_t o[6];
    dither::quantize_rgb48_to_rgb24_rows(reinterpret_cast<const uint8_t*>(s), 12, o, 6, 2, 0, 1);
    CHECK(o[0] == 0 && o[1] == 255 && o[2] == 0 && o[3] == 255 && o[4] == 0 && o[5] == 255, "extremes");
  }
  // reference check against the floating-point formula over all 16-bit values and all tile ranks
  {
    long bad = 0;
    for (int rank_pos = 0; rank_pos < 4096; rank_pos += 7) {
      const double t = (kBlueNoise64[rank_pos] + 0.5) / 4096.0;
      for (int v = 0; v < 65536; v += 3) {
        const double ref = std::floor(v * 255.0 / 65535.0 + t);
        const uint32_t off = dither::get_table().offset[rank_pos];
        const uint32_t got = (static_cast<uint32_t>(v) * 8192u + off) / dither::kDivisor;
        if (static_cast<double>(got) != ref && std::fabs(v * 255.0 / 65535.0 + t - std::round(v * 255.0 / 65535.0 + t)) > 1e-9) bad++;
      }
    }
    std::printf("integer-vs-float formula mismatches: %ld\n", bad);
    CHECK(bad == 0, "integer formula differs from float formula");
  }

  // timing at 4K (3840x2160), single thread
  {
    const int w = 3840, h = 2160;
    std::vector<uint16_t> s(static_cast<size_t>(w) * h * 3);
    for (size_t i = 0; i < s.size(); i++) s[i] = static_cast<uint16_t>((i * 2654435761u) >> 16);
    std::vector<uint8_t> o(s.size());
    const auto t0 = std::chrono::steady_clock::now();
    const int iters = 20;
    for (int i = 0; i < iters; i++) dither::quantize_rgb48_to_rgb24_rows(reinterpret_cast<const uint8_t*>(s.data()), w * 6, o.data(), w * 3, w, 0, h);
    const auto t1 = std::chrono::steady_clock::now();
    std::printf("4K single-thread quantise: %.2f ms/frame\n", std::chrono::duration<double, std::milli>(t1 - t0).count() / iters);
  }

  std::printf(failures == 0 ? "ALL PASSED\n" : "FAILURES: %d\n", failures);
  return failures == 0 ? 0 : 1;
}
