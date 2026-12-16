#include "auto_crop_detector.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <regex>
#include <stdexcept>
#include <vector>
#include "ffmpeg.h"
#include "filtered_logger.h"
#include "side_aware_logger.h"
#include "string_utils.h"
extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/hwcontext.h>
#include <libavutil/log.h>
}

static constexpr int AUTO_CROP_SAMPLE_FRAMES = 48;
static constexpr int AUTO_CROP_CROPDETECT_LIMIT = 24;
static constexpr int AUTO_CROP_CROPDETECT_ROUND = 2;
static constexpr int AUTO_CROP_MAX_PACKETS_PER_SAMPLE = 2000;

static bool user_filter_contains_crop(const std::string& filters) {
  if (filters.empty()) {
    return false;
  }

  static const std::regex crop_filter_re("(^|[\\[,;|])\\s*crop(@[A-Za-z0-9_]+)?\\s*(=|[,;\\]]|$)", std::regex_constants::icase);
  return std::regex_search(filters, crop_filter_re);
}

static std::string cropdetect_filter_chain() {
  return string_sprintf("scale=in_range=limited:out_range=full,format=yuv420p,cropdetect=limit=%d:round=%d:reset=0", AUTO_CROP_CROPDETECT_LIMIT, AUTO_CROP_CROPDETECT_ROUND);
}

static std::vector<double> choose_cropdetect_sample_seconds(const double duration_seconds) {
  std::vector<double> samples;

  auto add_if_valid = [&](const double sample_seconds) {
    if (sample_seconds >= 0.0 && sample_seconds < duration_seconds) {
      samples.push_back(sample_seconds);
    }
  };

  if (duration_seconds > 900.0) {
    add_if_valid(std::round(duration_seconds * 0.20));
    add_if_valid(std::round(duration_seconds * 0.50));
    add_if_valid(std::round(duration_seconds * 0.80));
  } else {
    add_if_valid(120.0);
    add_if_valid(300.0);
    add_if_valid(600.0);
  }

  if (samples.empty()) {
    samples.push_back(duration_seconds > 1.0 ? duration_seconds * 0.5 : 0.0);
  }

  std::sort(samples.begin(), samples.end());
  samples.erase(std::unique(samples.begin(), samples.end()), samples.end());

  return samples;
}

class ScopedCropDetectLogger {
 public:
  ScopedCropDetectLogger() {
    FilteredLogger::instance().install("crop=([0-9]+:[0-9]+:[0-9]+:[0-9]+)");
  }

  ~ScopedCropDetectLogger() {
    av_log_set_callback(sa_av_log_callback);
  }
};

class CropDetectFilterGraph {
 public:
  CropDetectFilterGraph(const Side& side, Demuxer* demuxer) : side_(side), demuxer_(demuxer) {}

  ~CropDetectFilterGraph() {
    avfilter_graph_free(&filter_graph_);
  }

  void send(AVFrame* frame) {
    if (filter_graph_ == nullptr) {
      init(frame);
    }

    ffmpeg::check(av_buffersrc_add_frame_flags(buffersrc_ctx_, frame, AV_BUFFERSRC_FLAG_KEEP_REF));
    drain();
  }

