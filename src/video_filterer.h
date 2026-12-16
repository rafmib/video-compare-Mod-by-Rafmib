#pragma once
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include "core_types.h"
#include "demuxer.h"
#include "side_aware.h"
#include "tone_map.h"
#include "video_decoder.h"
#include "video_filter_context.h"
#include "video_filter_state.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
}

namespace video_filter_state {

// Output of the pre-filter chain on an already-configured linear graph:
// buffersrc -> [pre-filters] -> [crop?] -> [post-filters] -> buffersink.
// Walks only the pre-filter links, so crop presence and post-filter geometry
// cannot change the result.
inline std::pair<int, int> crop_space_from_configured_chain(AVFilterContext* buffersrc, AVFilterContext* buffersink, const int pre_filter_count, const int fallback_width, const int fallback_height) {
  int width = std::max(1, fallback_width);
  int height = std::max(1, fallback_height);
  if (buffersrc == nullptr || buffersrc->nb_outputs == 0 || buffersrc->outputs[0] == nullptr) {
    return {width, height};
  }

  AVFilterLink* link = buffersrc->outputs[0];
  width = std::max(1, link->w);
  height = std::max(1, link->h);

  for (int i = 0; i < pre_filter_count; ++i) {
    if (link->dst == nullptr || link->dst == buffersink || link->dst->nb_outputs == 0 || link->dst->outputs[0] == nullptr) {
      break;
    }
    link = link->dst->outputs[0];
    width = std::max(1, link->w);
    height = std::max(1, link->h);
  }

  return {width, height};
}

}  // namespace video_filter_state

class VideoFilterer : public SideAware {
 public:
  VideoFilterer(const Side& side,
                const Demuxer* demuxer,
                const VideoDecoder* video_decoder,
                std::shared_ptr<const ToneMapState> tone_state,
                const std::string& custom_video_filters,
                const std::string& custom_color_space,
                const std::string& custom_color_range,
                const std::string& custom_color_primaries,
                const std::string& custom_color_trc,
                const VideoFilterContext* video_filter_context,
                const bool disable_auto_filters);
  ~VideoFilterer();

  void init();
  void free();
  void reinit();

  void close_src();

  bool send(AVFrame* decoded_frame);
  bool receive(AVFrame* filtered_frame);

  std::string filter_description() const;
  std::string resolved_filter_description() const;

  size_t src_width() const;
  size_t src_height() const;
  AVPixelFormat src_pixel_format() const;
  size_t dest_width() const;
  size_t dest_height() const;
  AVPixelFormat dest_pixel_format() const;
  // Pre-crop insertion size (after pre-filters, before crop/post-filters).
  // Independent of whether a crop is currently enabled.
  std::pair<int, int> crop_space_dimensions() const;
  bool interactive_crop_supported() const;

  bool set_crop_rect(const CropRect* rect);
  // Re-reads the shared tone state; when the SDR non-BT.709 normalisation must be switched (tone mode off <-> on), marks a
  // filter change (applied by consume_filter_change) and returns true. HDR frames are never touched here: the shared display
  // transform runs in FormatConverter.
  bool sync_tone_state();
  bool set_crop_state(const CropState& state);
  CropState crop_state() const;
  bool consume_filter_change();
  // Peeks at the pending filter change flag without consuming it.
  bool has_pending_filter_change() const { return filter_changed_.load(std::memory_order_acquire); }

  // True when the stream (or the user's --color-trc override) is PQ/HLG/HDR-flagged.
  bool is_hdr() const;
  // Dolby Vision profile 5 (IPT-PQ-c2): converted to PQ BT.2020 by libplacebo with the RPU and no tone mapping.
  bool is_dolby_vision_profile5() const;
  // Dolby Vision profile 5 without libplacebo: the colours are wrong (warned on the OSD).
  bool dolby_vision_profile5_unconverted() const;

 private:
  int init_filters();
  void capture_crop_space_dimensions();
  void capture_interactive_crop_support();

  void mark_filter_changed();
  void configure_tone_mapping_filters();
  void rebuild_post_filter_description();

  const Demuxer* demuxer_;
  const VideoDecoder* video_decoder_;
  std::shared_ptr<const ToneMapState> tone_state_;
  bool sdr_normalization_enabled_{true};
  std::atomic_bool pending_sdr_normalization_{true};
  const bool user_overrode_color_trc_;
  bool custom_color_space_given_{false};  // user-provided values reach zscale through setparams; the SDR normalisation must not override them
  bool custom_color_range_given_{false};
  bool custom_color_primaries_given_{false};
  const int dolby_vision_profile_;
  bool dolby_vision_p5_libplacebo_{false};
  unsigned latest_max_cll_{0};
  unsigned latest_max_fall_{0};

  std::string pre_filter_description_;
  std::string tone_mapping_post_filter_description_;  // SDR non-BT.709 normalisation (zscale) or the DV profile 5 libplacebo step
  std::string custom_post_filters_;
  std::string post_filter_description_;

  int width_;
  int height_;
  int crop_space_width_;
  int crop_space_height_;
  bool interactive_crop_supported_{false};
  AVPixelFormat pixel_format_;
  AVColorSpace color_space_;
  AVColorRange color_range_;
  AVColorPrimaries color_primaries_;
  AVColorTransferCharacteristic color_trc_;
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(12, 4, 102)
  AVChromaLocation chroma_location_;
#endif
  AVRational sample_aspect_ratio_;
  AVRational time_base_;

  AVFilterContext* buffersrc_ctx_;
  AVFilterContext* buffersink_ctx_;
  AVFilterGraph* filter_graph_;

  DynamicRange dynamic_range_;
  bool force_sdr_output_metadata_{false};

  CropState crop_{};
  CropState pending_crop_{};
  mutable std::mutex pending_crop_mutex_;

  std::atomic_bool filter_changed_{false};
  std::atomic<int> filter_generation_{0};
};
