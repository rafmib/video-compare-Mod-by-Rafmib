#include "video_filterer.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#include "ffmpeg.h"
#include "frame_metadata.h"
#include "string_utils.h"
#include "tone_map.h"
#include "video_filter_context.h"
#include "video_filter_state.h"
#include "video_filterer_classify.h"
extern "C" {
#include <libavutil/pixdesc.h>
}

static constexpr char VIDEO_FILTER_GROUP_DELIMITER = '|';

static bool get_content_light_metadata_from_frame(const AVFrame* frame, unsigned* max_cll, unsigned* max_fall) {
  if (max_cll != nullptr) {
    *max_cll = 0;
  }
  if (max_fall != nullptr) {
    *max_fall = 0;
  }

  if (frame == nullptr) {
    return false;
  }
  AVFrameSideData* frame_side_data = av_frame_get_side_data(frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);

  if (frame_side_data != nullptr && static_cast<size_t>(frame_side_data->size) >= sizeof(AVContentLightMetadata)) {
    const AVContentLightMetadata* cll_metadata = reinterpret_cast<const AVContentLightMetadata*>(frame_side_data->data);

    if (max_cll != nullptr) {
      *max_cll = cll_metadata->MaxCLL;
    }
    if (max_fall != nullptr) {
      *max_fall = cll_metadata->MaxFALL;
    }
    return cll_metadata->MaxCLL > 0 || cll_metadata->MaxFALL > 0;
  }

  return false;
}

static bool is_hdr_dynamic_range(const DynamicRange dynamic_range) {
  return dynamic_range != DynamicRange::SDR;
}

static const char* dynamic_range_name(const DynamicRange dynamic_range) {
  switch (dynamic_range) {
    case DynamicRange::PQ_HDR:
      return "PQ HDR";
    case DynamicRange::HLG_HDR:
      return "HLG HDR";
    case DynamicRange::HDR10Plus:
      return "HDR10+";
    case DynamicRange::DolbyVision:
      return "Dolby Vision";
    case DynamicRange::UnknownHDR:
      return "unknown HDR";
    case DynamicRange::SDR:
    default:
      return "SDR";
  }
}

static int dynamic_range_priority(const DynamicRange dynamic_range) {
  switch (dynamic_range) {
    case DynamicRange::DolbyVision:
      return 5;
    case DynamicRange::HDR10Plus:
      return 4;
    case DynamicRange::PQ_HDR:
      return 3;
    case DynamicRange::HLG_HDR:
      return 2;
    case DynamicRange::UnknownHDR:
      return 1;
    case DynamicRange::SDR:
    default:
      return 0;
  }
}

static DynamicRange more_specific_dynamic_range(const DynamicRange current, const DynamicRange candidate) {
  return dynamic_range_priority(candidate) > dynamic_range_priority(current) ? candidate : current;
}

static DynamicRange dynamic_range_from_av_transfer(const AVColorTransferCharacteristic color_trc) {
  switch (color_trc) {
    case AVCOL_TRC_SMPTE2084:
      return DynamicRange::PQ_HDR;
    case AVCOL_TRC_ARIB_STD_B67:
      return DynamicRange::HLG_HDR;
    default:
      return DynamicRange::SDR;
  }
}

static bool has_frame_side_data(const AVFrame* frame, const AVFrameSideDataType type) {
  return frame != nullptr && av_frame_get_side_data(frame, type) != nullptr;
}

static DynamicRange detect_stream_dynamic_range(const Demuxer* demuxer, const DynamicRange base_dynamic_range, const bool user_overrode_transfer) {
  if (user_overrode_transfer) {
    return base_dynamic_range;
  }

  DynamicRange detected = base_dynamic_range;

  if (demuxer->has_video_stream_packet_side_data(AV_PKT_DATA_DOVI_CONF)) {
    detected = more_specific_dynamic_range(detected, DynamicRange::DolbyVision);
  }
  if (demuxer->has_video_stream_packet_side_data(AV_PKT_DATA_DYNAMIC_HDR10_PLUS)) {
    detected = more_specific_dynamic_range(detected, DynamicRange::HDR10Plus);
  }
  if (demuxer->has_video_stream_packet_side_data(AV_PKT_DATA_MASTERING_DISPLAY_METADATA) || demuxer->has_video_stream_packet_side_data(AV_PKT_DATA_CONTENT_LIGHT_LEVEL)) {
    detected = more_specific_dynamic_range(detected, DynamicRange::UnknownHDR);
  }

  return detected;
}