 private:
  void init(const AVFrame* frame) {
    if (frame == nullptr || frame->width <= 0 || frame->height <= 0 || frame->format == AV_PIX_FMT_NONE) {
      throw ffmpeg::Error{"Cannot initialize auto-crop cropdetect graph from invalid frame"};
    }

    filter_graph_ = avfilter_graph_alloc();
    if (filter_graph_ == nullptr) {
      throw ffmpeg::Error{"Cannot allocate auto-crop cropdetect graph"};
    }

    AVRational sample_aspect_ratio = frame->sample_aspect_ratio;
    if (sample_aspect_ratio.num <= 0 || sample_aspect_ratio.den <= 0) {
      sample_aspect_ratio = demuxer_->sample_aspect_ratio(const_cast<AVFrame*>(frame));
    }
    if (sample_aspect_ratio.den <= 0) {
      sample_aspect_ratio.den = 1;
    }

    const AVRational time_base = demuxer_->time_base();
    const std::string args =
#if (LIBAVFILTER_VERSION_INT < AV_VERSION_INT(10, 1, 100))
        string_sprintf("video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d", frame->width, frame->height, frame->format, time_base.num, time_base.den, sample_aspect_ratio.num, sample_aspect_ratio.den);
#else
        string_sprintf("video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d:colorspace=%d:range=%d",
                       frame->width,
                       frame->height,
                       frame->format,
                       time_base.num,
                       time_base.den,
                       sample_aspect_ratio.num,
                       sample_aspect_ratio.den,
                       frame->colorspace,
                       frame->color_range);
#endif

    const AVFilter* buffersrc = avfilter_get_by_name("buffer");
    const AVFilter* buffersink = avfilter_get_by_name("buffersink");
    if (buffersrc == nullptr || buffersink == nullptr) {
      throw ffmpeg::Error{"Cannot find buffer filters for auto-crop cropdetect graph"};
    }

    ffmpeg::check(avfilter_graph_create_filter(&buffersrc_ctx_, buffersrc, "in", args.c_str(), nullptr, filter_graph_));
    ffmpeg::check(avfilter_graph_create_filter(&buffersink_ctx_, buffersink, "out", nullptr, nullptr, filter_graph_));

    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs = avfilter_inout_alloc();
    if (outputs == nullptr || inputs == nullptr) {
      avfilter_inout_free(&outputs);
      avfilter_inout_free(&inputs);
      throw ffmpeg::Error{"Cannot allocate auto-crop cropdetect graph endpoints"};
    }

    outputs->name = av_strdup("in");
    outputs->filter_ctx = buffersrc_ctx_;
    outputs->pad_idx = 0;
    outputs->next = nullptr;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = buffersink_ctx_;
    inputs->pad_idx = 0;
    inputs->next = nullptr;

    const std::string filters = cropdetect_filter_chain();
    int ret = avfilter_graph_parse_ptr(filter_graph_, filters.c_str(), &inputs, &outputs, nullptr);
    if (ret >= 0) {
      ret = avfilter_graph_config(filter_graph_, nullptr);
    }

    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);
    ffmpeg::check(ret);
  }

  void drain() {
    while (true) {
      AVFrame* filtered_frame = av_frame_alloc();
      if (filtered_frame == nullptr) {
        throw ffmpeg::Error{"Cannot allocate auto-crop cropdetect output frame"};
      }

      const int ret = av_buffersink_get_frame_flags(buffersink_ctx_, filtered_frame, 0);
      av_frame_free(&filtered_frame);

      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        return;
      }
      ffmpeg::check(ret);
    }
  }

  const Side side_;
  Demuxer* demuxer_{nullptr};
  AVFilterGraph* filter_graph_{nullptr};
  AVFilterContext* buffersrc_ctx_{nullptr};
  AVFilterContext* buffersink_ctx_{nullptr};
};

static std::vector<std::string> extract_cropdetect_candidates(const std::string& logs) {
  std::vector<std::string> candidates;
  static const std::regex crop_re("crop=([0-9]+:[0-9]+:[0-9]+:[0-9]+)");

  for (auto it = std::sregex_iterator(logs.begin(), logs.end(), crop_re); it != std::sregex_iterator(); ++it) {
    candidates.push_back("crop=" + (*it)[1].str());
  }

  return candidates;
}

static bool process_cropdetect_packet(Demuxer& demuxer, VideoDecoder& decoder, AVPacket* packet, CropDetectFilterGraph& filter_graph, int* decoded_frames) {
  const int decoded_before = *decoded_frames;
  const bool sent = decoder.send(packet);

  while (*decoded_frames < AUTO_CROP_SAMPLE_FRAMES) {
    AVFrame* decoded_frame = av_frame_alloc();
    if (decoded_frame == nullptr) {
      throw ffmpeg::Error{"Cannot allocate auto-crop decoded frame"};
    }

    if (!decoder.receive(decoded_frame, &demuxer)) {
      av_frame_free(&decoded_frame);
      break;
    }

    AVFrame* frame_for_filtering = decoded_frame;
    AVFrame* sw_frame = nullptr;
    if (decoded_frame->format == decoder.hw_pixel_format()) {
      sw_frame = av_frame_alloc();
      if (sw_frame == nullptr) {
        av_frame_free(&decoded_frame);
        throw ffmpeg::Error{"Cannot allocate auto-crop software frame"};
      }
      ffmpeg::check(av_hwframe_transfer_data(sw_frame, decoded_frame, 0));
      ffmpeg::check(av_frame_copy_props(sw_frame, decoded_frame));
      frame_for_filtering = sw_frame;
    }

    filter_graph.send(frame_for_filtering);
    ++(*decoded_frames);

    av_frame_free(&sw_frame);
    av_frame_free(&decoded_frame);
  }

  return packet == nullptr ? sent : (sent || (*decoded_frames == decoded_before));
}

