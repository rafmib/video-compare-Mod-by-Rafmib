// Reads Y'CbCr pictures row by row as floats, with the chroma interpolated to one sample per pixel.
#pragma once
#include <vector>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
}

class YuvRowReader {
 public:
  // Little-endian planar or semi-planar Y'CbCr layouts (4:4:4, 4:2:2, 4:2:0), 8 to 16 bits: yuv420p10le, p010le from the hardware decoders...
  static bool supports(AVPixelFormat format);

  // centred_x / centred_y: subsampled chroma samples sit in the middle of the pixels they cover, not on the first one. Not thread-safe: one reader per
  // thread and picture, cheapest when the rows are read in order.
  YuvRowReader(const AVFrame* frame, bool centred_x, bool centred_y);

  // Row y as code / (2^depth - 1), width values each. The chroma is interpolated with swscale's default bicubic and may overshoot 0..1.
  void read(int y, float* luma, float* cb, float* cr);

 private:
  // One output position: 4 consecutive samples and their weights.
  struct Taps {
    int first;  // may be out of the picture
    float weight[4];
  };
  static Taps chroma_taps(int position, int log2_subsampling, bool centred);
  void read_component(int component, int row, int width, float* out) const;

  static constexpr int PAD = 4;

  const AVFrame* frame_;
  const AVPixFmtDescriptor* desc_;
  bool centred_y_;
  int chroma_width_;
  int chroma_height_;
  Taps phase_[2];
  // the last chroma rows read, by row number modulo 4: two consecutive picture rows use the same ones or all but one
  std::vector<float> chroma_line_[2][4];
  int chroma_row_[2][4];
  std::vector<float> blend_;
};
