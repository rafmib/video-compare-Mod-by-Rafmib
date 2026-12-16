#pragma once

#include <map>
#include <memory>
#include <string>
#include "config.h"
#include "core_types.h"
#include "demuxer.h"
#include "video_decoder.h"

struct AutoCropSideResult {
  bool enabled{false};
  std::string filter;
  std::string reason;
};

struct AutoCropResult {
  std::map<Side, AutoCropSideResult> sides;
};

AutoCropResult determine_auto_crop_filters(const VideoCompareConfig& config,
                                           const std::map<Side, std::unique_ptr<Demuxer>>& demuxers,
                                           const std::map<Side, std::unique_ptr<VideoDecoder>>& decoders);