static DynamicRange detect_frame_dynamic_range(const AVFrame* frame, const DynamicRange base_dynamic_range) {
  if (frame == nullptr) {
    return base_dynamic_range;
  }

  DynamicRange detected = more_specific_dynamic_range(base_dynamic_range, dynamic_range_from_av_transfer(static_cast<AVColorTransferCharacteristic>(frame->color_trc)));

  if (has_frame_side_data(frame, AV_FRAME_DATA_DOVI_METADATA) || has_frame_side_data(frame, AV_FRAME_DATA_DOVI_RPU_BUFFER)) {
    detected = more_specific_dynamic_range(detected, DynamicRange::DolbyVision);
  }
  if (has_frame_side_data(frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS)) {
    detected = more_specific_dynamic_range(detected, DynamicRange::HDR10Plus);
  }
  if (has_frame_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA) || has_frame_side_data(frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL)) {
    detected = more_specific_dynamic_range(detected, DynamicRange::UnknownHDR);
  }

  return detected;
}

static std::string sdr_output_setparams_filter() {
  // the normalised output keeps a BT.709 / BT.1886 display transfer, like the BT.709 passthrough path (see configure_tone_mapping_filters)
  return "setparams=colorspace=bt709:range=pc:color_primaries=bt709:color_trc=bt709";
}

static bool is_sdr_bt709_like(const AVColorSpace color_space, const AVColorPrimaries color_primaries, const AVColorTransferCharacteristic color_trc) {
  const bool matrix_ok = color_space == AVCOL_SPC_BT709 || color_space == AVCOL_SPC_UNSPECIFIED;
  const bool primaries_ok = color_primaries == AVCOL_PRI_BT709 || color_primaries == AVCOL_PRI_UNSPECIFIED;
  const bool transfer_ok = color_trc == AVCOL_TRC_BT709 || color_trc == AVCOL_TRC_IEC61966_2_1 || color_trc == AVCOL_TRC_UNSPECIFIED;
  return matrix_ok && primaries_ok && transfer_ok;
}

// Primaries implied by a matrix and a picture height when the stream does not tag them (consistent with the untagged matrix rule:
// HD -> BT.709, SD -> BT.601; SD 625-line (576p) -> EBU / BT.470BG primaries, other SD (525-line) -> SMPTE 170M / SMPTE-C).
// The FCC matrix is resolved by size too: its NTSC-1953 primaries have an illuminant C white that zimg would shift to D65, so neutral greys would no longer be neutral.
static AVColorPrimaries assumed_sdr_primaries(const AVColorSpace matrix, const int height) {
  switch (matrix) {
    case AVCOL_SPC_BT709:
      return AVCOL_PRI_BT709;
    case AVCOL_SPC_BT470BG:
      return AVCOL_PRI_BT470BG;
    case AVCOL_SPC_SMPTE170M:
      return height >= 576 ? AVCOL_PRI_BT470BG : AVCOL_PRI_SMPTE170M;
    case AVCOL_SPC_SMPTE240M:
      return AVCOL_PRI_SMPTE240M;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
      return AVCOL_PRI_BT2020;
    default:
      break;
  }
  if (height > 576) {
    return AVCOL_PRI_BT709;
  }
  return height == 576 ? AVCOL_PRI_BT470BG : AVCOL_PRI_SMPTE170M;
}

// SDR transfers that zimg handles as the BT.709 / BT.1886 curve (or that are the same curve to within the signal precision).
static bool is_bt709_equivalent_trc(const AVColorTransferCharacteristic trc) {
  return trc == AVCOL_TRC_BT709 || trc == AVCOL_TRC_SMPTE170M || trc == AVCOL_TRC_BT2020_10 || trc == AVCOL_TRC_BT2020_12 || trc == AVCOL_TRC_UNSPECIFIED;
}

