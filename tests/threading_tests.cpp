// Threading tests and micro-benchmark of FormatConverter (tests/run_threading_tests.sh).
//
//   threading_tests check             every threaded configuration must produce the very bytes of the single-threaded converter (threads = 1, the original
//                                     sws_getContext / sws_scale path with inline quantiser)
//   threading_tests bench [threads..] ms per 4K frame, 1 converter and 2 concurrent converters (left + right), thread counts default to 1 2 4 8 16
//
// check covers: 8-bit direct (RGB24 and RGB48), > 8-bit via RGB48 + dither / rounding, RGB48 source quantised directly, tone modes (PQ and HLG, Mobius and
// BT.2390, RGB24 and 10-bit display mode), both swscale flag sets, odd sizes and scaling, and a mid-stream flag change (reinit).
// Built with -DBASELINE it compiles against the pre-threading FormatConverter (no threads argument) to time the old code.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "format_converter.h"
extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

static const int FLAGS_ACCURATE = SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND;
static const int FLAGS_FAST = SWS_BILINEAR;

struct Rng {
  uint64_t s;
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return static_cast<uint32_t>(s >> 11);
  }
};

struct Frame {
  AVFrame* f{};
  Frame(const AVPixelFormat fmt, const int w, const int h) {
    f = av_frame_alloc();
    f->format = fmt;
    f->width = w;
    f->height = h;
    if (av_frame_get_buffer(f, 64) < 0) {
      std::fprintf(stderr, "frame alloc failed\n");
      std::exit(2);
    }
  }
  ~Frame() { av_frame_free(&f); }
  Frame(const Frame&) = delete;
  Frame& operator=(const Frame&) = delete;
};

// Random samples over the whole code range (clamping and out-of-gamut colours included) mixed with smooth gradients.
static void fill_source(AVFrame* f, const uint64_t seed) {
  Rng rng{seed * 0x9E3779B97F4A7C15ull + 88172645463325252ull};
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f->format));
  for (int p = 0; p < av_pix_fmt_count_planes(static_cast<AVPixelFormat>(f->format)); p++) {
    const int row_bytes = av_image_get_linesize(static_cast<AVPixelFormat>(f->format), f->width, p);
    const int rows = (p == 1 || p == 2) && desc->nb_components >= 3 && !(desc->flags & AV_PIX_FMT_FLAG_RGB) ? AV_CEIL_RSHIFT(f->height, desc->log2_chroma_h) : f->height;
    const int depth = desc->comp[0].depth;
    const uint32_t max = (1u << depth) - 1u;
    for (int y = 0; y < rows; y++) {
      uint8_t* row = f->data[p] + static_cast<size_t>(y) * f->linesize[p];
      if (depth <= 8) {
        for (int x = 0; x < row_bytes; x++) {
          row[x] = (y & 8) ? static_cast<uint8_t>(rng.next()) : static_cast<uint8_t>((x * 255) / std::max(1, row_bytes - 1));
        }
      } else {
        uint16_t* r16 = reinterpret_cast<uint16_t*>(row);
        for (int x = 0; x < row_bytes / 2; x++) {
          const uint32_t v = (y & 8) ? rng.next() & max : static_cast<uint32_t>((static_cast<uint64_t>(x) * max) / std::max(1, row_bytes / 2 - 1));
          r16[x] = static_cast<uint16_t>(v);
        }
      }
    }
  }
}

struct Case {
  std::string name;
  AVPixelFormat src_fmt;
  int src_w, src_h;
  int dst_w, dst_h;
  AVPixelFormat dst_fmt;
  AVColorSpace matrix;
  AVColorRange range;
  AVColorTransferCharacteristic trc;
  bool dither;
  ToneMode tone;  // Off = no tone state
  bool look;
};

