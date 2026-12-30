#include "dovi_ipt.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>
#include "ffmpeg.h"
#include "row_workers.h"
#include "yuv_rows.h"
extern "C" {
#include <libavutil/rational.h>
}

// Curve tables: 16 steps per 10-bit code, so 10-bit luma is exact and interpolated chroma is rounded to 1/16 of a code.
static constexpr int LUT_SIZE = 1023 * 16;
static constexpr int BLOCK = LogLut::MAX_BLOCK;

// Linear LMS (Hunt-Pointer-Estevez normalised to D65, without crosstalk) -> linear BT.2020 RGB. tests/test_dovi_ipt.cpp derives it again.
static constexpr double LMS_TO_BT2020[9] = {3.06441879, -2.16597676, 0.10155818, -0.65612108, 1.78554118, -0.12943749, 0.01736321, -0.04725154, 1.03004253};

static constexpr float KR2020 = 0.2627F;
static constexpr float KB2020 = 0.0593F;
static constexpr float KG2020 = 1.0F - KR2020 - KB2020;

// Matrices of the usual profile 5 RPU, used until the first RPU is seen.
static constexpr double DEFAULT_NONLINEAR[9] = {1.0, 799.0 / 8192, 1681.0 / 8192, 1.0, -933.0 / 8192, 1091.0 / 8192, 1.0, 267.0 / 8192, -5545.0 / 8192};
static constexpr double DEFAULT_LINEAR[9] = {17081.0 / 16384, -349.0 / 16384, -349.0 / 16384, -349.0 / 16384, 17081.0 / 16384, -349.0 / 16384, -349.0 / 16384, -349.0 / 16384, 17081.0 / 16384};

static inline float clamp01(const float v) {
  return v < 0.0F ? 0.0F : (v > 1.0F ? 1.0F : v);
}

static void multiply3(const double a[9], const double b[9], float out[9]) {
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      out[r * 3 + c] = static_cast<float>(a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c]);
    }
  }
}

static int resolve_threads(const int requested) {
  static constexpr int MAX_THREADS = 64;
  if (requested > 0) {
    return std::min(requested, MAX_THREADS);
  }
  if (const char* env = std::getenv("VIDEO_COMPARE_SWS_THREADS")) {
    const int value = std::atoi(env);
    if (value > 0) {
      return std::min(value, MAX_THREADS);
    }
  }
  return std::min(MAX_THREADS, std::max(2, static_cast<int>(std::thread::hardware_concurrency()) / 2));
}

// ---------------------------------------------------------------- converter

DoviIptConverter::DoviIptConverter(const int threads) : threads_(resolve_threads(threads)) {
  eotf_.resize(65536);
  for (int c = 0; c < 65536; c++) {
    eotf_[c] = static_cast<float>(tone_math::pq_eotf(c / 65535.0));
  }
  oetf_.build([](const double y) { return tone_math::pq_inv_eotf(y); }, -30, 0, true);
  set_default_metadata();
}

DoviIptConverter::~DoviIptConverter() {
  av_buffer_pool_uninit(&pool_);  // buffers still in use keep the pool alive until they are released
}

void DoviIptConverter::set_default_metadata() {
  for (Curve& curve : curves_) {
    curve.pieces = 1;
    curve.pivots[0] = 0.0F;
    curve.pivots[1] = 1.0F;
    curve.any_mmr = false;
    curve.mmr[0] = false;
    curve.lut.resize(LUT_SIZE + 1);
    for (int i = 0; i <= LUT_SIZE; i++) {
      curve.lut[i] = static_cast<float>(i) / LUT_SIZE;
    }
  }
  for (int i = 0; i < 9; i++) {
    nonlinear_[i] = static_cast<float>(DEFAULT_NONLINEAR[i]);
  }
  offset_[0] = 0.0F;
  offset_[1] = offset_[2] = 0.5F;
  multiply3(LMS_TO_BT2020, DEFAULT_LINEAR, linear_);
}