VideoFilterer::VideoFilterer(const Side& side,
                             const Demuxer* demuxer,
                             const VideoDecoder* video_decoder,
                             std::shared_ptr<const ToneMapState> tone_state,
                             const std::string& custom_video_filters,
                             const std::string& custom_color_space,
                             const std::string& custom_color_range,
                             const std::string& custom_color_primaries,
                             const std::string& custom_color_trc,
                             const VideoFilterContext* video_filter_context,
                             const bool disable_auto_filters)
    : SideAware(side),
      demuxer_(demuxer),
      video_decoder_(video_decoder),
      tone_state_(std::move(tone_state)),
      user_overrode_color_trc_(!custom_color_trc.empty()),
      dolby_vision_profile_(demuxer->dolby_vision_profile()),
      width_(video_decoder->width()),
      height_(video_decoder->height()),
      crop_space_width_(std::max(1, static_cast<int>(video_decoder->width()))),
      crop_space_height_(std::max(1, static_cast<int>(video_decoder->height()))),
      pixel_format_(video_decoder->pixel_format()),
      color_space_(video_decoder->color_space()),
      color_range_(video_decoder->color_range()),
      color_primaries_(video_decoder->color_primaries()),
      color_trc_(video_decoder->color_trc()),
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(12, 4, 102)
      chroma_location_(video_decoder->codec_context()->chroma_sample_location),
#endif
      sample_aspect_ratio_(video_decoder->sample_aspect_ratio(demuxer_, true)),
      time_base_(demuxer_->time_base()) {
  ScopedLogSide scoped_log_side(side);
  // The SDR non-BT.709 normalisation follows the shared tone mode (on unless the mode is off), like the old 'auto' mode.
  sdr_normalization_enabled_ = tone_state_ == nullptr || tone_state_->get().mode != ToneMode::Off;
  pending_sdr_normalization_.store(sdr_normalization_enabled_, std::memory_order_relaxed);

  std::vector<std::string> pre_filters;

  // up to two filter groups are allowed ("pre" and "post"), if only a single group is specified it is assigned to the "post" group
  const std::vector<std::string> custom_filter_groups = string_split(custom_video_filters, VIDEO_FILTER_GROUP_DELIMITER);

  std::string custom_pre_filters, custom_post_filters;

  if (custom_filter_groups.size() == 2 || (custom_filter_groups.size() == 1 && custom_video_filters.back() == VIDEO_FILTER_GROUP_DELIMITER)) {
    custom_pre_filters = custom_filter_groups[0];

    if (custom_filter_groups.size() > 1) {
      custom_post_filters = custom_filter_groups[1];
    }
  } else if (custom_filter_groups.size() == 1) {
    custom_post_filters = custom_filter_groups[0];
  } else if (custom_filter_groups.size() > 2) {
    throw std::runtime_error("No more than 2 filter groups supported");
  }

  // custom pre-filtering can for example be used to override the color space, primaries and trc settings in case of incorrect metadata before any tone-mapping is performed
  // for example: 'setparams=colorspace=bt709|' (if not post-filtering is desired)
  if (!custom_pre_filters.empty()) {
    pre_filters.push_back(custom_pre_filters);
  }

  if (!disable_auto_filters) {
    // deinterlacing
    const bool this_is_interlaced = video_decoder->codec_context()->field_order != AV_FIELD_PROGRESSIVE && video_decoder->codec_context()->field_order != AV_FIELD_UNKNOWN;

    if (this_is_interlaced) {
      pre_filters.push_back("bwdif");
    }

    double this_frame_rate_dbl = av_q2d(demuxer->guess_frame_rate());
    double max_other_frame_rate_dbl = video_filter_context->get_max_frame_rate_excluding(side);

    if (this_is_interlaced) {
      this_frame_rate_dbl *= 2.0;
    }

    // stretch to display aspect ratio
    if (video_decoder->is_anamorphic(demuxer_)) {
      if (sample_aspect_ratio_.num > sample_aspect_ratio_.den) {
        pre_filters.push_back("scale=iw*sar:ih");
      } else {
        pre_filters.push_back("scale=iw:ih/sar");
      }
    }

    // harmonize the frame rate to the most frames per second
    if (this_frame_rate_dbl < (max_other_frame_rate_dbl * 0.9995)) {
      pre_filters.push_back(string_sprintf("fps=%.3f", max_other_frame_rate_dbl));
    }

    // rotation
    if (demuxer->rotation() == 90) {
      pre_filters.push_back("transpose=clock");
    } else if (demuxer->rotation() == 270) {
      pre_filters.push_back("transpose=cclock");
    } else if (demuxer->rotation() == 180) {
      pre_filters.push_back("hflip");
      pre_filters.push_back("vflip");
    } else if (demuxer->rotation() != 0) {
      pre_filters.push_back(string_sprintf("rotate=%d*PI/180", demuxer->rotation()));
    }
  }

  dynamic_range_ = detect_stream_dynamic_range(demuxer_, video_decoder->infer_dynamic_range(custom_color_trc), !custom_color_trc.empty());
  const bool is_hdr_trc = is_hdr_dynamic_range(dynamic_range_);
  // set color space and range (+ primaries and TRC if tone-mapping is required) if metadata is unspecified or pass any user-provided values
  // untagged matrix default: HDR (PQ/HLG) -> BT.2020 NCL, otherwise SD (height <= 576) -> BT.601 (smpte170m), otherwise BT.709
  const char* assumed_color_space = is_hdr_trc ? "bt2020nc" : (video_decoder->height() <= 576 ? "smpte170m" : "bt709");
  const char* assumed_color_space_label = is_hdr_trc ? "BT.2020 NCL" : (video_decoder->height() <= 576 ? "BT.601" : "Rec. 709");
  if (!disable_auto_filters || !custom_color_space.empty() || !custom_color_range.empty() || !custom_color_primaries.empty() || !custom_color_trc.empty()) {
    std::vector<std::string> notes, setparams_options;

    if ((video_decoder->color_space() == AVCOL_SPC_UNSPECIFIED) || !custom_color_space.empty()) {
      if (custom_color_space.empty()) {
        notes.push_back("'Color space' (colorspace)");
      }
      setparams_options.push_back("colorspace=" + (custom_color_space.empty() ? std::string(assumed_color_space) : custom_color_space));
    }
    if ((video_decoder->color_range() == AVCOL_RANGE_UNSPECIFIED) || !custom_color_range.empty()) {
      if (custom_color_range.empty()) {
        notes.push_back("'Color range' (range)");
      }
      setparams_options.push_back("range=" + (custom_color_range.empty() ? "tv" : custom_color_range));
    }
    if (!custom_color_primaries.empty()) {
      if (custom_color_primaries.empty()) {
        notes.push_back("'Color primaries' (color_primaries)");
      }
      setparams_options.push_back("color_primaries=" + (custom_color_primaries.empty() ? "bt709" : custom_color_primaries));
    }
    if (!custom_color_trc.empty()) {
      if (custom_color_trc.empty()) {
        notes.push_back("'Transfer characteristics' (color_trc)");
      }
      setparams_options.push_back("color_trc=" + (custom_color_trc.empty() ? "bt709" : custom_color_trc));
    }

    if (!notes.empty()) {
      log_warning(string_sprintf("Metadata is missing for %s; assuming limited range %s. It is recommended to manually set the missing properties to their correct values.", string_join(notes, ", ").c_str(), assumed_color_space_label));
    }
    if (!setparams_options.empty()) {
      pre_filters.push_back(string_sprintf("setparams=%s", string_join(setparams_options, ":").c_str()));
    }
  }

  custom_color_space_given_ = !custom_color_space.empty();
  custom_color_range_given_ = !custom_color_range.empty();
  custom_color_primaries_given_ = !custom_color_primaries.empty();

  pre_filter_description_ = string_join(pre_filters, ",");
  custom_post_filters_ = custom_post_filters;
  configure_tone_mapping_filters();

  init();
}

