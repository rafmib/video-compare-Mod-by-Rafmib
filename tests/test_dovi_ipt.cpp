// Dolby Vision profile 5 -> PQ BT.2020 converter (src/dovi_ipt.cpp) against a float64 reference written from the definitions, on synthetic frames:
// planar and P010 layouts, polynomial and MMR curves, thread counts, frame properties.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include "dovi_ipt.h"
extern "C" {
#include <libavutil/mem.h>
}

static int failures = 0;

static void check(const bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) {
    failures++;
  }
}

using Frame = std::unique_ptr<AVFrame, void (*)(AVFrame*)>;

static Frame own(AVFrame* frame) {
  return Frame(frame, [](AVFrame* f) { av_frame_free(&f); });
}

static constexpr int W = 96;
static constexpr int H = 64;

// Flat 8x8 patches (so that chroma interpolation does not matter at their centre) covering the I, P, T codes.
static void patch(const int bx, const int by, int code[3]) {
  code[0] = 60 + (bx + by * (W / 8)) * 9;
  code[1] = 512 + ((bx * 37) % 101 - 50) * 2;
  code[2] = 512 + ((by * 53 + bx * 11) % 101 - 50) * 2;
}

static Frame make_frame(const AVPixelFormat format) {
  Frame frame = own(av_frame_alloc());
  frame->format = format;
  frame->width = W;
  frame->height = H;
  av_frame_get_buffer(frame.get(), 0);
  frame->pts = 1234;
  frame->color_range = AVCOL_RANGE_MPEG;  // as tagged by some services although the RPU works on full-range codes
  const bool p010 = format == AV_PIX_FMT_P010LE;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      int code[3];
      patch(x / 8, y / 8, code);
      uint16_t* luma = reinterpret_cast<uint16_t*>(frame->data[0] + y * frame->linesize[0]);
      luma[x] = static_cast<uint16_t>(p010 ? code[0] << 6 : code[0]);
      if (x % 2 == 0 && y % 2 == 0) {
        if (p010) {
          uint16_t* chroma = reinterpret_cast<uint16_t*>(frame->data[1] + y / 2 * frame->linesize[1]);
          chroma[x] = static_cast<uint16_t>(code[1] << 6);
          chroma[x + 1] = static_cast<uint16_t>(code[2] << 6);
        } else {
          for (int c = 1; c < 3; c++) {
            reinterpret_cast<uint16_t*>(frame->data[c] + y / 2 * frame->linesize[c])[x / 2] = static_cast<uint16_t>(code[c]);
          }
        }
      }
    }
  }
  return frame;
}

static void fill_metadata(AVDOVIMetadata* metadata, const bool with_mmr) {
  AVDOVIRpuDataHeader* header = av_dovi_get_header(metadata);
  header->coef_log2_denom = 23;
  header->bl_bit_depth = 10;
  AVDOVIDataMapping* mapping = av_dovi_get_mapping(metadata);
  const double one = 1 << 23;
  for (int c = 0; c < 3; c++) {
    AVDOVIReshapingCurve& curve = mapping->curves[c];
    curve.num_pivots = 3;
    curve.pivots[0] = 0;
    curve.pivots[1] = 400;
    curve.pivots[2] = 1023;
    for (int i = 0; i < 2; i++) {
      curve.mapping_idc[i] = AV_DOVI_MAPPING_POLYNOMIAL;
      curve.poly_order[i] = static_cast<uint8_t>(c == 0 ? 2 : 1);
      curve.poly_coef[i][0] = static_cast<int64_t>((c == 0 ? 0.01 : -0.05) * one);
      curve.poly_coef[i][1] = static_cast<int64_t>((c == 0 ? 0.9 + 0.02 * i : 1.1) * one);
      curve.poly_coef[i][2] = static_cast<int64_t>((c == 0 ? 0.05 : 0.7) * one);  // must be ignored for order 1
    }
    if (with_mmr && c > 0) {
      curve.mapping_idc[1] = AV_DOVI_MAPPING_MMR;
      curve.mmr_order[1] = static_cast<uint8_t>(c + 1);
      curve.mmr_constant[1] = static_cast<int64_t>(0.02 * one);
      for (int order = 0; order < 3; order++) {
        for (int k = 0; k < 7; k++) {
          curve.mmr_coef[1][order][k] = static_cast<int64_t>((k == c ? 0.85 : 0.01 * (k + 1)) / (1 + 8 * order) * one);
        }
      }
    }
  }
  AVDOVIColorMetadata* color = av_dovi_get_color(metadata);
  static const int nonlinear[9] = {8192, 799, 1681, 8192, -933, 1091, 8192, 267, -5545};
  for (int i = 0; i < 9; i++) {
    color->ycc_to_rgb_matrix[i] = av_make_q(nonlinear[i], 8192);
    color->rgb_to_lms_matrix[i] = av_make_q(i % 4 == 0 ? 17081 : -349, 16384);
  }
  color->ycc_to_rgb_offset[0] = av_make_q(0, 1 << 28);
  color->ycc_to_rgb_offset[1] = color->ycc_to_rgb_offset[2] = av_make_q(1 << 27, 1 << 28);
}

