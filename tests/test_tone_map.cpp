// Native tone map checks. Build/run: tests/run_tone_tests.sh
//
//   test_tone_map unit                 exposure (d) and helper unit tests
//   test_tone_map dump <in.u16> <dir>  maps the RGB48 codes of in.u16 (packed R,G,B uint16) with every profile and writes
//                                      <dir>/<case>.u16 (round(v*65535)) and <dir>/<case>.u8 (round(v*255)) for tone_reference.py
//   test_tone_map bench [threads]      times map_rows on a 3840x2160 frame (dither output)
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "row_workers.h"
#include "tone_map.h"

static int fails = 0;

static void check(const bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    fails++;
  }
}

struct Case {
  const char* name;
  ToneMode mode;
  double ev;
  double peak;
  bool look;
  HdrTransfer transfer;
};

static const Case kCases[] = {
    {"mobius_look", ToneMode::Mobius, 0.0, 1000.0, true, HdrTransfer::PQ},
    {"mobius_nolook", ToneMode::Mobius, 0.0, 1000.0, false, HdrTransfer::PQ},
    {"mobius_look_ev+1.5", ToneMode::Mobius, 1.5, 1000.0, true, HdrTransfer::PQ},
    {"mobius_nolook_ev-2", ToneMode::Mobius, -2.0, 1000.0, false, HdrTransfer::PQ},
    {"bt2390_p1000", ToneMode::Bt2390, 0.0, 1000.0, true, HdrTransfer::PQ},
    {"bt2390_p4000", ToneMode::Bt2390, 0.0, 4000.0, true, HdrTransfer::PQ},
    {"bt2390_p1000_ev+1", ToneMode::Bt2390, 1.0, 1000.0, true, HdrTransfer::PQ},
    {"hlg_mobius_look", ToneMode::Mobius, 0.0, 1000.0, true, HdrTransfer::HLG},
    {"hlg_bt2390_p1000", ToneMode::Bt2390, 0.0, 1000.0, true, HdrTransfer::HLG},
};

static ToneMapper make_mapper(const Case& c) {
  ToneSettings s;
  s.mode = c.mode;
  s.exposure_ev = c.ev;
  s.peak_nits = c.peak;
  s.preview_look = c.look;
  return ToneMapper(s, c.transfer);
}

static int run_unit() {
  // (d) exposure: +1 EV doubles linear light before the curve. For a grey code c the display value must be
  // oetf(curve(2 * L(c))) with EV +1 and oetf(curve(L(c))) with EV 0 (look off, so the output is the curve alone).
  double max_err = 0.0;
  for (const ToneMode mode : {ToneMode::Mobius, ToneMode::Bt2390}) {
    ToneSettings s0;
    s0.mode = mode;
    s0.preview_look = false;
    ToneSettings s1 = s0;
    s1.exposure_ev = 1.0;
    const ToneMapper m0(s0, HdrTransfer::PQ);
    const ToneMapper m1(s1, HdrTransfer::PQ);
    check(std::fabs(m1.exposure_gain() - 2.0) < 1e-12, "exposure gain of +1 EV is 2");
    const double norm = mode == ToneMode::Bt2390 ? 100.0 / TONE_REFERENCE_WHITE_NITS : 1.0;
    for (int code = 1000; code < 65536; code += 997) {
      const double l = tone_math::pq_eotf(code / 65535.0) * 100.0;
      const uint16_t in[3] = {static_cast<uint16_t>(code), static_cast<uint16_t>(code), static_cast<uint16_t>(code)};
      float o0[3];
      float o1[3];
      m0.map_pixel(in, o0);
      m1.map_pixel(in, o1);
      // grey through the BT.2020 -> BT.709 matrix stays grey (rows sum to 1)
      const double e0 = std::pow(std::min(1.0, m0.curve(l) * norm), 1.0 / 2.4);
      const double e1 = std::pow(std::min(1.0, m1.curve(2.0 * l) * norm), 1.0 / 2.4);
      max_err = std::max(max_err, std::max(std::fabs(o0[1] - e0), std::fabs(o1[1] - e1)));
    }
  }
  std::printf("exposure +1 EV: max |display - oetf(curve(2L))| = %.3g (8-bit codes: %.4f)\n", max_err, max_err * 255.0);
  check(max_err * 255.0 < 0.05, "exposure doubles linear light before the curve");

  // clamp/step of the exposure chip
  check(clamp_exposure_ev(3.7) == 3.0 && clamp_exposure_ev(-9) == -3.0 && clamp_exposure_ev(0.74) == 0.5, "exposure clamp/step");

  // mode parsing and cycling
  ToneMode m = ToneMode::Off;
  check(parse_tone_mode("mobius", &m) && m == ToneMode::Mobius, "mobius is the Mobius curve mode");
  check(!parse_tone_mode("unknown-mode", &m), "an unknown mode name is rejected");
  check(std::string(tone_mode_cli_name(ToneMode::Mobius)) == "mobius" && std::string(tone_mode_label(ToneMode::Mobius)) == "SDR Mobius", "user-visible names of the Mobius mode");
  check(std::string(tone_mode_cli_name(ToneMode::Bt2390)) == "bt2390" && std::string(tone_mode_cli_name(ToneMode::Off)) == "off", "other cli names");
  check(parse_tone_mode("auto", &m) && m == ToneMode::Mobius, "auto -> mobius");
  check(parse_tone_mode("on", &m) && m == ToneMode::Mobius, "on -> mobius");
  check(parse_tone_mode("off", &m) && m == ToneMode::Off, "off");
  check(parse_tone_mode("bt2390", &m) && m == ToneMode::Bt2390, "bt2390");
  check(!parse_tone_mode("rel", &m), "rel is not a plain mode (main.cpp maps it with a warning)");
  check(cycle_tone_mode(ToneMode::Bt2390, 1) == ToneMode::Off && cycle_tone_mode(ToneMode::Off, -1) == ToneMode::Bt2390, "cycle");

  // BT.2390 anchors: identity below the knee, source peak -> target peak
  check(std::fabs(tone_math::bt2390_eetf_nits(50.0, 1000.0, 203.0) - 50.0) < 1e-6, "EETF identity below knee");
  check(std::fabs(tone_math::bt2390_eetf_nits(1000.0, 1000.0, 203.0) - 203.0) < 1e-6, "EETF peak -> target");
  std::printf("BT.2390 p1000: 203 nits -> %.2f nits; 100 -> %.2f; 400 -> %.2f\n", tone_math::bt2390_eetf_nits(203.0, 1000.0, 203.0), tone_math::bt2390_eetf_nits(100.0, 1000.0, 203.0),
              tone_math::bt2390_eetf_nits(400.0, 1000.0, 203.0));

  std::printf("%s (%d failures)\n", fails == 0 ? "UNIT OK" : "UNIT FAILED", fails);
  return fails == 0 ? 0 : 1;
}