VideoFilterer::~VideoFilterer() {
  free();
}

void VideoFilterer::rebuild_post_filter_description() {
  std::vector<std::string> post_filters;

  if (!tone_mapping_post_filter_description_.empty()) {
    post_filters.push_back(tone_mapping_post_filter_description_);
  }
  if (!custom_post_filters_.empty()) {
    post_filters.push_back(custom_post_filters_);
  }

  post_filter_description_ = string_join(post_filters, ",");
}

void VideoFilterer::configure_tone_mapping_filters() {
  // HDR (PQ/HLG) frames leave the filter graph untouched, with their transfer tag and BT.2020 matrix: the shared display
  // transform runs in FormatConverter, identically for every side, and never reads per-file HDR side data.
  tone_mapping_post_filter_description_.clear();
  force_sdr_output_metadata_ = false;
  dolby_vision_p5_libplacebo_ = false;

  const bool is_hdr = is_hdr_dynamic_range(dynamic_range_);

  if (dolby_vision_profile_ == 5) {
    // Profile 5 is IPT-PQ-c2: without its RPU the colours are wrong. libplacebo applies the RPU and outputs PQ BT.2020
    // (an HDR10-equivalent signal) without tone mapping; the shared transform then maps it like any HDR10 side.
    if (avfilter_get_by_name("libplacebo") != nullptr) {
      tone_mapping_post_filter_description_ =
          "libplacebo=apply_dolbyvision=1:tonemapping=clip:gamut_mode=clip:peak_detect=0:contrast_recovery=0:apply_filmgrain=0:"
          "colorspace=bt2020nc:color_primaries=bt2020:color_trc=smpte2084:range=tv:format=yuv444p16le";
      dolby_vision_p5_libplacebo_ = true;
      log_info("Dolby Vision profile 5: libplacebo applies the RPU (no tone mapping) to PQ BT.2020, then the shared display transform.");
    } else {
      log_warning("Dolby Vision profile 5 needs the libplacebo filter (Vulkan) to apply its RPU; it is missing, so the colours of this side are wrong.");
    }
  } else if (!is_hdr && sdr_normalization_enabled_ && !is_sdr_bt709_like(color_space_, color_primaries_, color_trc_)) {
    if (avfilter_get_by_name("zscale")) {
      // Convert the matrix and the primaries to BT.709 and keep the BT.709 / BT.1886 display transfer in and out (zimg's "709" transfer is the
      // BT.1886 curve, V = L^(1/2.4)): an identity for neutral greys, so a grey ramp reads the same as on the BT.709 passthrough path, which
      // shows the R'G'B' codes untouched. The input is pinned explicitly where the stream leaves a property unspecified, because zimg fails
      // with "no path between colorspaces" when the input primaries or transfer are unknown while the output asks for explicit ones.
      // The output is asked as 16-bit planar RGB (zscale does the matrix itself, exact to 0.002 code against a float reference); a bare "format=rgb48"
      // made ffmpeg keep a Y'CbCr output in the source bit depth (8-bit) and let swscale finish the job, which cost up to 1.6 codes.
      std::vector<std::string> input_options;
      const AVColorSpace effective_matrix = color_space_ != AVCOL_SPC_UNSPECIFIED ? color_space_ : (height_ <= 576 ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_BT709);
      if (color_space_ == AVCOL_SPC_UNSPECIFIED && !custom_color_space_given_) {
        input_options.push_back(string_sprintf("min=%d", static_cast<int>(effective_matrix)));
      }
      if (color_range_ == AVCOL_RANGE_UNSPECIFIED && !custom_color_range_given_) {
        input_options.push_back("rin=limited");
      }
      if (color_primaries_ == AVCOL_PRI_UNSPECIFIED && !custom_color_primaries_given_) {
        input_options.push_back(string_sprintf("pin=%d", static_cast<int>(assumed_sdr_primaries(effective_matrix, height_))));
      }
      // always pinned: every SDR transfer is read as BT.709 / BT.1886 (display-referred, like the passthrough path)
      input_options.push_back("tin=bt709");
      if (!is_bt709_equivalent_trc(color_trc_)) {
        const char* trc_name = av_color_transfer_name(color_trc_);
        log_info(string_sprintf("SDR transfer '%s' is not handled by zimg as such; assuming BT.709 / BT.1886 for the colour normalisation.", trc_name != nullptr ? trc_name : "unknown"));
      }
      tone_mapping_post_filter_description_ =
          "zscale=" + string_join(input_options, ":") + ":p=bt709:t=bt709:r=full,format=gbrp16le,format=rgb48le," + sdr_output_setparams_filter();
      force_sdr_output_metadata_ = true;
      log_info("SDR color conversion path selected: zscale SDR to BT.709 primaries and matrix, BT.709/BT.1886 transfer kept.");
    } else {
      log_warning("zscale filter missing; SDR color conversion disabled.");
    }
  } else if (!is_hdr && sdr_normalization_enabled_) {
    log_info("SDR passthrough path selected.");
  } else if (is_hdr) {
    log_info(string_sprintf("%s detected; shared display transform (%s) applied after the format conversion, HDR side data ignored.", dynamic_range_name(dynamic_range_),
                            tone_state_ != nullptr ? tone_mode_label(tone_state_->get().mode) : "off"));
  }

  rebuild_post_filter_description();
}

