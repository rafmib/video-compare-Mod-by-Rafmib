#include "tone_map.h"
#include <algorithm>
#include <cmath>
#include "dither.h"

// ---------------------------------------------------------------- settings / state

bool operator==(const ToneSettings& a, const ToneSettings& b) {
  return a.mode == b.mode && a.exposure_ev == b.exposure_ev && a.peak_nits == b.peak_nits && a.preview_look == b.preview_look;
}

ToneSettings ToneMapState::get() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return settings_;
}

bool ToneMapState::set(const ToneSettings& settings) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (settings == settings_) {
    return false;
  }
  settings_ = settings;
  generation_.fetch_add(1, std::memory_order_acq_rel);
  return true;
}

HdrTransfer hdr_transfer_from_trc(const AVColorTransferCharacteristic trc) {
  switch (trc) {
    case AVCOL_TRC_SMPTE2084:
      return HdrTransfer::PQ;
    case AVCOL_TRC_ARIB_STD_B67:
      return HdrTransfer::HLG;
    default:
      return HdrTransfer::None;
  }
}

bool parse_tone_mode(const std::string& value, ToneMode* mode) {
  if (value == "off") {
    *mode = ToneMode::Off;
  } else if (value == "mobius" || value == "auto" || value == "on") {
    *mode = ToneMode::Mobius;
  } else if (value == "bt2390" || value == "bt.2390") {
    *mode = ToneMode::Bt2390;
  } else {
    return false;
  }
  return true;
}

const char* tone_mode_cli_name(const ToneMode mode) {
  switch (mode) {
    case ToneMode::Off:
      return "off";
    case ToneMode::Bt2390:
      return "bt2390";
    case ToneMode::Mobius:
    default:
      return "mobius";
  }
}

const char* tone_mode_label(const ToneMode mode) {
  switch (mode) {
    case ToneMode::Off:
      return "Raw HDR";
    case ToneMode::Bt2390:
      return "SDR BT.2390";
    case ToneMode::Mobius:
    default:
      return "SDR Mobius";
  }
}

ToneMode cycle_tone_mode(const ToneMode mode, const int delta) {
  static const ToneMode order[] = {ToneMode::Off, ToneMode::Mobius, ToneMode::Bt2390};
  int index = 0;
  for (int i = 0; i < 3; i++) {
    if (order[i] == mode) {
      index = i;
    }
  }
  index = ((index + delta) % 3 + 3) % 3;
  return order[index];
}

double clamp_exposure_ev(const double ev) {
  const double stepped = std::round(ev / TONE_EXPOSURE_STEP_EV) * TONE_EXPOSURE_STEP_EV;
  return std::min(TONE_EXPOSURE_MAX_EV, std::max(TONE_EXPOSURE_MIN_EV, stepped));
}

// ---------------------------------------------------------------- math

namespace tone_math {

static constexpr double PQ_M1 = 2610.0 / 16384.0;
static constexpr double PQ_M2 = 2523.0 / 4096.0 * 128.0;
static constexpr double PQ_C1 = 3424.0 / 4096.0;
static constexpr double PQ_C2 = 2413.0 / 4096.0 * 32.0;
static constexpr double PQ_C3 = 2392.0 / 4096.0 * 32.0;

double pq_eotf(const double v) {
  if (!(v > 0.0)) {
    return 0.0;
  }
  const double p = std::pow(v, 1.0 / PQ_M2);
  const double num = std::max(p - PQ_C1, 0.0);
  const double den = PQ_C2 - PQ_C3 * p;
  return std::pow(num / den, 1.0 / PQ_M1);
}

double pq_inv_eotf(const double y) {
  if (!(y > 0.0)) {
    return 0.0;
  }
  const double p = std::pow(y, PQ_M1);
  return std::pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2);
}

double hlg_inv_oetf(const double v) {
  static constexpr double a = 0.17883277;
  static constexpr double b = 1.0 - 4.0 * a;
  const double c = 0.5 - a * std::log(4.0 * a);
  if (!(v > 0.0)) {
    return 0.0;
  }
  if (v <= 0.5) {
    return v * v / 3.0;
  }
  return (std::exp((v - c) / a) + b) / 12.0;
}

// vf_tonemap's mobius (FFmpeg libavfilter/vf_tonemap.c), j = param, in units of the reference white.
double mobius(const double sig, const double j, const double peak) {
  if (sig <= j) {
    return sig;
  }
  const double a = -j * j * (peak - 1.0) / (j * j - 2.0 * j + peak);
  const double b = (j * j - 2.0 * j * peak + peak) / std::max(peak - 1.0, 1e-6);
  return (b * b + 2.0 * b * j + j * j) / (b - a) * (sig + a) / (sig + b);
}

