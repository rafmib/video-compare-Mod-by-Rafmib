#pragma once
#include <map>
#include <string>
#include "core_types.h"
#include "demuxer.h"
#include "video_decoder.h"

// VideoFilterContext encapsulates a set of videos (left + right videos) and provides
// methods to determine reference videos for auto-filter determination.
class VideoFilterContext {
 public:
  struct VideoInfo {
    const Demuxer* demuxer;
    const VideoDecoder* decoder;
    std::string custom_color_trc;
    double time_multiplier;
  };

  // time_multiplier: speed factor applied to this video to follow the left one (1 = plays at its own rate).
  void add(const Side& side, const Demuxer* demuxer, const VideoDecoder* decoder, const std::string& custom_color_trc, const double time_multiplier = 1.0);

  // Get the maximum frame rate among all videos except the given side, in the time base of that side, i.e. after the
  // speed matching (used for frame rate harmonization). Videos whose speed is matched need no harmonization: resampling
  // one of them would move its frames off the other one's timestamps and pair neighbouring frames.
  double get_max_frame_rate_excluding(const Side& side) const;

  // Get the maximum peak luminance (in nits) among all videos except the given side
  // (used for relative tone mapping)
  unsigned get_max_peak_luminance_excluding(const Side& side) const;

  // True if any compared input has a Dolby Vision enhancement layer.
  bool has_dolby_vision_enhancement_layer() const;

  // Avoid applying Dolby Vision on only a subset of compared inputs.
  bool should_apply_dolby_vision_metadata() const;

 private:
  static bool is_interlaced(const VideoDecoder* decoder);

  std::map<Side, VideoInfo> videos_;
};