void VideoFilterer::init() {
  filter_graph_ = avfilter_graph_alloc();

  int ret = init_filters();

  if (ret < 0 && dolby_vision_p5_libplacebo_) {
    log_warning("libplacebo (Vulkan) failed to initialize; Dolby Vision profile 5 is shown without its RPU, so the colours of this side are wrong.");
    free();

    dolby_vision_p5_libplacebo_ = false;
    tone_mapping_post_filter_description_.clear();
    rebuild_post_filter_description();

    filter_graph_ = avfilter_graph_alloc();
    ret = init_filters();
  }

  ffmpeg::check(ret);

  filter_generation_.fetch_add(1, std::memory_order_acq_rel);
}

void VideoFilterer::free() {
  interactive_crop_supported_ = false;
  avfilter_graph_free(&filter_graph_);
}

void VideoFilterer::reinit() {
  free();
  init();
}

int VideoFilterer::init_filters() {
  interactive_crop_supported_ = false;

  AVFilterInOut* outputs = avfilter_inout_alloc();
  AVFilterInOut* inputs = avfilter_inout_alloc();

  int ret = 0;

  if ((outputs == nullptr) || (inputs == nullptr) || (filter_graph_ == nullptr)) {
    ret = AVERROR(ENOMEM);
  } else {
    const int sample_aspect_ratio_den = FFMAX(sample_aspect_ratio_.den, 1);
    std::string args =
#if (LIBAVFILTER_VERSION_INT < AV_VERSION_INT(10, 1, 100))
        string_sprintf("video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d", width_, height_, pixel_format_, time_base_.num, time_base_.den, sample_aspect_ratio_.num, sample_aspect_ratio_den);
#else
        string_sprintf("video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d:colorspace=%d:range=%d", width_, height_, pixel_format_, time_base_.num, time_base_.den, sample_aspect_ratio_.num, sample_aspect_ratio_den, color_space_,
                       color_range_);
#endif

#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(12, 4, 102)
    // Keep chroma siting in the source link so filters can negotiate it on every rebuild.
    args += string_sprintf(":chroma_location=%d", chroma_location_);
#endif

    // buffer video source: the decoded frames go here
    const AVFilter* buffersrc = avfilter_get_by_name("buffer");

    ret = avfilter_graph_create_filter(&buffersrc_ctx_, buffersrc, "in", args.c_str(), nullptr, filter_graph_);
    if (ret < 0) {
      throw ffmpeg::Error{"Cannot create buffer source"};
    }

    // buffer video sink: terminate the filter chain
    const AVFilter* buffersink = avfilter_get_by_name("buffersink");

    ret = avfilter_graph_create_filter(&buffersink_ctx_, buffersink, "out", nullptr, nullptr, filter_graph_);
    if (ret < 0) {
      throw ffmpeg::Error{"Cannot create buffer sink"};
    }

    outputs->name = av_strdup("in");
    outputs->filter_ctx = buffersrc_ctx_;
    outputs->pad_idx = 0;
    outputs->next = nullptr;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = buffersink_ctx_;
    inputs->pad_idx = 0;
    inputs->next = nullptr;

    const std::string filters = resolved_filter_description();

    if ((ret = avfilter_graph_parse_ptr(filter_graph_, filters.c_str(), &inputs, &outputs, nullptr)) >= 0) {
      ret = avfilter_graph_config(filter_graph_, nullptr);
    }

    if (ret >= 0) {
      capture_crop_space_dimensions();
      capture_interactive_crop_support();
    }
  }

  avfilter_inout_free(&inputs);
  avfilter_inout_free(&outputs);

  return ret;
}