static void attach_metadata(AVFrame* frame, const bool with_mmr) {
  size_t size = 0;
  AVDOVIMetadata* metadata = av_dovi_metadata_alloc(&size);
  fill_metadata(metadata, with_mmr);
  AVFrameSideData* side_data = av_frame_new_side_data(frame, AV_FRAME_DATA_DOVI_METADATA, size);
  std::memcpy(side_data->data, metadata, size);
  av_free(metadata);
}

static void invert(const double a[9], double o[9]) {
  const double det = a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]);
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      const int r1 = (c + 1) % 3, r2 = (c + 2) % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3;
      o[r * 3 + c] = (a[r1 * 3 + c1] * a[r2 * 3 + c2] - a[r1 * 3 + c2] * a[r2 * 3 + c1]) / det;
    }
  }
}

// Linear LMS -> BT.2020 RGB: inverse of (Hunt-Pointer-Estevez XYZ -> LMS normalised to D65) x (BT.2020 RGB -> XYZ).
static void lms_to_bt2020(double out[9]) {
  static const double hpe[9] = {0.40024, 0.70760, -0.08081, -0.22630, 1.16532, 0.04570, 0.0, 0.0, 0.91822};
  static const double rgb_to_xyz[9] = {0.636958, 0.144617, 0.168881, 0.262700, 0.677998, 0.059302, 0.0, 0.028073, 1.060985};
  double product[9];
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      product[r * 3 + c] = hpe[r * 3] * rgb_to_xyz[c] + hpe[r * 3 + 1] * rgb_to_xyz[3 + c] + hpe[r * 3 + 2] * rgb_to_xyz[6 + c];
    }
  }
  invert(product, out);
}

// Reference Y'CbCr (16-bit limited range) of one patch.
static void reference(const int code[3], const AVDOVIMetadata* metadata, double out[3]) {
  double s[3], v[3], lms[3], rgb[3];
  for (int c = 0; c < 3; c++) {
    s[c] = code[c] / 1023.0;
  }
  const double one = 1 << 23;
  for (int c = 0; c < 3; c++) {
    v[c] = s[c];
    if (metadata != nullptr) {
      const AVDOVIReshapingCurve& curve = av_dovi_get_mapping(metadata)->curves[c];
      const int i = code[c] >= curve.pivots[1] ? 1 : 0;
      if (curve.mapping_idc[i] == AV_DOVI_MAPPING_MMR) {
        const double terms[7] = {s[0], s[1], s[2], s[0] * s[1], s[0] * s[2], s[1] * s[2], s[0] * s[1] * s[2]};
        v[c] = curve.mmr_constant[i] / one;
        for (int order = 0; order < curve.mmr_order[i]; order++) {
          for (int k = 0; k < 7; k++) {
            v[c] += curve.mmr_coef[i][order][k] / one * std::pow(terms[k], order + 1);
          }
        }
      } else {
        v[c] = curve.poly_coef[i][0] / one + curve.poly_coef[i][1] / one * s[c] + (curve.poly_order[i] == 2 ? curve.poly_coef[i][2] / one * s[c] * s[c] : 0.0);
      }
      v[c] = std::min(std::max(v[c], 0.0), 1.0);
    }
  }
  static const double nonlinear[9] = {8192, 799, 1681, 8192, -933, 1091, 8192, 267, -5545};
  double to_rgb[9];
  lms_to_bt2020(to_rgb);
  double linear[3];
  for (int r = 0; r < 3; r++) {
    linear[r] = tone_math::pq_eotf((nonlinear[r * 3] * v[0] + nonlinear[r * 3 + 1] * (v[1] - 0.5) + nonlinear[r * 3 + 2] * (v[2] - 0.5)) / 8192.0);
  }
  for (int r = 0; r < 3; r++) {
    lms[r] = 0.0;
    for (int c = 0; c < 3; c++) {
      lms[r] += (r == c ? 17081.0 : -349.0) / 16384.0 * linear[c];
    }
  }
  for (int r = 0; r < 3; r++) {
    rgb[r] = std::min(1.0, tone_math::pq_inv_eotf(to_rgb[r * 3] * lms[0] + to_rgb[r * 3 + 1] * lms[1] + to_rgb[r * 3 + 2] * lms[2]));
  }
  const double y = 0.2627 * rgb[0] + 0.6780 * rgb[1] + 0.0593 * rgb[2];
  out[0] = 256.0 * (16.0 + 219.0 * y);
  out[1] = 256.0 * (128.0 + 224.0 * (rgb[2] - y) / 1.8814);
  out[2] = 256.0 * (128.0 + 224.0 * (rgb[0] - y) / 1.4746);
}