void DoviIptConverter::load_metadata(const AVDOVIMetadata* metadata) {
  const AVDOVIRpuDataHeader* header = av_dovi_get_header(metadata);
  const AVDOVIDataMapping* mapping = av_dovi_get_mapping(metadata);
  const AVDOVIColorMetadata* color = av_dovi_get_color(metadata);

  const double coef_scale = std::ldexp(1.0, -static_cast<int>(header->coef_log2_denom));
  const double pivot_scale = 1.0 / static_cast<double>((1 << header->bl_bit_depth) - 1);

  for (int c = 0; c < 3; c++) {
    const AVDOVIReshapingCurve& in = mapping->curves[c];
    Curve& curve = curves_[c];
    if (in.num_pivots < 2 || in.num_pivots > AV_DOVI_MAX_PIECES + 1) {
      continue;  // broken RPU: keep the curve of the previous frame
    }

    curve.pieces = in.num_pivots - 1;
    curve.any_mmr = false;
    for (int i = 0; i <= curve.pieces; i++) {
      curve.pivots[i] = static_cast<float>(in.pivots[i] * pivot_scale);
    }

    double poly[AV_DOVI_MAX_PIECES][3] = {};
    for (int i = 0; i < curve.pieces; i++) {
      curve.mmr[i] = in.mapping_idc[i] == AV_DOVI_MAPPING_MMR;
      if (curve.mmr[i]) {
        curve.any_mmr = true;
        curve.constant[i] = static_cast<float>(in.mmr_constant[i] * coef_scale);
        for (int order = 0; order < 3; order++) {
          for (int k = 0; k < 7; k++) {
            curve.coef[i][order][k] = order < in.mmr_order[i] ? static_cast<float>(in.mmr_coef[i][order][k] * coef_scale) : 0.0F;
          }
        }
      } else {
        for (int k = 0; k < 3; k++) {
          poly[i][k] = k <= in.poly_order[i] ? in.poly_coef[i][k] * coef_scale : 0.0;
        }
      }
    }

    const double lo = in.pivots[0] * pivot_scale;
    const double hi = in.pivots[curve.pieces] * pivot_scale;
    int piece = 0;
    for (int i = 0; i <= LUT_SIZE; i++) {
      const double x = std::min(std::max(static_cast<double>(i) / LUT_SIZE, lo), hi);
      while (piece < curve.pieces - 1 && x >= in.pivots[piece + 1] * pivot_scale) {
        piece++;
      }
      curve.lut[i] = clamp01(static_cast<float>(poly[piece][0] + x * (poly[piece][1] + x * poly[piece][2])));
    }
  }

  double rgb_to_lms[9];
  bool valid = true;
  for (int i = 0; i < 9; i++) {
    valid = valid && color->ycc_to_rgb_matrix[i].den != 0 && color->rgb_to_lms_matrix[i].den != 0;
  }
  for (int i = 0; i < 3; i++) {
    valid = valid && color->ycc_to_rgb_offset[i].den != 0;
  }
  if (!valid) {
    return;
  }
  for (int i = 0; i < 9; i++) {
    nonlinear_[i] = static_cast<float>(av_q2d(color->ycc_to_rgb_matrix[i]));
    rgb_to_lms[i] = av_q2d(color->rgb_to_lms_matrix[i]);
  }
  for (int i = 0; i < 3; i++) {
    offset_[i] = static_cast<float>(av_q2d(color->ycc_to_rgb_offset[i]));
  }
  multiply3(LMS_TO_BT2020, rgb_to_lms, linear_);
}

// Multivariate multiple regression: a polynomial of the three components, for the pieces that use it; value is the result of the polynomial pieces.
float DoviIptConverter::mmr(const Curve& curve, const float signal[3], const int component, const float value) {
  const float x = signal[component];
  int piece = 0;
  while (piece < curve.pieces - 1 && x >= curve.pivots[piece + 1]) {
    piece++;
  }
  if (!curve.mmr[piece]) {
    return value;
  }
  const float terms[7] = {signal[0], signal[1], signal[2], signal[0] * signal[1], signal[0] * signal[2], signal[1] * signal[2], signal[0] * signal[1] * signal[2]};
  float sum = curve.constant[piece];
  for (int k = 0; k < 7; k++) {
    const float t = terms[k];
    sum += t * (curve.coef[piece][0][k] + t * (curve.coef[piece][1][k] + t * curve.coef[piece][2][k]));
  }
  return clamp01(sum);
}

