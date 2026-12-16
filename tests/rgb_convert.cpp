// Conversion tool for the RGB accuracy tests (tests/run_rgb_accuracy_tests.sh, tests/rgb_accuracy_tests.py).
// Reads one planar YUV frame (planes tightly packed, little-endian samples) and converts it either with a bare swscale context
// (the flag sets of determine_sws_flags) or through FormatConverter, and writes the raw result.
//
// usage: rgb_convert <in.yuv> <pix_fmt> <width> <height> <matrix> <range tv|pc> <mode> <out.raw> [bench_iterations]
//   mode: sws-accurate | sws-bilinear   bare sws, yuv -> rgb48le (what the converter did before the accuracy fix)
//         sws-rgb24                      bare sws straight to rgb24 (the old --no-dither path), accurate flags
//         conv-rgb48                     FormatConverter, dest rgb48le (10-bit display mode), accurate flags
//         conv-rgb48-fast                same with the fast-input-alignment flags (SWS_BILINEAR)
//         conv-rgb24-dither | conv-rgb24-nodither   FormatConverter, dest rgb24
//   matrix: bt709 | smpte170m | bt2020nc | bt470bg | unknown
// With bench_iterations > 0 the conversion is repeated and the mean time per frame is printed (ms).
#include <chrono>
#include <functional>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "format_converter.h"
extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

static AVColorSpace parse_matrix(const std::string& m) {
  if (m == "bt709") return AVCOL_SPC_BT709;
  if (m == "smpte170m") return AVCOL_SPC_SMPTE170M;
  if (m == "bt470bg") return AVCOL_SPC_BT470BG;
  if (m == "bt2020nc") return AVCOL_SPC_BT2020_NCL;
  return AVCOL_SPC_UNSPECIFIED;
}

int main(int argc, char** argv) {
  if (argc < 9) {
    std::fprintf(stderr, "usage: %s <in.yuv> <pix_fmt> <w> <h> <matrix> <tv|pc> <mode> <out.raw> [bench_iterations]\n", argv[0]);
    return 2;
  }
  const AVPixelFormat fmt = av_get_pix_fmt(argv[2]);
  const int w = std::atoi(argv[3]);
  const int h = std::atoi(argv[4]);
  const AVColorSpace matrix = parse_matrix(argv[5]);
  const AVColorRange range = std::string(argv[6]) == "pc" ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
  const std::string mode = argv[7];
  const int bench = argc > 9 ? std::atoi(argv[9]) : 0;
  if (fmt == AV_PIX_FMT_NONE) {
    std::fprintf(stderr, "bad pix_fmt\n");
    return 2;
  }

  AVFrame* src = av_frame_alloc();
  src->format = fmt;
  src->width = w;
  src->height = h;
  src->colorspace = matrix;
  src->color_range = range;
  src->pts = 0;
  av_frame_get_buffer(src, 64);
  FILE* in = std::fopen(argv[1], "rb");
  if (in == nullptr) return 2;
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(fmt);
  for (int p = 0; p < av_pix_fmt_count_planes(fmt); p++) {
    const size_t row = static_cast<size_t>(av_image_get_linesize(fmt, w, p));
    const int ph = p ? AV_CEIL_RSHIFT(h, desc->log2_chroma_h) : h;
    for (int y = 0; y < ph; y++) {
      if (std::fread(src->data[p] + static_cast<size_t>(y) * src->linesize[p], 1, row, in) != row) {
        std::fprintf(stderr, "short read\n");
        return 2;
      }
    }
  }
  std::fclose(in);

  const bool rgb24 = mode.rfind("conv-rgb24", 0) == 0 || mode == "sws-rgb24";
  const AVPixelFormat dst_fmt = rgb24 ? AV_PIX_FMT_RGB24 : AV_PIX_FMT_RGB48LE;
  AVFrame* dst = av_frame_alloc();
  dst->format = dst_fmt;
  dst->width = w;
  dst->height = h;
  av_frame_get_buffer(dst, 64);

  std::function<void()> run;
  std::unique_ptr<FormatConverter> conv;
  SwsContext* sws = nullptr;
  if (mode.rfind("sws-", 0) == 0) {
    const int flags = mode == "sws-bilinear" ? SWS_BILINEAR : (SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND);
    sws = sws_getContext(w, h, fmt, w, h, dst_fmt, flags, nullptr, nullptr, nullptr);
    const int cs = matrix == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : (matrix == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020 : (matrix == AVCOL_SPC_SMPTE170M ? SWS_CS_SMPTE170M : (matrix == AVCOL_SPC_BT470BG ? SWS_CS_ITU601 : SWS_CS_ITU709)));
    const int* coeffs = sws_getCoefficients(cs);
    const char* env_c = std::getenv("SWS_CONTRAST");
    const char* env_b = std::getenv("SWS_BRIGHTNESS");
    const char* env_s = std::getenv("SWS_SATURATION");
    sws_setColorspaceDetails(sws, coeffs, range == AVCOL_RANGE_JPEG, coeffs, range == AVCOL_RANGE_JPEG, env_b ? std::atoi(env_b) : 0, env_c ? std::atoi(env_c) : (1 << 16), env_s ? std::atoi(env_s) : (1 << 16));
    run = [&]() { sws_scale(sws, src->data, src->linesize, 0, h, dst->data, dst->linesize); };
  } else {
    const bool fast = mode == "conv-rgb48-fast";
    const int flags = fast ? SWS_BILINEAR : (SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND);
    const bool dither = mode != "conv-rgb24-nodither";
    conv = std::make_unique<FormatConverter>(w, h, w, h, fmt, dst_fmt, matrix, range, ConversionFit::Stretch, NONE, flags, dither, nullptr);
    run = [&]() { (*conv)(src, dst); };
  }
  run();

  FILE* out = std::fopen(argv[8], "wb");
  const int row_bytes = w * (rgb24 ? 3 : 6);
  for (int y = 0; y < h; y++) std::fwrite(dst->data[0] + static_cast<size_t>(y) * dst->linesize[0], 1, row_bytes, out);
  std::fclose(out);

  if (bench > 0) {
    for (int i = 0; i < 3; i++) run();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < bench; i++) run();
    const auto t1 = std::chrono::steady_clock::now();
    std::printf("bench %s %s %dx%d: %.3f ms/frame\n", mode.c_str(), argv[2], w, h, std::chrono::duration<double, std::milli>(t1 - t0).count() / bench);
  }
  return 0;
}