static void run_cropdetect_sample(const InputVideo& input, const Side& side, const double sample_seconds, std::map<std::string, int>* candidate_counts) {
  Demuxer demuxer(side, input.demuxer, input.file_name, nullptr, nullptr);
  VideoDecoder decoder(side, input.decoder, input.hw_accel_spec, demuxer.video_codec_parameters(), UNSET_PEAK_LUMINANCE, nullptr, nullptr);
  CropDetectFilterGraph filter_graph(side, &demuxer);

  if (sample_seconds > 0.0) {
    demuxer.seek(static_cast<float>(sample_seconds), true);
    decoder.flush();
  }

  FilteredLogger::instance().reset();

  int decoded_frames = 0;
  int packets_read = 0;
  bool reached_eof = false;
  while (decoded_frames < AUTO_CROP_SAMPLE_FRAMES && packets_read < AUTO_CROP_MAX_PACKETS_PER_SAMPLE && !reached_eof) {
    AVPacket* packet = av_packet_alloc();
    if (packet == nullptr) {
      throw ffmpeg::Error{"Cannot allocate auto-crop packet"};
    }

    if (!demuxer(*packet)) {
      reached_eof = true;
      av_packet_free(&packet);
      while (decoded_frames < AUTO_CROP_SAMPLE_FRAMES && process_cropdetect_packet(demuxer, decoder, nullptr, filter_graph, &decoded_frames)) {
        ;
      }
      break;
    }

    ++packets_read;
    if (packet->stream_index == demuxer.video_stream_index()) {
      while (decoded_frames < AUTO_CROP_SAMPLE_FRAMES && !process_cropdetect_packet(demuxer, decoder, packet, filter_graph, &decoded_frames)) {
        ;
      }
    }

    av_packet_free(&packet);
  }

  const std::vector<std::string> candidates = extract_cropdetect_candidates(FilteredLogger::instance().get_buffered_logs());
  for (const auto& candidate : candidates) {
    ++(*candidate_counts)[candidate];
  }
}

static std::string select_best_cropdetect_candidate(const std::map<std::string, int>& candidate_counts) {
  std::string best_candidate;
  int best_count = 0;

  for (const auto& pair : candidate_counts) {
    if (pair.second > best_count) {
      best_candidate = pair.first;
      best_count = pair.second;
    }
  }

  return best_candidate;
}

static std::string detect_pixel_crop_filter(const InputVideo& input, const Side& side, const double duration_seconds) {
  const std::vector<double> samples = choose_cropdetect_sample_seconds(duration_seconds);
  std::map<std::string, int> candidate_counts;
  ScopedCropDetectLogger scoped_cropdetect_logger;

  for (const double sample_seconds : samples) {
    run_cropdetect_sample(input, side, sample_seconds, &candidate_counts);
  }

  return select_best_cropdetect_candidate(candidate_counts);
}

static AutoCropSideResult make_enabled_result(const std::string& filter, const std::string& reason) {
  AutoCropSideResult result;
  result.enabled = !filter.empty();
  result.filter = filter;
  result.reason = reason;
  return result;
}

static bool set_dimension_crop_if_possible(const VideoDecoder& left_decoder, const VideoDecoder& right_decoder, AutoCropResult* result) {
  const int left_width = static_cast<int>(left_decoder.width());
  const int left_height = static_cast<int>(left_decoder.height());
  const int right_width = static_cast<int>(right_decoder.width());
  const int right_height = static_cast<int>(right_decoder.height());

  auto set_crop = [&](const Side& side, const std::string& filter) {
    AutoCropSideResult& side_result = result->sides[side];
    if (side_result.reason == "user filters already contain crop") {
      return true;
    }
    side_result = make_enabled_result(filter, "dimension-based crop");
    return true;
  };

  if (left_width != right_width && left_height != right_height) {
    if (left_width > right_width && left_height > right_height) {
      const int width_diff = left_width - right_width;
      const int height_diff = left_height - right_height;
      return set_crop(LEFT, string_sprintf("crop=iw-%d:ih-%d:%d:%d", width_diff, height_diff, width_diff / 2, height_diff / 2));
    }
    if (right_width > left_width && right_height > left_height) {
      const int width_diff = right_width - left_width;
      const int height_diff = right_height - left_height;
      return set_crop(RIGHT, string_sprintf("crop=iw-%d:ih-%d:%d:%d", width_diff, height_diff, width_diff / 2, height_diff / 2));
    }
  }

  if (left_width == right_width && left_height != right_height) {
    if (left_height > right_height) {
      const int diff = left_height - right_height;
      return set_crop(LEFT, string_sprintf("crop=iw:ih-%d:0:%d", diff, diff / 2));
    }
    const int diff = right_height - left_height;
    return set_crop(RIGHT, string_sprintf("crop=iw:ih-%d:0:%d", diff, diff / 2));
  }

  if (left_height == right_height && left_width != right_width) {
    if (left_width > right_width) {
      const int diff = left_width - right_width;
      return set_crop(LEFT, string_sprintf("crop=iw-%d:ih:%d:0", diff, diff / 2));
    }
    const int diff = right_width - left_width;
    return set_crop(RIGHT, string_sprintf("crop=iw-%d:ih:%d:0", diff, diff / 2));
  }

  return false;
}