// BT.2390 EETF (Annex 5 of ITU-R BT.2390), in the PQ domain, source [0, source_peak], target [0, target_peak], no black lift.
double bt2390_eetf_nits(const double nits, const double source_peak_nits, const double target_peak_nits) {
  if (!(nits > 0.0)) {
    return 0.0;
  }
  if (source_peak_nits <= target_peak_nits) {
    return std::min(nits, target_peak_nits);
  }
  const double max_i = pq_inv_eotf(source_peak_nits / 10000.0);
  const double max_lum = pq_inv_eotf(target_peak_nits / 10000.0) / max_i;
  const double ks = 1.5 * max_lum - 0.5;
  const double e1 = std::min(pq_inv_eotf(nits / 10000.0) / max_i, 1.0);
  double e2 = e1;
  if (e1 > ks) {
    const double t = (e1 - ks) / (1.0 - ks);
    const double t2 = t * t;
    const double t3 = t2 * t;
    e2 = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) + (-2.0 * t3 + 3.0 * t2) * max_lum;
  }
  return pq_eotf(e2 * max_i) * 10000.0;
}

static void rgb_to_xyz(const double primaries[3][2], const double white[2], double m[9]) {
  double p[9];
  for (int i = 0; i < 3; i++) {
    const double x = primaries[i][0];
    const double y = primaries[i][1];
    p[0 * 3 + i] = x / y;
    p[1 * 3 + i] = 1.0;
    p[2 * 3 + i] = (1.0 - x - y) / y;
  }
  const double w[3] = {white[0] / white[1], 1.0, (1.0 - white[0] - white[1]) / white[1]};
  // solve p * s = w (Cramer)
  auto det3 = [](const double* a) { return a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]); };
  const double d = det3(p);
  double s[3];
  for (int c = 0; c < 3; c++) {
    double q[9];
    std::memcpy(q, p, sizeof(q));
    for (int r = 0; r < 3; r++) {
      q[r * 3 + c] = w[r];
    }
    s[c] = det3(q) / d;
  }
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      m[r * 3 + c] = p[r * 3 + c] * s[c];
    }
  }
}

static void invert3(const double a[9], double inv[9]) {
  const double det = a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]);
  inv[0] = (a[4] * a[8] - a[5] * a[7]) / det;
  inv[1] = (a[2] * a[7] - a[1] * a[8]) / det;
  inv[2] = (a[1] * a[5] - a[2] * a[4]) / det;
  inv[3] = (a[5] * a[6] - a[3] * a[8]) / det;
  inv[4] = (a[0] * a[8] - a[2] * a[6]) / det;
  inv[5] = (a[2] * a[3] - a[0] * a[5]) / det;
  inv[6] = (a[3] * a[7] - a[4] * a[6]) / det;
  inv[7] = (a[1] * a[6] - a[0] * a[7]) / det;
  inv[8] = (a[0] * a[4] - a[1] * a[3]) / det;
}

void bt2020_to_bt709_matrix(double m[9]) {
  static const double bt2020[3][2] = {{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}};
  static const double bt709[3][2] = {{0.640, 0.330}, {0.300, 0.600}, {0.150, 0.060}};
  static const double d65[2] = {0.3127, 0.3290};
  double src[9];
  double dst[9];
  double dst_inv[9];
  rgb_to_xyz(bt2020, d65, src);
  rgb_to_xyz(bt709, d65, dst);
  invert3(dst, dst_inv);
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      double v = 0.0;
      for (int k = 0; k < 3; k++) {
        v += dst_inv[r * 3 + k] * src[k * 3 + c];
      }
      m[r * 3 + c] = v;
    }
  }
}

}  // namespace tone_math

// ---------------------------------------------------------------- mapper

static constexpr float KR709 = 0.2126F;
static constexpr float KB709 = 0.0722F;
static constexpr float KG709 = 1.0F - KR709 - KB709;
static constexpr double MOBIUS_PARAM = 0.35;
static constexpr double MOBIUS_PEAK = 100.0;  // vf_tonemap peak=100 with npl=100: 10000 nits

double ToneMapper::curve(const double sig) const {
  if (settings_.mode == ToneMode::Bt2390) {
    return tone_math::bt2390_eetf_nits(sig * 100.0, settings_.peak_nits, TONE_REFERENCE_WHITE_NITS) / 100.0;
  }
  return tone_math::mobius(sig, MOBIUS_PARAM, MOBIUS_PEAK);
}

