// One shared, static HDR -> SDR display transform.
//
// The same ToneMapState instance is handed to the format converter (and filterer) of every side, so the mode, exposure and
// peak are common to all inputs. The transform never reads per-file HDR side data (MaxCLL, mastering display, HDR10+, DV RPU)
// and never adapts to the picture: identical pixels give identical output on every side.
#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
extern "C" {
#include <libavutil/pixfmt.h>
}

enum class ToneMode { Off, Mobius, Bt2390 };

constexpr double TONE_EXPOSURE_MIN_EV = -3.0;
constexpr double TONE_EXPOSURE_MAX_EV = 3.0;
constexpr double TONE_EXPOSURE_STEP_EV = 0.5;
constexpr double TONE_DEFAULT_PEAK_NITS = 1000.0;
constexpr double TONE_REFERENCE_WHITE_NITS = 203.0;  // BT.2408 HDR reference white -> SDR 1.0 (BT.2390 profile)
constexpr double TONE_HLG_NOMINAL_PEAK_NITS = 1000.0;

struct ToneSettings {
  ToneMode mode{ToneMode::Mobius};
  double exposure_ev{0.0};
  double peak_nits{TONE_DEFAULT_PEAK_NITS};  // BT.2390 source peak, shared by all sides
  bool preview_look{false};               // off by default (lifts blacks); brightness/contrast/gamma/saturation tweak of the Mobius mode
};

bool operator==(const ToneSettings& a, const ToneSettings& b);
inline bool operator!=(const ToneSettings& a, const ToneSettings& b) {
  return !(a == b);
}

// Thread-safe shared settings with a generation counter that converters poll to rebuild their tables.
class ToneMapState {
 public:
  ToneMapState() = default;
  explicit ToneMapState(const ToneSettings& settings) : settings_(settings) {}

  ToneSettings get() const;
  // Returns true when the settings changed (the generation is bumped).
  bool set(const ToneSettings& settings);
  uint64_t generation() const { return generation_.load(std::memory_order_acquire); }

 private:
  mutable std::mutex mutex_;
  ToneSettings settings_{};
  std::atomic<uint64_t> generation_{1};
};

enum class HdrTransfer { None, PQ, HLG };

HdrTransfer hdr_transfer_from_trc(AVColorTransferCharacteristic trc);

// off | mobius | bt2390; auto and on are silent aliases of mobius. Returns false on unknown values.
bool parse_tone_mode(const std::string& value, ToneMode* mode);
const char* tone_mode_cli_name(ToneMode mode);  // off / mobius / bt2390
const char* tone_mode_label(ToneMode mode);     // Raw HDR / SDR Mobius / SDR BT.2390
ToneMode cycle_tone_mode(ToneMode mode, int delta);
double clamp_exposure_ev(double ev);

// Function sampled on a log-spaced grid indexed by the float's bit pattern (exponent + top 10 mantissa bits), linearly
// interpolated. Relative step 2^-10, so smooth power-like functions are reproduced to ~1e-7 relative.
class LogLut {
 public:
  // f is sampled on [2^min_exp, 2^max_exp]; below the range the value is f(lo) * x / lo when zero_at_zero, else f(lo).
  template <typename F>
  void build(F f, int min_exp, int max_exp, bool zero_at_zero);

  inline float operator()(float x) const;
  // Same values for n <= MAX_BLOCK numbers (in place allowed), with the arithmetic in loops the compiler vectorises.
  static constexpr int MAX_BLOCK = 128;
  inline void apply(const float* in, float* out, int n) const;

 private:
  std::vector<float> table_;
  float lo_{0.0F};
  float hi_{0.0F};
  float f_lo_{0.0F};
  float f_hi_{0.0F};
  uint32_t base_bits_{0};
  bool zero_at_zero_{true};
};

// Output kinds of ToneMapper::map_rows.
enum class ToneOutput {
  Rgb24Dither,  // packed RGB24 through the static blue-noise dither of dither.h
  Rgb24Round,   // packed RGB24, plain rounding
  Rgb48Ten,     // packed RGB48 holding exact 10-bit levels (round(v*1023) re-expanded so the display's 10-bit rounding is exact)
  Rgb48Full,    // packed RGB48, round(v * 65535) (tests)
};

class ToneMapper {
 public:
  ToneMapper(const ToneSettings& settings, HdrTransfer transfer);

  // Maps rows [row_begin, row_end) of packed RGB48 non-linear BT.2020 R'G'B' (full range) to display codes. Strides in bytes.
  // src and dst may alias only for Rgb48Full / Rgb48Ten (same layout).
  void map_rows(const uint8_t* src, size_t src_stride, uint8_t* dst, size_t dst_stride, int width, int row_begin, int row_end, ToneOutput output) const;

  // Same transform for one row given as 0..1 Y'CbCr (BT.2020 non-constant luminance), as YuvRowReader returns it: the matrix, the tone mapping and the
  // quantisation in one pass, without a RGB48 picture in between.
  struct YuvScale {
    float luma_offset;
    float luma_gain;
    float chroma_offset;
    float chroma_gain;
  };
  static YuvScale yuv_scale(int depth, bool full_range);
  void map_yuv_row(const float* luma, const float* cb, const float* cr, const YuvScale& scale, uint8_t* dst, int width, int y, ToneOutput output) const;

  // Display value (0..1, before quantisation) of one pixel; same arithmetic as map_rows. For tests.
  void map_pixel(const uint16_t in[3], float out[3]) const;

  // Linear light (1.0 = 100 nits) of a code, before exposure; for tests.
  float linear_of_code(uint16_t code) const { return eotf_[code]; }
  // Linear-light multiplier applied before the tone curve (2^EV).
  double exposure_gain() const { return exposure_gain_; }
  // The curve as used (input and output in 1.0 = 100 nits units, input already exposed). For tests.
  double curve(double sig) const;