static bool same_decoded_dimensions(const VideoDecoder& left_decoder, const VideoDecoder& right_decoder) {
  return left_decoder.width() == right_decoder.width() && left_decoder.height() == right_decoder.height();
}

static const InputVideo& input_for_side(const VideoCompareConfig& config, const Side& side) {
  if (side.is_left()) {
    return config.left;
  }
  return config.right_videos.at(side.right_index());
}

AutoCropResult determine_auto_crop_filters(const VideoCompareConfig& config,
                                           const std::map<Side, std::unique_ptr<Demuxer>>& demuxers,
                                           const std::map<Side, std::unique_ptr<VideoDecoder>>& decoders) {
  AutoCropResult result;
  result.sides[LEFT] = AutoCropSideResult{};
  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    result.sides[Side::Right(i)] = AutoCropSideResult{};
  }

  if (config.auto_crop_mode == AutoCropMode::Off) {
    result.sides[LEFT].reason = "auto crop is off";
    for (auto& pair : result.sides) {
      if (pair.first.is_right()) {
        pair.second.reason = "auto crop is off";
      }
    }
    return result;
  }

  if (config.disable_auto_filters) {
    result.sides[LEFT].reason = "automatic filters are disabled";
    for (auto& pair : result.sides) {
      if (pair.first.is_right()) {
        pair.second.reason = "automatic filters are disabled";
      }
    }
    return result;
  }

  if (config.right_videos.size() != 1) {
    result.sides[LEFT].reason = "multi-right auto-crop is unsupported in version 1";
    for (auto& pair : result.sides) {
      if (pair.first.is_right()) {
        pair.second.reason = "multi-right auto-crop is unsupported in version 1";
      }
    }
    return result;
  }

  const Side right_side = RIGHT;
  if (user_filter_contains_crop(config.left.video_filters)) {
    result.sides[LEFT].reason = "user filters already contain crop";
  }
  if (user_filter_contains_crop(config.right_videos.front().video_filters)) {
    result.sides[right_side].reason = "user filters already contain crop";
  }

  const bool dimension_crop_applied = set_dimension_crop_if_possible(*decoders.at(LEFT), *decoders.at(right_side), &result);
  if (dimension_crop_applied || config.auto_crop_mode == AutoCropMode::Dimension) {
    return result;
  }

  if (same_decoded_dimensions(*decoders.at(LEFT), *decoders.at(right_side))) {
    for (auto& pair : result.sides) {
      if (pair.second.reason.empty()) {
        pair.second.reason = "same decoded dimensions; cropdetect skipped";
      }
    }
    return result;
  }

  for (const Side& side : {LEFT, right_side}) {
    AutoCropSideResult& side_result = result.sides[side];
    if (side_result.reason == "user filters already contain crop") {
      continue;
    }

    try {
      const double duration_seconds = demuxers.at(side)->duration() * AV_TIME_TO_SEC;
      const std::string filter = detect_pixel_crop_filter(input_for_side(config, side), side, duration_seconds);
      if (!filter.empty()) {
        side_result = make_enabled_result(filter, "cropdetect");
      } else {
        side_result.reason = "cropdetect found no crop";
      }
    } catch (const std::exception& e) {
      side_result.reason = "cropdetect failed: " + std::string(e.what());
      sa_log_warning(side, "Auto crop cropdetect failed: " + std::string(e.what()));
    }
  }

  return result;
}