ToneMapper::ToneMapper(const ToneSettings& settings, const HdrTransfer transfer) : settings_(settings), transfer_(transfer) {
  exposure_gain_ = std::exp2(settings_.exposure_ev);
  // Scale from "1.0 = 100 nits" to SDR linear (1.0 = white) after the curve.
  const double output_norm = settings_.mode == ToneMode::Bt2390 ? 100.0 / TONE_REFERENCE_WHITE_NITS : 1.0;
  const double e = exposure_gain_;

  // gain(sig) = e * curve(e * sig) / (e * sig) * norm, with vf_tonemap's 1e-6 floor on the signal.
  auto gain_of = [&](const double unexposed_sig) {
    const double sig = std::max(unexposed_sig * e, 1e-6);
    return e * curve(sig) / sig * output_norm;
  };

  eotf_.resize(65536);
  if (transfer_ == HdrTransfer::HLG) {
    for (int c = 0; c < 65536; c++) {
      eotf_[c] = static_cast<float>(tone_math::hlg_inv_oetf(c / 65535.0));
    }
    gain_log_.build(gain_of, -30, 5, false);
    hlg_ootf_pow_.build([](const double ys) { return std::pow(ys, 0.2); }, -30, 1, true);
  } else {
    gain_.resize(65536);
    for (int c = 0; c < 65536; c++) {
      const double l = tone_math::pq_eotf(c / 65535.0) * 100.0;
      eotf_[c] = static_cast<float>(l);
      gain_[c] = static_cast<float>(gain_of(l));
    }
  }

  oetf_.build([](const double x) { return std::pow(x, 1.0 / 2.4); }, -30, 4, true);

  if (settings_.mode == ToneMode::Mobius && settings_.preview_look) {
    look_y_.resize(65536);
    for (int v = 0; v < 65536; v++) {
      const double y = 65280.0 * std::pow(std::max(1.06 * (v / 65280.0 - 0.5) + 0.535, 0.0), 1.0 / 1.12);
      look_y_[v] = static_cast<uint16_t>(std::floor(std::min(std::max(y, 0.0), 65535.0)));
    }
  }

  double m[9];
  tone_math::bt2020_to_bt709_matrix(m);
  for (int i = 0; i < 9; i++) {
    m_[i] = static_cast<float>(m[i]);
  }
  desaturate_negatives_ = settings_.mode == ToneMode::Bt2390;
}

static inline float clamp01(const float v) {
  return v < 0.0F ? 0.0F : (v > 1.0F ? 1.0F : v);
}

static inline float clamp_code(const float v) {
  return v < 0.0F ? 0.0F : (v > 65535.0F ? 65535.0F : v);
}

// Preview look chroma LUT, floor(clip((v - 32768) * 1.06 + 32512, 0, 65535)) on 16-bit limited-range chroma, without its
// 16-bit rounding steps (they move the result by less than 1/57344, 0.005 of an 8-bit code): Cb' = 1.06 Cb - 256 / 57344.
// The 16-bit clamp of zscale's output (chroma code 0..65535) is kept: it matters for bright saturated colours.
static inline float look_chroma(const float c) {
  const float cc = std::min(std::max(c, -32768.0F / 57344.0F), 32767.0F / 57344.0F);
  return std::min(std::max(cc * 1.06F - (256.0F / 57344.0F), -32768.0F / 57344.0F), 32767.0F / 57344.0F);
}

// r, g, b: BT.2020 linear light after the curve, SDR scale (1.0 = white).
inline void ToneMapper::map_linear_to_display(const float r, const float g, const float b, float out[3]) const {
  float lr = m_[0] * r + m_[1] * g + m_[2] * b;
  float lg = m_[3] * r + m_[4] * g + m_[5] * b;
  float lb = m_[6] * r + m_[7] * g + m_[8] * b;

  if (desaturate_negatives_) {
    const float mn = std::min(lr, std::min(lg, lb));
    if (mn < 0.0F) {
      const float y = KR709 * lr + KG709 * lg + KB709 * lb;
      if (y <= 0.0F) {
        lr = lg = lb = 0.0F;
      } else {
        const float t = y / (y - mn);
        lr = y + t * (lr - y);
        lg = y + t * (lg - y);
        lb = y + t * (lb - y);
      }
    }
    out[0] = oetf_(clamp01(lr));
    out[1] = oetf_(clamp01(lg));
    out[2] = oetf_(clamp01(lb));
    return;
  }

  // Mobius mode: the BT.709 transfer is the BT.1886 inverse x^(1/2.4) with negatives clamped to 0
  float rp = oetf_(lr);
  float gp = oetf_(lg);
  float bp = oetf_(lb);

  if (!look_y_.empty()) {
    // BT.709 limited 16-bit Y'CbCr, Eq16 LUTs, back to R'G'B' (the preview look)
    const float y = KR709 * rp + KG709 * gp + KB709 * bp;
    const float cb = (bp - y) * (1.0F / (2.0F * (1.0F - KB709)));
    const float cr = (rp - y) * (1.0F / (2.0F * (1.0F - KR709)));
    const int y16 = static_cast<int>(clamp_code(4096.0F + 56064.0F * y) + 0.5F);
    const float yl = (static_cast<float>(look_y_[y16]) - 4096.0F) * (1.0F / 56064.0F);
    const float cbl = look_chroma(cb);
    const float crl = look_chroma(cr);
    rp = yl + 2.0F * (1.0F - KR709) * crl;
    bp = yl + 2.0F * (1.0F - KB709) * cbl;
    gp = (yl - KR709 * rp - KB709 * bp) * (1.0F / KG709);
  }

  out[0] = clamp01(rp);
  out[1] = clamp01(gp);
  out[2] = clamp01(bp);
}