  const ToneSettings& settings() const { return settings_; }
  HdrTransfer transfer() const { return transfer_; }

 private:
  inline void map_linear_to_display(float r, float g, float b, float out[3]) const;
  // map_pixel for n <= 64 pixels; planar codes (0..65535) in, planar display values out.
  void map_block(const int32_t in[3][64], float out[3][64], int n) const;
  // Quantises one block starting at pixel x0 (a multiple of 64) of row y into the row dst.
  static void store_block(const float v[3][64], uint8_t* dst, int x0, int y, int n, ToneOutput output);

  ToneSettings settings_;
  HdrTransfer transfer_;
  double exposure_gain_{1.0};

  std::vector<float> eotf_;   // code -> linear (PQ: display light, HLG: scene light), 1.0 = 100 nits for PQ, 0..1 for HLG
  std::vector<float> gain_;   // PQ: max code -> scale (exposure * curve(sig)/sig * output normalisation)
  LogLut gain_log_;           // HLG: signal (1.0 = 100 nits, unexposed) -> scale
  LogLut hlg_ootf_pow_;       // HLG: Ys -> Ys^(gamma - 1)
  LogLut oetf_;               // linear -> x^(1/2.4)
  std::vector<uint16_t> look_y_;  // preview look luma LUT on 16-bit limited-range Y'
  float m_[9];                // BT.2020 -> BT.709 linear, row major
  bool desaturate_negatives_{false};
};

// Pure double-precision helpers shared with the tests.
namespace tone_math {
double pq_eotf(double v);       // 0..1 code -> 0..1 (1.0 = 10000 nits)
double pq_inv_eotf(double y);   // 0..1 (1.0 = 10000 nits) -> 0..1 code
double hlg_inv_oetf(double v);  // 0..1 code -> 0..1 scene light
double mobius(double sig, double j, double peak);
double bt2390_eetf_nits(double nits, double source_peak_nits, double target_peak_nits);
void bt2020_to_bt709_matrix(double m[9]);
}  // namespace tone_math

// ---------------------------------------------------------------- inline

template <typename F>
void LogLut::build(F f, const int min_exp, const int max_exp, const bool zero_at_zero) {
  zero_at_zero_ = zero_at_zero;
  lo_ = static_cast<float>(std::ldexp(1.0, min_exp));
  hi_ = static_cast<float>(std::ldexp(1.0, max_exp));
  uint32_t lo_bits;
  uint32_t hi_bits;
  std::memcpy(&lo_bits, &lo_, 4);
  std::memcpy(&hi_bits, &hi_, 4);
  base_bits_ = lo_bits;
  const uint32_t n = ((hi_bits - lo_bits) >> 13) + 2;  // apply() reads up to the last entry at x = hi
  table_.resize(n);
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t bits = lo_bits + (i << 13);
    float x;
    std::memcpy(&x, &bits, 4);
    table_[i] = static_cast<float>(f(static_cast<double>(x)));
  }
  f_lo_ = table_[0];
  f_hi_ = static_cast<float>(f(static_cast<double>(hi_)));
}

inline void LogLut::apply(const float* in, float* out, const int n) const {
  float clamped[MAX_BLOCK];
  uint32_t bits[MAX_BLOCK];
  int32_t index[MAX_BLOCK];
  float fraction[MAX_BLOCK];
  float a[MAX_BLOCK];
  float b[MAX_BLOCK];
  const float lo = lo_;
  const float hi = hi_;
  for (int i = 0; i < n; i++) {
    const float x = in[i] > lo ? in[i] : lo;
    clamped[i] = x < hi ? x : hi;
  }
  std::memcpy(bits, clamped, static_cast<size_t>(n) * sizeof(float));
  const uint32_t base = base_bits_;
  for (int i = 0; i < n; i++) {
    const uint32_t d = bits[i] - base;
    index[i] = static_cast<int32_t>(d >> 13);
    fraction[i] = static_cast<float>(static_cast<int32_t>(d & 0x1FFFu)) * (1.0F / 8192.0F);
  }
  const float* table = table_.data();
  for (int i = 0; i < n; i++) {
    a[i] = table[index[i]];
    b[i] = table[index[i] + 1];
  }
  const float below_slope = zero_at_zero_ ? f_lo_ / lo_ : 0.0F;  // under lo: a line to 0, or the constant f(lo)
  const float below_base = zero_at_zero_ ? 0.0F : f_lo_;
  const float f_hi = f_hi_;
  for (int i = 0; i < n; i++) {
    const float x = in[i];
    const float inside = a[i] + (b[i] - a[i]) * fraction[i];
    const float below = below_base + (x > 0.0F ? x : 0.0F) * below_slope;
    const float low_or_inside = x < lo ? below : inside;
    out[i] = x >= hi ? f_hi : low_or_inside;
  }
}

inline float LogLut::operator()(const float x) const {
  if (!(x >= lo_)) {
    if (!(x > 0.0F)) {
      return zero_at_zero_ ? 0.0F : f_lo_;
    }
    return zero_at_zero_ ? f_lo_ * (x / lo_) : f_lo_;
  }
  if (x >= hi_) {
    return f_hi_;
  }
  uint32_t bits;
  std::memcpy(&bits, &x, 4);
  const uint32_t d = bits - base_bits_;
  const uint32_t i = d >> 13;
  const float t = static_cast<float>(d & 0x1FFFu) * (1.0F / 8192.0F);
  const float a = table_[i];
  return a + (table_[i + 1] - a) * t;
}