void DoviIptConverter::convert_rows(const AVFrame* src, AVFrame* dst, const int row_begin, const int row_end) const {
  const int width = src->width;

  // Untagged 4:2:0 is left-sited, like everywhere else in video.
  const AVChromaLocation location = src->chroma_location;
  const bool centred_x = location == AVCHROMA_LOC_CENTER || location == AVCHROMA_LOC_TOP || location == AVCHROMA_LOC_BOTTOM;
  const bool centred_y = location != AVCHROMA_LOC_TOPLEFT && location != AVCHROMA_LOC_TOP;

  YuvRowReader reader(src, centred_x, centred_y);
  std::vector<float> luma(width);
  std::vector<float> full[2] = {std::vector<float>(width), std::vector<float>(width)};

  for (int y = row_begin; y < row_end; y++) {
    reader.read(y, luma.data(), full[0].data(), full[1].data());

    const float* lut0 = curves_[0].lut.data();
    const float* lut1 = curves_[1].lut.data();
    const float* lut2 = curves_[2].lut.data();
    const float* eotf = eotf_.data();
    const bool any_mmr = curves_[0].any_mmr || curves_[1].any_mmr || curves_[2].any_mmr;
    uint16_t* out_y = reinterpret_cast<uint16_t*>(dst->data[0] + static_cast<ptrdiff_t>(y) * dst->linesize[0]);
    uint16_t* out_cb = reinterpret_cast<uint16_t*>(dst->data[1] + static_cast<ptrdiff_t>(y) * dst->linesize[1]);
    uint16_t* out_cr = reinterpret_cast<uint16_t*>(dst->data[2] + static_cast<ptrdiff_t>(y) * dst->linesize[2]);

    // Blocks of BLOCK pixels, one short pass per step: the arithmetic passes are vectorised, the table look-ups are not.
    for (int x0 = 0; x0 < width; x0 += BLOCK) {
      const int n = std::min(BLOCK, width - x0);
      const float* s0 = luma.data() + x0;
      float* s1 = full[0].data() + x0;
      float* s2 = full[1].data() + x0;
      float v[3][BLOCK];
      int32_t index[3][BLOCK];

      for (int x = 0; x < n; x++) {
        s1[x] = clamp01(s1[x]);
        s2[x] = clamp01(s2[x]);
        index[0][x] = static_cast<int32_t>(s0[x] * LUT_SIZE + 0.5F);
        index[1][x] = static_cast<int32_t>(s1[x] * LUT_SIZE + 0.5F);
        index[2][x] = static_cast<int32_t>(s2[x] * LUT_SIZE + 0.5F);
      }
      for (int x = 0; x < n; x++) {
        v[0][x] = lut0[index[0][x]];
        v[1][x] = lut1[index[1][x]];
        v[2][x] = lut2[index[2][x]];
      }
      if (any_mmr) {
        for (int c = 0; c < 3; c++) {
          for (int x = 0; curves_[c].any_mmr && x < n; x++) {
            const float signal[3] = {s0[x], s1[x], s2[x]};
            v[c][x] = mmr(curves_[c], signal, c, v[c][x]);
          }
        }
      }

      for (int x = 0; x < n; x++) {
        const float i = v[0][x] - offset_[0];
        const float p = v[1][x] - offset_[1];
        const float t = v[2][x] - offset_[2];
        index[0][x] = static_cast<int32_t>(clamp01(nonlinear_[0] * i + nonlinear_[1] * p + nonlinear_[2] * t) * 65535.0F + 0.5F);
        index[1][x] = static_cast<int32_t>(clamp01(nonlinear_[3] * i + nonlinear_[4] * p + nonlinear_[5] * t) * 65535.0F + 0.5F);
        index[2][x] = static_cast<int32_t>(clamp01(nonlinear_[6] * i + nonlinear_[7] * p + nonlinear_[8] * t) * 65535.0F + 0.5F);
      }
      for (int x = 0; x < n; x++) {
        v[0][x] = eotf[index[0][x]];
        v[1][x] = eotf[index[1][x]];
        v[2][x] = eotf[index[2][x]];
      }
      for (int x = 0; x < n; x++) {
        const float l = v[0][x];
        const float m = v[1][x];
        const float s = v[2][x];
        v[0][x] = linear_[0] * l + linear_[1] * m + linear_[2] * s;
        v[1][x] = linear_[3] * l + linear_[4] * m + linear_[5] * s;
        v[2][x] = linear_[6] * l + linear_[7] * m + linear_[8] * s;
      }
      for (int c = 0; c < 3; c++) {
        oetf_.apply(v[c], v[c], n);
        for (int x = 0; x < n; x++) {
          v[c][x] = clamp01(v[c][x]);
        }
      }

      // BT.2020 non-constant luminance, 16-bit limited range
      uint16_t* line_y = out_y + x0;
      uint16_t* line_cb = out_cb + x0;
      uint16_t* line_cr = out_cr + x0;
      for (int x = 0; x < n; x++) {
        const float luminance = KR2020 * v[0][x] + KG2020 * v[1][x] + KB2020 * v[2][x];
        line_y[x] = static_cast<uint16_t>(static_cast<int32_t>(4096.0F + 56064.0F * luminance + 0.5F));
        line_cb[x] = static_cast<uint16_t>(static_cast<int32_t>(32768.0F + (v[2][x] - luminance) * (57344.0F / (2.0F * (1.0F - KB2020))) + 0.5F));
        line_cr[x] = static_cast<uint16_t>(static_cast<int32_t>(32768.0F + (v[0][x] - luminance) * (57344.0F / (2.0F * (1.0F - KR2020))) + 0.5F));
      }
    }
  }
}

