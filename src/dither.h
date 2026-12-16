// 16-bit RGB to 8-bit RGB quantisers: static blue-noise dithering (below) and plain rounding (round_rgb48_to_rgb24_rows).
//
// Static blue-noise dithering of 16-bit RGB to 8-bit RGB.
//
// out = clamp(floor(v * 255 / 65535 + t), 0, 255) with t = (rank + 0.5) / 4096 taken from a fixed 64x64
// void-and-cluster tile indexed by the destination frame coordinates (x & 63, y & 63). The same t is used for
// R, G and B of a pixel and the pattern never changes over time, so identical content on both sides gives
// byte-identical output and the pattern follows the frame (not the screen) when zooming or panning.
//
// Exact integer form: v * 255 / 65535 == v / 257, so with v = 257 * k + r (0 <= r <= 256) the result is
// k + (r / 257 + t >= 1), evaluated as (v * 8192 + 257 * (2 * rank + 1)) / (2 * 257 * 4096).
#pragma once

#include <cstddef>
#include <cstdint>

#include "bluenoise64.h"

namespace dither {

constexpr int kTileSize = 64;
constexpr int kTileMask = kTileSize - 1;
constexpr uint32_t kDivisor = 2u * 257u * 4096u;

// Per-tile-position numerator offset: 257 * (2 * rank + 1)
struct Table {
  uint32_t offset[kTileSize * kTileSize];

  Table() {
    for (int i = 0; i < kTileSize * kTileSize; i++) {
      offset[i] = 257u * (2u * static_cast<uint32_t>(kBlueNoise64[i]) + 1u);
    }
  }
};

inline const Table& get_table() {
  static const Table table;
  return table;
}

// Quantises rows [row_begin, row_end) of a packed RGB48 (native-endian uint16 triplets) image to packed RGB24.
// Strides are in bytes. Row y of the frame is used for the tile row, so any row split gives identical output.
inline void quantize_rgb48_to_rgb24_rows(const uint8_t* src, const size_t src_stride, uint8_t* dst, const size_t dst_stride, const int width, const int row_begin, const int row_end) {
  const uint32_t* offsets = get_table().offset;

  for (int y = row_begin; y < row_end; y++) {
    const uint16_t* s = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(y) * src_stride);
    uint8_t* d = dst + static_cast<size_t>(y) * dst_stride;
    const uint32_t* tile_row = offsets + (y & kTileMask) * kTileSize;

    int x = 0;
    while (x < width) {
      const int run = (width - x) < kTileSize ? (width - x) : kTileSize;  // x is always a multiple of 64 here
      for (int i = 0; i < run; i++) {
        const uint32_t t = tile_row[i];
        const uint32_t r = (static_cast<uint32_t>(s[0]) * 8192u + t) / kDivisor;
        const uint32_t g = (static_cast<uint32_t>(s[1]) * 8192u + t) / kDivisor;
        const uint32_t b = (static_cast<uint32_t>(s[2]) * 8192u + t) / kDivisor;
        d[0] = static_cast<uint8_t>(r > 255u ? 255u : r);
        d[1] = static_cast<uint8_t>(g > 255u ? 255u : g);
        d[2] = static_cast<uint8_t>(b > 255u ? 255u : b);
        s += 3;
        d += 3;
      }
      x += run;
    }
  }
}

// Plain rounding (no dither): out = (v * 255 + 32767) / 65535, i.e. round-half-up of v * 255 / 65535, the integer twin of the Rgb24Round tone output.
// Rows [row_begin, row_end) of packed RGB48 (native-endian uint16 triplets) to packed RGB24; strides in bytes.
inline void round_rgb48_to_rgb24_rows(const uint8_t* src, const size_t src_stride, uint8_t* dst, const size_t dst_stride, const int width, const int row_begin, const int row_end) {
  for (int y = row_begin; y < row_end; y++) {
    const uint16_t* s = reinterpret_cast<const uint16_t*>(src + static_cast<size_t>(y) * src_stride);
    uint8_t* d = dst + static_cast<size_t>(y) * dst_stride;
    for (int i = 0; i < width * 3; i++) {
      d[i] = static_cast<uint8_t>((static_cast<uint32_t>(s[i]) * 255u + 32767u) / 65535u);
    }
  }
}

}  // namespace dither
