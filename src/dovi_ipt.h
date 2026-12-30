// Dolby Vision profile 5 -> HDR10-like PQ BT.2020 Y'CbCr, on the CPU.
//
// Profile 5 pictures are IPT-PQ-c2, not Y'CbCr: shown without their RPU (the per-frame Dolby Vision metadata) they are purple and green.
// This applies the RPU's reshaping curves and colour matrices, and nothing else: no tone mapping, no trims, no L1/L2/L8 metadata. The
// output is a plain PQ BT.2020 signal that the filters and the shared display transform (tone_map.h) handle like any HDR10 picture.
// It needs neither libplacebo nor Vulkan, so the picture is the same with every FFmpeg build and on every system.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include "tone_map.h"
#include "yuv_rows.h"
extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/frame.h>
}

class RowWorkers;

class DoviIptConverter {
 public:
  // threads: 0 = automatic (half of the logical cores; VIDEO_COMPARE_SWS_THREADS overrides it)
  explicit DoviIptConverter(int threads = 0);
  ~DoviIptConverter();

  // Little-endian planar or semi-planar Y'CbCr layouts, 8 to 16 bits (yuv420p10le, and p010le from the hardware decoders).
  static bool supports(const AVPixelFormat format) { return YuvRowReader::supports(format); }

  static constexpr AVPixelFormat OUTPUT_FORMAT = AV_PIX_FMT_YUV444P16LE;

  // Returns a new YUV444P16LE frame (PQ, BT.2020 non-constant luminance, limited range) with the properties of src, without its Dolby Vision side data.
  // A frame without an RPU uses the one of the previous frame, or the standard profile 5 matrices when there was none yet.
  // Throws ffmpeg::Error when out of memory; src must have a supported format.
  AVFrame* convert(const AVFrame* src);

 private:
  struct Curve {
    int pieces{1};
    float pivots[AV_DOVI_MAX_PIECES + 1];  // 0..1
    bool any_mmr{false};
    bool mmr[AV_DOVI_MAX_PIECES];
    float constant[AV_DOVI_MAX_PIECES];
    float coef[AV_DOVI_MAX_PIECES][3][7];  // per order: Y, C1, C2, Y*C1, Y*C2, C1*C2, Y*C1*C2, each to the power of the order; unused orders are 0
    std::vector<float> lut;                // LUT_SIZE + 1 entries over 0..1 (the polynomial pieces)
  };

  void set_default_metadata();
  void load_metadata(const AVDOVIMetadata* metadata);
  static float mmr(const Curve& curve, const float signal[3], int component, float value);
  void convert_rows(const AVFrame* src, AVFrame* dst, int row_begin, int row_end) const;

  Curve curves_[3];
  float nonlinear_[9];  // I, P, T -> non-linear L'M'S'
  float offset_[3];
  float linear_[9];  // linear LMS -> linear BT.2020 RGB

  std::vector<float> eotf_;  // PQ code (16 bits) -> 0..1 (1.0 = 10000 nits)
  LogLut oetf_;              // 0..1 -> PQ 0..1

  int threads_;
  std::unique_ptr<RowWorkers> workers_;
  AVBufferPool* pool_{};
  size_t pool_bytes_{0};
};