AVFrame* DoviIptConverter::convert(const AVFrame* src) {
  const AVFrameSideData* side_data = av_frame_get_side_data(src, AV_FRAME_DATA_DOVI_METADATA);
  if (side_data != nullptr) {
    load_metadata(reinterpret_cast<const AVDOVIMetadata*>(side_data->data));
  }

  AVFrame* dst = av_frame_alloc();
  if (dst == nullptr || av_frame_copy_props(dst, src) < 0) {
    av_frame_free(&dst);
    throw ffmpeg::Error{"Dolby Vision converter could not allocate a frame"};
  }

  // The extra bytes let vectorised filters read past the last row.
  const int linesize = (src->width * 2 + 63) & ~63;
  const size_t plane_bytes = static_cast<size_t>(linesize) * static_cast<size_t>(src->height);
  const size_t bytes = 3 * plane_bytes + 128;
  if (pool_ == nullptr || pool_bytes_ != bytes) {
    av_buffer_pool_uninit(&pool_);
    pool_ = av_buffer_pool_init(bytes, nullptr);
    pool_bytes_ = bytes;
  }
  dst->buf[0] = pool_ != nullptr ? av_buffer_pool_get(pool_) : nullptr;
  if (dst->buf[0] == nullptr) {
    av_frame_free(&dst);
    throw ffmpeg::Error{"Dolby Vision converter could not allocate a picture"};
  }
  dst->data[0] = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(dst->buf[0]->data) + 63) & ~static_cast<uintptr_t>(63));
  dst->data[1] = dst->data[0] + plane_bytes;
  dst->data[2] = dst->data[1] + plane_bytes;
  dst->linesize[0] = dst->linesize[1] = dst->linesize[2] = linesize;
  dst->format = OUTPUT_FORMAT;
  dst->width = src->width;
  dst->height = src->height;
  dst->colorspace = AVCOL_SPC_BT2020_NCL;
  dst->color_range = AVCOL_RANGE_MPEG;
  dst->color_primaries = AVCOL_PRI_BT2020;
  dst->color_trc = AVCOL_TRC_SMPTE2084;
  dst->chroma_location = AVCHROMA_LOC_UNSPECIFIED;
  // applied: nothing downstream may apply it a second time
  av_frame_remove_side_data(dst, AV_FRAME_DATA_DOVI_METADATA);
  av_frame_remove_side_data(dst, AV_FRAME_DATA_DOVI_RPU_BUFFER);

  if (threads_ > 1 && src->height >= 2 * threads_) {
    if (workers_ == nullptr) {
      workers_ = std::make_unique<RowWorkers>(threads_);
    }
    workers_->run_dynamic(src->height, [&](const int begin, const int end) { convert_rows(src, dst, begin, end); }, dynamic_block_rows(src->height, threads_));
  } else {
    convert_rows(src, dst, 0, src->height);
  }
  return dst;
}