static std::shared_ptr<const ToneMapState> make_tone(const ToneMode mode, const bool look) {
  if (mode == ToneMode::Off) {
    return nullptr;
  }
  ToneSettings settings;
  settings.mode = mode;
  settings.exposure_ev = 0.5;
  settings.preview_look = look;
  return std::make_shared<ToneMapState>(settings);
}

static std::unique_ptr<FormatConverter> make_converter(const Case& c, const int flags, const int threads) {
#ifdef BASELINE
  (void)threads;
  return std::make_unique<FormatConverter>(c.src_w, c.src_h, c.dst_w, c.dst_h, c.src_fmt, c.dst_fmt, c.matrix, c.range, ConversionFit::Stretch, NONE, flags, c.dither, make_tone(c.tone, c.look));
#else
  return std::make_unique<FormatConverter>(c.src_w, c.src_h, c.dst_w, c.dst_h, c.src_fmt, c.dst_fmt, c.matrix, c.range, ConversionFit::Stretch, NONE, flags, c.dither, make_tone(c.tone, c.look), threads);
#endif
}

static void tag_source(AVFrame* f, const Case& c, const int64_t pts) {
  f->colorspace = c.matrix;
  f->color_range = c.range;
  f->color_trc = c.trc;
  f->pts = pts;
}

static std::vector<uint8_t> grab(const AVFrame* f, const AVPixelFormat fmt) {
  const size_t row = static_cast<size_t>(av_image_get_linesize(fmt, f->width, 0));
  std::vector<uint8_t> out(row * static_cast<size_t>(f->height));
  for (int y = 0; y < f->height; y++) {
    std::memcpy(&out[static_cast<size_t>(y) * row], f->data[0] + static_cast<size_t>(y) * f->linesize[0], row);
  }
  return out;
}

// Converts two different source frames, the second after a flag change, and returns the three outputs.
static std::vector<std::vector<uint8_t>> run_case(const Case& c, const int flags, const int threads, int* used_threads) {
  Frame src(c.src_fmt, c.src_w, c.src_h);
  Frame dst(c.dst_fmt, c.dst_w, c.dst_h);
  std::vector<std::vector<uint8_t>> outputs;
  auto conv = make_converter(c, flags, threads);
#ifndef BASELINE
  if (used_threads != nullptr) {
    *used_threads = conv->threads();
  }
#else
  (void)used_threads;
#endif
  for (int frame = 0; frame < 3; frame++) {
    fill_source(src.f, 1000u + static_cast<uint64_t>(frame));
    tag_source(src.f, c, frame);
    std::memset(dst.f->data[0], 0xA5, static_cast<size_t>(dst.f->linesize[0]) * static_cast<size_t>(dst.f->height));
    if (frame == 2) {
      conv->set_pending_flags(flags == FLAGS_FAST ? FLAGS_ACCURATE : FLAGS_FAST);
    }
    (*conv)(src.f, dst.f);
    outputs.push_back(grab(dst.f, c.dst_fmt));
  }
  return outputs;
}