bool VideoFilterer::send(AVFrame* decoded_frame) {
  if (decoded_frame != nullptr) {
    bool must_reinit = false;
    unsigned frame_max_cll = 0;
    unsigned frame_max_fall = 0;

    if (get_content_light_metadata_from_frame(decoded_frame, &frame_max_cll, &frame_max_fall)) {
      latest_max_cll_ = frame_max_cll;
      latest_max_fall_ = frame_max_fall;
    }

    if (width_ != decoded_frame->width) {
      width_ = decoded_frame->width;
      must_reinit = true;
    }
    if (height_ != decoded_frame->height) {
      height_ = decoded_frame->height;
      must_reinit = true;
    }
    if (pixel_format_ != decoded_frame->format) {
      if (decoded_frame->format == AV_PIX_FMT_NONE) {
        throw ffmpeg::Error{"Decoded frame with invalid pixel format received"};
      }

      pixel_format_ = static_cast<AVPixelFormat>(decoded_frame->format);
      must_reinit = true;
    }
    if (color_space_ != decoded_frame->colorspace) {
      color_space_ = static_cast<AVColorSpace>(decoded_frame->colorspace);
      must_reinit = true;
    }
    if (color_range_ != decoded_frame->color_range) {
      color_range_ = static_cast<AVColorRange>(decoded_frame->color_range);
      must_reinit = true;
    }
    if (color_primaries_ != decoded_frame->color_primaries) {
      color_primaries_ = static_cast<AVColorPrimaries>(decoded_frame->color_primaries);
      must_reinit = true;
    }
    if (color_trc_ != decoded_frame->color_trc) {
      color_trc_ = static_cast<AVColorTransferCharacteristic>(decoded_frame->color_trc);
      must_reinit = true;
    }
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(12, 4, 102)
    if (chroma_location_ != decoded_frame->chroma_location) {
      chroma_location_ = decoded_frame->chroma_location;
      must_reinit = true;
    }
#endif
    if (decoded_frame->sample_aspect_ratio.num > 0 && decoded_frame->sample_aspect_ratio.den > 0) {
      AVRational new_sar = decoded_frame->sample_aspect_ratio;
      av_reduce(&new_sar.num, &new_sar.den, new_sar.num, new_sar.den, MAX_AVRATIONAL_REDUCE);

      if (av_cmp_q(new_sar, sample_aspect_ratio_) != 0) {
        sample_aspect_ratio_ = new_sar;
        must_reinit = true;
      }
    }

    if (!user_overrode_color_trc_) {
      const DynamicRange frame_dynamic_range = detect_frame_dynamic_range(decoded_frame, dynamic_range_);

      if (dynamic_range_priority(frame_dynamic_range) > dynamic_range_priority(dynamic_range_)) {
        log_info(string_sprintf("Frame metadata upgraded dynamic range detection from %s to %s.", dynamic_range_name(dynamic_range_), dynamic_range_name(frame_dynamic_range)));
        dynamic_range_ = frame_dynamic_range;
        configure_tone_mapping_filters();
        must_reinit = true;
      }
    }

    if (sdr_normalization_enabled_ && dolby_vision_profile_ != 5 && !is_hdr_dynamic_range(dynamic_range_) &&
        (must_reinit || (!is_sdr_bt709_like(color_space_, color_primaries_, color_trc_) && tone_mapping_post_filter_description_.empty()))) {
      // the pinned input of the SDR normalisation follows the stream properties, so rebuild it whenever they change
      const std::string previous_description = tone_mapping_post_filter_description_;
      configure_tone_mapping_filters();
      if (tone_mapping_post_filter_description_ != previous_description) {
        must_reinit = true;
      }
    }

    if (must_reinit) {
      mark_filter_changed();
      reinit();
    }
  }

  return av_buffersrc_add_frame_flags(buffersrc_ctx_, decoded_frame, AV_BUFFERSRC_FLAG_KEEP_REF) >= 0;
}