// Largest error at the patch centres, in 10-bit codes.
static double max_error(const AVFrame* converted, const AVDOVIMetadata* metadata) {
  double worst = 0.0;
  for (int by = 0; by < H / 8; by++) {
    for (int bx = 0; bx < W / 8; bx++) {
      int code[3];
      patch(bx, by, code);
      double want[3];
      reference(code, metadata, want);
      for (int c = 0; c < 3; c++) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(converted->data[c] + (by * 8 + 4) * converted->linesize[c]);
        worst = std::max(worst, std::fabs(row[bx * 8 + 4] - want[c]) / 64.0);
      }
    }
  }
  return worst;
}

static bool same_pixels(const AVFrame* a, const AVFrame* b) {
  for (int c = 0; c < 3; c++) {
    for (int y = 0; y < H; y++) {
      if (std::memcmp(a->data[c] + y * a->linesize[c], b->data[c] + y * b->linesize[c], W * 2) != 0) {
        return false;
      }
    }
  }
  return true;
}

int main() {
  check(DoviIptConverter::supports(AV_PIX_FMT_YUV420P10LE) && DoviIptConverter::supports(AV_PIX_FMT_P010LE), "yuv420p10le and p010le are supported");
  check(!DoviIptConverter::supports(AV_PIX_FMT_RGB24) && !DoviIptConverter::supports(AV_PIX_FMT_D3D11) && !DoviIptConverter::supports(AV_PIX_FMT_YUYV422) && !DoviIptConverter::supports(AV_PIX_FMT_NONE), "RGB, hardware and packed formats are refused");

  for (const bool with_mmr : {false, true}) {
    AVDOVIMetadata* metadata = av_dovi_metadata_alloc(nullptr);
    fill_metadata(metadata, with_mmr);
    Frame planar = make_frame(AV_PIX_FMT_YUV420P10LE);
    attach_metadata(planar.get(), with_mmr);
    Frame p010 = make_frame(AV_PIX_FMT_P010LE);
    attach_metadata(p010.get(), with_mmr);

    DoviIptConverter single(1);
    DoviIptConverter threaded(8);
    Frame a = own(single.convert(planar.get()));
    Frame b = own(threaded.convert(planar.get()));
    Frame c = own(threaded.convert(p010.get()));
    const double error = max_error(a.get(), metadata);
    std::printf("     max error %.3f of a 10-bit code (%s curves)\n", error, with_mmr ? "polynomial and MMR" : "polynomial");
    check(error < 0.25, "matches the float64 reference");
    check(same_pixels(a.get(), b.get()), "1 and 8 threads give the same picture");
    check(same_pixels(a.get(), c.get()), "yuv420p10le and p010le give the same picture");
    check(a->format == DoviIptConverter::OUTPUT_FORMAT && a->color_trc == AVCOL_TRC_SMPTE2084 && a->color_primaries == AVCOL_PRI_BT2020 && a->colorspace == AVCOL_SPC_BT2020_NCL && a->color_range == AVCOL_RANGE_MPEG && a->pts == 1234, "PQ BT.2020 tags, source timestamp");
    check(av_frame_get_side_data(a.get(), AV_FRAME_DATA_DOVI_METADATA) == nullptr && av_frame_get_side_data(planar.get(), AV_FRAME_DATA_DOVI_METADATA) != nullptr, "RPU removed from the output only");

    Frame bare = make_frame(AV_PIX_FMT_YUV420P10LE);
    Frame d = own(single.convert(bare.get()));
    check(same_pixels(a.get(), d.get()), "a frame without an RPU uses the previous one");
    av_free(metadata);
  }

  Frame bare = make_frame(AV_PIX_FMT_YUV420P10LE);
  DoviIptConverter fresh(1);
  Frame e = own(fresh.convert(bare.get()));
  check(max_error(e.get(), nullptr) < 0.25, "without any RPU the standard profile 5 matrices are used");

  std::printf("%s\n", failures == 0 ? "ALL DOLBY VISION PROFILE 5 TESTS PASSED" : "FAILED");
  return failures == 0 ? 0 : 1;
}