void ToneMapper::map_pixel(const uint16_t in[3], float out[3]) const {
  float r;
  float g;
  float b;
  if (transfer_ == HdrTransfer::HLG) {
    const float er = eotf_[in[0]];
    const float eg = eotf_[in[1]];
    const float eb = eotf_[in[2]];
    const float ys = 0.2627F * er + 0.6780F * eg + 0.0593F * eb;
    const float f = static_cast<float>(TONE_HLG_NOMINAL_PEAK_NITS / 100.0) * hlg_ootf_pow_(ys);
    r = er * f;
    g = eg * f;
    b = eb * f;
    const float gain = gain_log_(std::max(r, std::max(g, b)));
    r *= gain;
    g *= gain;
    b *= gain;
  } else {
    const uint16_t mc = std::max(in[0], std::max(in[1], in[2]));
    const float gain = gain_[mc];
    r = eotf_[in[0]] * gain;
    g = eotf_[in[1]] * gain;
    b = eotf_[in[2]] * gain;
  }
  map_linear_to_display(r, g, b, out);
}

void ToneMapper::map_rows(const uint8_t* src, const size_t src_stride, uint8_t* dst, const size_t dst_stride, const int width, const int row_begin, const int row_end, const ToneOutput output) const {
  const uint32_t* dither_offsets = dither::get_table().offset;

  for (int y = row_begin; y < row_end; y++) {
    const uint16_t* s = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(y) * src_stride);
    uint8_t* d8 = dst + static_cast<size_t>(y) * dst_stride;
    uint16_t* d16 = reinterpret_cast<uint16_t*>(d8);
    const uint32_t* tile_row = dither_offsets + (y & dither::kTileMask) * dither::kTileSize;

    // Map 64-pixel chunks into a local float buffer first: no byte stores in the mapping loop, so the compiler keeps the
    // tables and coefficients in registers (stores through uint8_t* may alias anything).
    for (int x0 = 0; x0 < width; x0 += dither::kTileSize) {
      const int run = std::min(dither::kTileSize, width - x0);
      float v[dither::kTileSize * 3];
      for (int i = 0; i < run; i++, s += 3) {
        const uint16_t in[3] = {s[0], s[1], s[2]};
        map_pixel(in, v + i * 3);
      }

      switch (output) {
        case ToneOutput::Rgb24Dither: {
          uint8_t* o = d8 + static_cast<size_t>(x0) * 3;
          for (int i = 0; i < run; i++) {
            const uint32_t t = tile_row[i];  // x0 is a multiple of 64
            for (int c = 0; c < 3; c++) {
              const uint32_t v16 = static_cast<uint32_t>(v[i * 3 + c] * 65535.0F + 0.5F);
              const uint32_t q = (v16 * 8192u + t) / dither::kDivisor;
              o[i * 3 + c] = static_cast<uint8_t>(q > 255u ? 255u : q);
            }
          }
          break;
        }
        case ToneOutput::Rgb24Round: {
          uint8_t* o = d8 + static_cast<size_t>(x0) * 3;
          for (int i = 0; i < run * 3; i++) {
            o[i] = static_cast<uint8_t>(v[i] * 255.0F + 0.5F);
          }
          break;
        }
        case ToneOutput::Rgb48Ten: {
          uint16_t* o = d16 + static_cast<size_t>(x0) * 3;
          for (int i = 0; i < run * 3; i++) {
            const uint32_t q10 = static_cast<uint32_t>(v[i] * 1023.0F + 0.5F);
            o[i] = static_cast<uint16_t>((q10 * 65535u + 511u) / 1023u);
          }
          break;
        }
        case ToneOutput::Rgb48Full:
        default: {
          uint16_t* o = d16 + static_cast<size_t>(x0) * 3;
          for (int i = 0; i < run * 3; i++) {
            o[i] = static_cast<uint16_t>(v[i] * 65535.0F + 0.5F);
          }
          break;
        }
      }
    }
  }
}
