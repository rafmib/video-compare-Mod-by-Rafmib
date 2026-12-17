#pragma once

#include <cstdint>
#include "ffmpeg.h"

namespace decoded_pts {

// Timestamp given to a decoded frame. Between keyframes the decoder extrapolates (previous timestamp + frame
// duration) so that streams with missing or broken timestamps still get increasing ones. A decoded timestamp one
// time-base unit after the extrapolated one has always been kept. One unit before it is kept too when a unit is small
// next to the frame duration: containers that store times in coarse units round every timestamp and every packet
// duration (Matroska stores 1 ms, so 24000/1001 frames are 41 or 42 ms apart while their duration reads 42 ms), and
// extrapolating from the rounded duration adds that rounding error on every frame until the next keyframe (0.29 ms
// per frame, more than a frame after a 240-frame GOP), so the picture shown for a time drifts away from the other side.
inline int64_t resolve(const bool use_decoded, const int64_t decoded, const int64_t extrapolated, const int64_t frame_duration) {
  if (use_decoded || extrapolated == AV_NOPTS_VALUE) {
    return decoded;
  }

  const int64_t difference = decoded - extrapolated;
  if (difference == 0 || difference == 1 || (difference == -1 && frame_duration >= 4)) {
    return decoded;
  }

  return extrapolated;
}

}  // namespace decoded_pts