void VideoFilterer::close_src() {
  av_buffersrc_close(buffersrc_ctx_, video_decoder_->next_pts(), AV_BUFFERSRC_FLAG_PUSH);
}

bool VideoFilterer::receive(AVFrame* filtered_frame) {
  auto ret = av_buffersink_get_frame_flags(buffersink_ctx_, filtered_frame, 0);

  if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
    return false;
  }
  ffmpeg::check(ret);

  // convert PTS and duration to microseconds
  filtered_frame->pts = av_rescale_q(filtered_frame->pts, av_buffersink_get_time_base(buffersink_ctx_), AV_R_MICROSECONDS) - demuxer_->video_start_time();
  ffmpeg::frame_duration(filtered_frame) = av_rescale_q(ffmpeg::frame_duration(filtered_frame), time_base_, AV_R_MICROSECONDS);

  if (force_sdr_output_metadata_) {
    filtered_frame->colorspace = AVCOL_SPC_BT709;
    filtered_frame->color_range = AVCOL_RANGE_JPEG;
    filtered_frame->color_primaries = AVCOL_PRI_BT709;
    filtered_frame->color_trc = AVCOL_TRC_BT709;
  }

  FrameMetadata::set_filter_generation(filtered_frame, filter_generation_.load(std::memory_order_acquire));
  FrameMetadata::set_resolved_filters(filtered_frame, resolved_filter_description());

  unsigned frame_max_cll = 0;
  unsigned frame_max_fall = 0;
  if (!get_content_light_metadata_from_frame(filtered_frame, &frame_max_cll, &frame_max_fall)) {
    frame_max_cll = latest_max_cll_;
    frame_max_fall = latest_max_fall_;
  }
  if (frame_max_cll > 0) {
    av_dict_set(&filtered_frame->metadata, "content_light_max_cll", std::to_string(frame_max_cll).c_str(), 0);
  }
  if (frame_max_fall > 0) {
    av_dict_set(&filtered_frame->metadata, "content_light_max_fall", std::to_string(frame_max_fall).c_str(), 0);
  }

  return true;
}