static int check() {
  const AVColorSpace bt709 = AVCOL_SPC_BT709, bt2020 = AVCOL_SPC_BT2020_NCL, bt601 = AVCOL_SPC_SMPTE170M;
  const AVColorRange tv = AVCOL_RANGE_MPEG, pc = AVCOL_RANGE_JPEG;
  const AVColorTransferCharacteristic sdr = AVCOL_TRC_BT709, pq = AVCOL_TRC_SMPTE2084, hlg = AVCOL_TRC_ARIB_STD_B67;
  const AVPixelFormat RGB24 = AV_PIX_FMT_RGB24, RGB48 = AV_PIX_FMT_RGB48LE;

  std::vector<Case> cases;
  struct Size {
    int w, h;
  };
  const Size sizes[] = {{1918, 1080}, {3840, 1606}, {720, 576}, {1280, 720}, {1000, 333}};
  for (const Size& s : sizes) {
    const std::string sz = std::to_string(s.w) + "x" + std::to_string(s.h);
    cases.push_back({"8bit 420 -> rgb24 " + sz, AV_PIX_FMT_YUV420P, s.w, s.h, s.w, s.h, RGB24, bt709, tv, sdr, true, ToneMode::Off, false});
    cases.push_back({"8bit 420 full -> rgb24 " + sz, AV_PIX_FMT_YUV420P, s.w, s.h, s.w, s.h, RGB24, bt601, pc, sdr, true, ToneMode::Off, false});
    cases.push_back({"8bit 420 -> rgb48 " + sz, AV_PIX_FMT_YUV420P, s.w, s.h, s.w, s.h, RGB48, bt709, tv, sdr, true, ToneMode::Off, false});
    cases.push_back({"10bit 420 -> rgb24 dither " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB24, bt709, tv, sdr, true, ToneMode::Off, false});
    cases.push_back({"10bit 420 -> rgb24 round " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB24, bt709, tv, sdr, false, ToneMode::Off, false});
    cases.push_back({"10bit 420 -> rgb48 " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB48, bt709, tv, sdr, true, ToneMode::Off, false});
    cases.push_back({"10bit 420 full -> rgb48 " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB48, bt2020, pc, sdr, true, ToneMode::Off, false});
    cases.push_back({"12bit 444 -> rgb24 dither " + sz, AV_PIX_FMT_YUV444P12LE, s.w, s.h, s.w, s.h, RGB24, bt601, tv, sdr, true, ToneMode::Off, false});
    cases.push_back({"rgb48 src -> rgb24 dither (direct) " + sz, RGB48, s.w, s.h, s.w, s.h, RGB24, bt709, pc, sdr, true, ToneMode::Off, false});
    cases.push_back({"PQ mobius -> rgb24 dither " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB24, bt2020, tv, pq, true, ToneMode::Mobius, false});
    cases.push_back({"PQ mobius look -> rgb24 round " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB24, bt2020, tv, pq, false, ToneMode::Mobius, true});
    cases.push_back({"PQ bt2390 -> rgb24 dither " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB24, bt2020, tv, pq, true, ToneMode::Bt2390, false});
    cases.push_back({"PQ bt2390 -> rgb48 (10-bit mode) " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB48, bt2020, tv, pq, true, ToneMode::Bt2390, false});
    cases.push_back({"HLG mobius -> rgb48 (10-bit mode) " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB48, bt2020, tv, hlg, true, ToneMode::Mobius, false});
    cases.push_back({"HLG bt2390 -> rgb24 dither " + sz, AV_PIX_FMT_YUV420P10LE, s.w, s.h, s.w, s.h, RGB24, bt2020, tv, hlg, true, ToneMode::Bt2390, false});
  }
  // scaling (the converter output size is the window size): up, down, and odd ratios
  cases.push_back({"8bit scaled up 1280x720 -> 1920x1080 rgb24", AV_PIX_FMT_YUV420P, 1280, 720, 1920, 1080, RGB24, bt709, tv, sdr, true, ToneMode::Off, false});
  cases.push_back({"10bit scaled down 3840x2160 -> 1917x1079 rgb24 dither", AV_PIX_FMT_YUV420P10LE, 3840, 2160, 1917, 1079, RGB24, bt709, tv, sdr, true, ToneMode::Off, false});
  cases.push_back({"10bit scaled 1918x1080 -> 1920x1080 rgb48", AV_PIX_FMT_YUV420P10LE, 1918, 1080, 1920, 1080, RGB48, bt709, tv, sdr, true, ToneMode::Off, false});
  cases.push_back({"PQ scaled 3840x1606 -> 2560x1073 rgb24", AV_PIX_FMT_YUV420P10LE, 3840, 1606, 2560, 1073, RGB24, bt2020, tv, pq, true, ToneMode::Mobius, false});
  // tiny output: falls back to one thread by itself
  cases.push_back({"8bit 64x48 -> rgb24", AV_PIX_FMT_YUV420P, 64, 48, 64, 48, RGB24, bt709, tv, sdr, true, ToneMode::Off, false});
  // a single-plane source with no chroma subsampling to deal with
  cases.push_back({"gray10 -> rgb24 dither 1918x1080", AV_PIX_FMT_GRAY10LE, 1918, 1080, 1918, 1080, RGB24, bt709, tv, sdr, true, ToneMode::Off, false});

  const int thread_counts[] = {2, 3, 7, 16};
  int failures = 0;
  size_t compared = 0;
  for (const Case& c : cases) {
    for (const int flags : {FLAGS_ACCURATE, FLAGS_FAST}) {
      const auto reference = run_case(c, flags, 1, nullptr);
      for (const int threads : thread_counts) {
        int used = 0;
        const auto got = run_case(c, flags, threads, &used);
        bool same = got.size() == reference.size();
        size_t first_diff = 0;
        size_t diff_count = 0;
        for (size_t i = 0; same && i < got.size(); i++) {
          if (got[i].size() != reference[i].size()) {
            same = false;
            break;
          }
          for (size_t b = 0; b < got[i].size(); b++) {
            if (got[i][b] != reference[i][b]) {
              if (diff_count == 0) {
                first_diff = b;
              }
              diff_count++;
            }
          }
          compared += got[i].size();
        }
        if (diff_count != 0 || !same) {
          failures++;
          std::printf("FAIL  %-62s flags=%x threads=%d (used %d): %zu bytes differ, first at %zu\n", c.name.c_str(), flags, threads, used, diff_count, first_diff);
        }
      }
    }
    std::printf("ok    %s\n", c.name.c_str());
    std::fflush(stdout);
  }
  std::printf("%zu bytes compared, %zu cases x 2 flag sets x %d thread counts x 3 frames (the third after a flag change), mismatching configurations: %d\n", compared, cases.size(), 4, failures);
  std::printf(failures == 0 ? "ALL THREADING CHECKS PASSED (byte-identical)\n" : "THREADING CHECKS FAILED: %d\n", failures);
  return failures == 0 ? 0 : 1;
}