static int run_dump(const char* in_path, const std::string& dir) {
  FILE* f = std::fopen(in_path, "rb");
  if (f == nullptr) {
    std::printf("cannot open %s\n", in_path);
    return 2;
  }
  std::vector<uint16_t> in;
  uint16_t buf[3];
  while (std::fread(buf, 2, 3, f) == 3) {
    in.insert(in.end(), buf, buf + 3);
  }
  std::fclose(f);
  const int n = static_cast<int>(in.size() / 3);

  for (const Case& c : kCases) {
    const ToneMapper mapper = make_mapper(c);
    std::vector<uint16_t> out16(in.size());
    std::vector<uint8_t> out8(in.size());
    mapper.map_rows(reinterpret_cast<const uint8_t*>(in.data()), n * 6, reinterpret_cast<uint8_t*>(out16.data()), n * 6, n, 0, 1, ToneOutput::Rgb48Full);
    mapper.map_rows(reinterpret_cast<const uint8_t*>(in.data()), n * 6, out8.data(), n * 3, n, 0, 1, ToneOutput::Rgb24Round);
    FILE* o = std::fopen((dir + "/" + c.name + ".u16").c_str(), "wb");
    std::fwrite(out16.data(), 2, out16.size(), o);
    std::fclose(o);
    o = std::fopen((dir + "/" + c.name + ".u8").c_str(), "wb");
    std::fwrite(out8.data(), 1, out8.size(), o);
    std::fclose(o);
  }
  std::printf("dumped %d pixels x %d cases\n", n, static_cast<int>(sizeof(kCases) / sizeof(kCases[0])));
  return 0;
}

static int run_bench(const int threads) {
  const int w = 3840;
  const int h = 2160;
  std::vector<uint16_t> src(static_cast<size_t>(w) * h * 3);
  // picture-like content: smooth colour gradients over the PQ range (0..~1500 nits) plus +-128 codes of noise
  uint32_t seed = 12345;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      for (int c = 0; c < 3; c++) {
        seed = seed * 1664525u + 1013904223u;
        const double base = 8000.0 + 40000.0 * (0.5 + 0.5 * std::sin(x * (0.0021 + 0.0007 * c) + y * 0.0013 * (c + 1)));
        const int v = static_cast<int>(base) + static_cast<int>((seed >> 16) & 255u) - 128;
        src[(static_cast<size_t>(y) * w + x) * 3 + c] = static_cast<uint16_t>(std::min(65535, std::max(0, v)));
      }
    }
  }
  std::vector<uint8_t> dst(static_cast<size_t>(w) * h * 3);
  RowWorkers workers(threads);
  for (const Case& c : kCases) {
    const ToneMapper mapper = make_mapper(c);
    double best = 1e9;
    for (int it = 0; it < 7; it++) {
      const auto t0 = std::chrono::steady_clock::now();
      workers.run_static(h, [&](const int r0, const int r1) { mapper.map_rows(reinterpret_cast<const uint8_t*>(src.data()), w * 6, dst.data(), w * 3, w, r0, r1, ToneOutput::Rgb24Dither); });
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      best = std::min(best, ms);
    }
    std::printf("bench %-20s 3840x2160 %d threads: %.2f ms\n", c.name, threads, best);
  }
  return 0;
}

int main(int argc, char** argv) {
  const std::string cmd = argc > 1 ? argv[1] : "unit";
  if (cmd == "unit") {
    return run_unit();
  }
  if (cmd == "dump" && argc > 3) {
    return run_dump(argv[2], argv[3]);
  }
  if (cmd == "bench") {
    return run_bench(argc > 2 ? std::atoi(argv[2]) : 8);
  }
  std::printf("usage: test_tone_map unit | dump <in.u16> <dir> | bench [threads]\n");
  return 2;
}