std::string VideoFilterer::filter_description() const {
  return video_filter_state::compose_filters(pre_filter_description_, post_filter_description_, crop_.rect, crop_.enabled);
}

std::string VideoFilterer::resolved_filter_description() const {
  return filter_description();
}

size_t VideoFilterer::src_width() const {
  return buffersrc_ctx_->outputs[0]->w;
}

size_t VideoFilterer::src_height() const {
  return buffersrc_ctx_->outputs[0]->h;
}

AVPixelFormat VideoFilterer::src_pixel_format() const {
  return static_cast<AVPixelFormat>(buffersrc_ctx_->outputs[0]->format);
}

size_t VideoFilterer::dest_width() const {
  return buffersink_ctx_->inputs[0]->w;
}

size_t VideoFilterer::dest_height() const {
  return buffersink_ctx_->inputs[0]->h;
}

AVPixelFormat VideoFilterer::dest_pixel_format() const {
  return static_cast<AVPixelFormat>(buffersink_ctx_->inputs[0]->format);
}

void VideoFilterer::capture_crop_space_dimensions() {
  const std::pair<int, int> space = video_filter_state::crop_space_from_configured_chain(buffersrc_ctx_, buffersink_ctx_, video_filter_state::count_linear_filter_instances(pre_filter_description_), width_, height_);
  crop_space_width_ = space.first;
  crop_space_height_ = space.second;
}

std::pair<int, int> VideoFilterer::crop_space_dimensions() const {
  return {crop_space_width_, crop_space_height_};
}

void VideoFilterer::capture_interactive_crop_support() {
  interactive_crop_supported_ = video_filterer_detail::interactive_crop_supported_from_configured_chain(buffersrc_ctx_, buffersink_ctx_, video_filter_state::count_linear_filter_instances(pre_filter_description_), crop_.enabled);
}

bool VideoFilterer::interactive_crop_supported() const {
  return interactive_crop_supported_;
}

void VideoFilterer::mark_filter_changed() {
  filter_changed_.store(true, std::memory_order_release);
}

bool VideoFilterer::set_crop_rect(const CropRect* rect) {
  return set_crop_state(video_filter_state::crop_state_from_rect(rect));
}

bool VideoFilterer::set_crop_state(const CropState& state) {
  const CropState next = video_filter_state::copied_crop_state(state);

  std::lock_guard<std::mutex> lock(pending_crop_mutex_);
  if (video_filter_state::crop_states_equal(pending_crop_, next)) {
    return false;
  }
  pending_crop_ = next;

  mark_filter_changed();
  return true;
}

bool VideoFilterer::sync_tone_state() {
  const bool enabled = tone_state_ == nullptr || tone_state_->get().mode != ToneMode::Off;
  if (pending_sdr_normalization_.exchange(enabled, std::memory_order_acq_rel) == enabled) {
    return false;
  }
  mark_filter_changed();
  // only an SDR non-BT.709 side has something in its graph that depends on the mode
  return !is_hdr_dynamic_range(dynamic_range_) && !is_sdr_bt709_like(color_space_, color_primaries_, color_trc_);
}

bool VideoFilterer::is_hdr() const {
  return is_hdr_dynamic_range(dynamic_range_);
}

bool VideoFilterer::is_dolby_vision_profile5() const {
  return dolby_vision_profile_ == 5;
}

bool VideoFilterer::dolby_vision_profile5_unconverted() const {
  return dolby_vision_profile_ == 5 && !dolby_vision_p5_libplacebo_;
}

CropState VideoFilterer::crop_state() const {
  std::lock_guard<std::mutex> lock(pending_crop_mutex_);
  return pending_crop_;
}

bool VideoFilterer::consume_filter_change() {
  const bool changed = filter_changed_.exchange(false, std::memory_order_acq_rel);
  if (!changed) {
    return false;
  }

  CropState snapshot;
  {
    std::lock_guard<std::mutex> lock(pending_crop_mutex_);
    snapshot = pending_crop_;
  }
  crop_ = snapshot;

  const bool sdr_normalization = pending_sdr_normalization_.load(std::memory_order_acquire);
  if (sdr_normalization != sdr_normalization_enabled_) {
    sdr_normalization_enabled_ = sdr_normalization;
    configure_tone_mapping_filters();
  }

  return true;
}