// ---- benchmark ----

struct BenchCase {
  const char* name;
  Case c;
};

static double time_single(const Case& c, const int flags, const int threads, const int iterations) {
  Frame src(c.src_fmt, c.src_w, c.src_h);
  Frame dst(c.dst_fmt, c.dst_w, c.dst_h);
  fill_source(src.f, 7);
  tag_source(src.f, c, 0);
  auto conv = make_converter(c, flags, threads);
  for (int i = 0; i < 3; i++) {
    (*conv)(src.f, dst.f);
  }
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < iterations; i++) {
    src.f->pts = i;
    (*conv)(src.f, dst.f);
  }
  const auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::milli>(t1 - t0).count() / iterations;
}

// Two converters (left and right) driven by two threads at the same time, like the application does; returns ms per frame pair (wall clock).
static double time_dual(const Case& c, const int flags, const int threads, const int iterations) {
  Frame src_a(c.src_fmt, c.src_w, c.src_h), src_b(c.src_fmt, c.src_w, c.src_h);
  Frame dst_a(c.dst_fmt, c.dst_w, c.dst_h), dst_b(c.dst_fmt, c.dst_w, c.dst_h);
  fill_source(src_a.f, 7);
  fill_source(src_b.f, 8);
  tag_source(src_a.f, c, 0);
  tag_source(src_b.f, c, 0);
  auto conv_a = make_converter(c, flags, threads);
  auto conv_b = make_converter(c, flags, threads);
  for (int i = 0; i < 3; i++) {
    (*conv_a)(src_a.f, dst_a.f);
    (*conv_b)(src_b.f, dst_b.f);
  }

  std::mutex m;
  std::condition_variable cv;
  int ready = 0;
  bool go = false;
  auto worker = [&](FormatConverter* conv, Frame* src, Frame* dst) {
    {
      std::unique_lock<std::mutex> lk(m);
      ready++;
      cv.notify_all();
      cv.wait(lk, [&] { return go; });
    }
    for (int i = 0; i < iterations; i++) {
      (*conv)(src->f, dst->f);
    }
  };
  std::thread ta(worker, conv_a.get(), &src_a, &dst_a);
  std::thread tb(worker, conv_b.get(), &src_b, &dst_b);
  {
    std::unique_lock<std::mutex> lk(m);
    cv.wait(lk, [&] { return ready == 2; });
    go = true;
  }
  const auto t0 = std::chrono::steady_clock::now();
  cv.notify_all();
  ta.join();
  tb.join();
  const auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::milli>(t1 - t0).count() / iterations;
}

