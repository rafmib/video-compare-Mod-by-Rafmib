#include "yuv_rows.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

bool YuvRowReader::supports(const AVPixelFormat format) {
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  if (desc == nullptr || desc->nb_components < 3 || (desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_FLOAT)) != 0) {
    return false;
  }
  if (desc->comp[1].plane == 0 || desc->log2_chroma_w > 1 || desc->log2_chroma_h > 1) {
    return false;  // packed Y'CbCr, 4:1:1, 4:1:0
  }
  for (int i = 0; i < 3; i++) {
    if (desc->comp[i].depth < 8 || desc->comp[i].depth > 16) {
      return false;
    }
  }
  return true;
}

// Bicubic with B = 0, C = 0.6, the default of swscale's bicubic that the other sources go through.
static double cubic_weight(double x) {
  static constexpr double C = 0.6;
  x = std::fabs(x);
  if (x < 1.0) {
    return ((2.0 - C) * x - (3.0 - C)) * x * x + 1.0;
  }
  if (x < 2.0) {
    return ((-C * x + 5.0 * C) * x - 8.0 * C) * x + 4.0 * C;
  }
  return 0.0;
}

YuvRowReader::Taps YuvRowReader::chroma_taps(const int position, const int log2_subsampling, const bool centred) {
  const int factor = 1 << log2_subsampling;
  const double centre = static_cast<double>(position) / factor - (centred ? (factor - 1) / (2.0 * factor) : 0.0);
  const int base = static_cast<int>(std::floor(centre));
  Taps taps;
  taps.first = base - 1;
  double sum = 0.0;
  double w[4];
  for (int i = 0; i < 4; i++) {
    w[i] = cubic_weight(centre - (taps.first + i));
    sum += w[i];
  }
  for (int i = 0; i < 4; i++) {
    taps.weight[i] = static_cast<float>(w[i] / sum);
  }
  return taps;
}

// Reads one row of a component as 0..1 floats, whatever its layout (planar, or interleaved chroma with the value in the high bits like P010).
void YuvRowReader::read_component(const int component, const int row, const int width, float* out) const {
  const AVComponentDescriptor& comp = desc_->comp[component];
  const uint8_t* line = frame_->data[comp.plane] + static_cast<ptrdiff_t>(row) * frame_->linesize[comp.plane] + comp.offset;
  const float scale = 1.0F / static_cast<float>((1 << comp.depth) - 1);
  if (comp.depth <= 8 && comp.shift == 0) {
    for (int x = 0; x < width; x++) {
      out[x] = static_cast<float>(line[static_cast<ptrdiff_t>(x) * comp.step]) * scale;
    }
    return;
  }
  const uint16_t* samples = reinterpret_cast<const uint16_t*>(line);
  const int step = comp.step / 2;
  const int shift = comp.shift;
  const int mask = (1 << comp.depth) - 1;
  if (step == 1 && shift == 0) {  // the usual planar layout, vectorised
    for (int x = 0; x < width; x++) {
      out[x] = static_cast<float>(samples[x] & mask) * scale;
    }
    return;
  }
  for (int x = 0; x < width; x++) {
    out[x] = static_cast<float>((samples[static_cast<ptrdiff_t>(x) * step] >> shift) & mask) * scale;
  }
}

YuvRowReader::YuvRowReader(const AVFrame* frame, const bool centred_x, const bool centred_y)
    : frame_(frame),
      desc_(av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format))),
      centred_y_(centred_y),
      chroma_width_(AV_CEIL_RSHIFT(frame->width, desc_->log2_chroma_w)),
      chroma_height_(AV_CEIL_RSHIFT(frame->height, desc_->log2_chroma_h)),
      blend_(chroma_width_ + 2 * PAD) {
  phase_[0] = chroma_taps(0, desc_->log2_chroma_w, centred_x);
  phase_[1] = chroma_taps(1, desc_->log2_chroma_w, centred_x);
  for (int c = 0; c < 2; c++) {
    for (int i = 0; i < 4; i++) {
      chroma_line_[c][i].resize(chroma_width_);
      chroma_row_[c][i] = -1;
    }
  }
}

void YuvRowReader::read(const int y, float* luma, float* cb, float* cr) {
  const int width = frame_->width;
  read_component(0, y, width, luma);
  if (desc_->log2_chroma_w == 0 && desc_->log2_chroma_h == 0) {
    read_component(1, y, width, cb);
    read_component(2, y, width, cr);
    return;
  }

  const Taps vertical = chroma_taps(y, desc_->log2_chroma_h, centred_y_);
  for (int c = 0; c < 2; c++) {
    float* blend = blend_.data() + PAD;
    const float* lines[4];
    for (int i = 0; i < 4; i++) {
      const int row = std::min(std::max(vertical.first + i, 0), chroma_height_ - 1);
      const int slot = row & 3;
      if (chroma_row_[c][slot] != row) {
        read_component(c + 1, row, chroma_width_, chroma_line_[c][slot].data());
        chroma_row_[c][slot] = row;
      }
      lines[i] = chroma_line_[c][slot].data();
    }
    const float *l0 = lines[0], *l1 = lines[1], *l2 = lines[2], *l3 = lines[3];
    const float w0 = vertical.weight[0], w1 = vertical.weight[1], w2 = vertical.weight[2], w3 = vertical.weight[3];
    for (int x = 0; x < chroma_width_; x++) {
      blend[x] = l0[x] * w0 + l1[x] * w1 + l2[x] * w2 + l3[x] * w3;
    }
    for (int i = 1; i <= PAD; i++) {
      blend[-i] = blend[0];
      blend[chroma_width_ - 1 + i] = blend[chroma_width_ - 1];
    }

    float* out = c == 0 ? cb : cr;
    if (desc_->log2_chroma_w == 0) {
      std::copy(blend, blend + width, out);
    } else {
      for (int p = 0; p < 2; p++) {
        const float a = phase_[p].weight[0], b = phase_[p].weight[1], d = phase_[p].weight[2], e = phase_[p].weight[3];
        const float* in = blend + phase_[p].first;
        for (int x = p, i = 0; x < width; x += 2, i++) {
          out[x] = in[i] * a + in[i + 1] * b + in[i + 2] * d + in[i + 3] * e;
        }
      }
    }
  }
}