static int bench(const std::vector<int>& thread_counts, const int iterations) {
  const int w = 3840, h = 2160;
  const std::vector<BenchCase> cases = {
      {"10bit 420 -> rgb24 dither", {"", AV_PIX_FMT_YUV420P10LE, w, h, w, h, AV_PIX_FMT_RGB24, AVCOL_SPC_BT709, AVCOL_RANGE_MPEG, AVCOL_TRC_BT709, true, ToneMode::Off, false}},
      {"10bit 420 -> rgb48", {"", AV_PIX_FMT_YUV420P10LE, w, h, w, h, AV_PIX_FMT_RGB48LE, AVCOL_SPC_BT709, AVCOL_RANGE_MPEG, AVCOL_TRC_BT709, true, ToneMode::Off, false}},
      {"PQ mobius -> rgb24", {"", AV_PIX_FMT_YUV420P10LE, w, h, w, h, AV_PIX_FMT_RGB24, AVCOL_SPC_BT2020_NCL, AVCOL_RANGE_MPEG, AVCOL_TRC_SMPTE2084, true, ToneMode::Mobius, false}},
      {"rgb48 src -> rgb24 dither (quantiser only)", {"", AV_PIX_FMT_RGB48LE, w, h, w, h, AV_PIX_FMT_RGB24, AVCOL_SPC_BT709, AVCOL_RANGE_JPEG, AVCOL_TRC_BT709, true, ToneMode::Off, false}},
  };
  std::printf("4K 3840x2160, %d frames per measurement, ms per frame (dual = wall ms per left+right pair, both converters running at once)\n", iterations);
  std::printf("%-44s %-9s %7s %10s %10s\n", "case", "flags", "threads", "single", "dual");
  for (const BenchCase& bc : cases) {
    for (const int flags : {FLAGS_ACCURATE, FLAGS_FAST}) {
      if (bc.c.src_fmt == AV_PIX_FMT_RGB48LE && flags == FLAGS_FAST) {
        continue;
      }
      for (const int threads : thread_counts) {
        const double single = time_single(bc.c, flags, threads, iterations);
        const double dual = time_dual(bc.c, flags, threads, iterations);
        std::printf("%-44s %-9s %7d %10.2f %10.2f\n", bc.name, flags == FLAGS_FAST ? "bilinear" : "accurate", threads, single, dual);
        std::fflush(stdout);
      }
    }
  }
  return 0;
}

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "check";
  if (mode == "check") {
    return check();
  }
  if (mode == "bench") {
    std::vector<int> threads;
    int iterations = 20;
    for (int i = 2; i < argc; i++) {
      if (std::string(argv[i]) == "-n" && i + 1 < argc) {
        iterations = std::atoi(argv[++i]);
      } else {
        threads.push_back(std::atoi(argv[i]));
      }
    }
    if (threads.empty()) {
      threads = {1, 2, 4, 8, 16};
    }
    return bench(threads, iterations);
  }
  std::fprintf(stderr, "usage: %s check | bench [-n iterations] [threads...]\n", argv[0]);
  return 2;
}
