#include "video_compare.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <set>
#include <thread>
#include "auto_crop_detector.h"
#include "conversion_geometry.h"
#include "ffmpeg.h"
#include "frame_metadata.h"
#include "keyframe_navigation.h"
#include "perf_metrics.h"
#include "playback_navigation.h"
#include "playback_seek.h"
#include "playback_timing.h"
#include "scope_manager.h"
#include "scope_window.h"
#include "sdl_event_info.h"
#include "side_aware_logger.h"
#include "sorted_flat_deque.h"
#include "string_utils.h"
#include "version.h"
#include "video_filter_context.h"
#include "video_filter_state.h"
extern "C" {
#include <libavutil/dict.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
}

static constexpr size_t QUEUE_SIZE = 5;
static constexpr size_t DEFAULT_DECODED_FRAME_QUEUE_SIZE = QUEUE_SIZE;
static constexpr size_t DEFAULT_FILTERED_FRAME_QUEUE_SIZE = QUEUE_SIZE;
static constexpr size_t DEFAULT_CONVERTED_FRAME_QUEUE_SIZE = 2;
static constexpr size_t MAX_CONVERTED_FRAME_QUEUE_SIZE = QUEUE_SIZE;
static constexpr size_t DEFAULT_CONVERTED_FRAME_POOL_SIZE = 1;
// On-demand history is intended to keep the displayed frame only.  The
// pipeline queues must follow that contract as well; otherwise several UHD
// YUV/RGB frames remain resident even though the visible frame history has a
// capacity of one.
static constexpr size_t ON_DEMAND_PIPELINE_QUEUE_SIZE = 1;
static constexpr size_t ON_DEMAND_CONVERTED_FRAME_POOL_SIZE = 0;

static constexpr uint32_t SLEEP_PERIOD_MS = 10;
static constexpr uint32_t PIPELINE_IDLE_WAIT_MS = 50;

static constexpr uint32_t ONE_SECOND_US = 1000 * 1000;
static constexpr int64_t RESYNC_UPDATE_RATE_US = ONE_SECOND_US / 10;
static constexpr uint32_t NOMINAL_FPS_UPDATE_RATE_US = 1 * ONE_SECOND_US;

static const char VIDEO_FILTER_GROUP_DELIMITER_FOR_AUTO_CROP = '|';

static const char* auto_crop_mode_name(const AutoCropMode mode) {
  switch (mode) {
    case AutoCropMode::Off:
      return "off";
    case AutoCropMode::Dimension:
      return "dimension";
    case AutoCropMode::Auto:
      return "auto";
  }

  return "unknown";
}

static std::string merge_auto_crop_filter(const std::string& existing_filters, const std::string& auto_crop_filter) {
  if (auto_crop_filter.empty()) {
    return existing_filters;
  }
  if (existing_filters.empty()) {
    return auto_crop_filter;
  }

  const size_t delimiter_pos = existing_filters.find(VIDEO_FILTER_GROUP_DELIMITER_FOR_AUTO_CROP);
  if (delimiter_pos != std::string::npos) {
    const std::string pre_filters = existing_filters.substr(0, delimiter_pos);
    const std::string post_filters = existing_filters.substr(delimiter_pos + 1);
    return pre_filters + VIDEO_FILTER_GROUP_DELIMITER_FOR_AUTO_CROP + (post_filters.empty() ? auto_crop_filter : auto_crop_filter + "," + post_filters);
  }

  return auto_crop_filter + "," + existing_filters;
}

static bool env_flag_enabled(const char* name) {
  const char* v = std::getenv(name);
  if (v == nullptr) {
    return false;
  }
  return (v[0] == '1') || (v[0] == 'y') || (v[0] == 'Y') || (v[0] == 't') || (v[0] == 'T');
}

static size_t env_size_or_default(const char* name, const size_t default_value, const size_t min_value, const size_t max_value) {
  const char* v = std::getenv(name);
  if (v == nullptr || v[0] == '\0') {
    return default_value;
  }

  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(v, &end, 10);
  if (end == v || *end != '\0') {
    return default_value;
  }

  const size_t value = static_cast<size_t>(parsed);
  return std::min(max_value, std::max(min_value, value));
}

static auto avpacket_deleter = [](AVPacket* packet) {
  av_packet_unref(packet);
  delete packet;
};

static auto avframe_deleter = [](AVFrame* frame) { av_frame_free(&frame); };

static auto avframe_and_data_deleter = [](AVFrame* frame) {
  av_freep(&frame->data[0]);
  avframe_deleter(frame);
};

// Timing helpers are shared with upstream's unit-tested playback_timing.h.
using playback_timing::calculate_dynamic_time_shift;
using playback_timing::compute_frame_delay;
using playback_timing::compute_min_delta;
using playback_timing::duration_aligned_time_shift;
using playback_timing::is_behind;
using playback_timing::is_in_sync;
using playback_timing::normalized_delta;
using playback_timing::time_ms_to_av_time;

static constexpr const char* VIDEO_COMPARE_SYNC_PTS_METADATA = "video_compare_sync_pts";

static void set_sync_pts_metadata(AVFrame* frame, const int64_t sync_pts) {
  if (frame == nullptr) {
    return;
  }

  const std::string sync_pts_string = std::to_string(sync_pts);
  av_dict_set(&frame->metadata, VIDEO_COMPARE_SYNC_PTS_METADATA, sync_pts_string.c_str(), 0);
}

static inline std::pair<size_t, size_t> calculate_max_dest_dimensions(const std::map<Side, std::unique_ptr<VideoFilterer>>& video_filterers) {
  size_t max_w = 0;
  size_t max_h = 0;

  for (const auto& pair : video_filterers) {
    max_w = std::max(max_w, pair.second->dest_width());
    max_h = std::max(max_h, pair.second->dest_height());
  }

  return {max_w, max_h};
}

static inline std::pair<size_t, size_t> calculate_canvas_dimensions(const VideoCompareConfig& config, const std::map<Side, std::unique_ptr<VideoFilterer>>& video_filterers) {
  if (config.conversion_size.mode == ConversionSizeMode::Explicit) {
    return {static_cast<size_t>(config.conversion_size.width), static_cast<size_t>(config.conversion_size.height)};
  }

  return calculate_max_dest_dimensions(video_filterers);
}

static inline double calculate_shortest_duration_seconds(const std::map<Side, std::unique_ptr<Demuxer>>& demuxers) {
  double shortest = std::numeric_limits<double>::max();

  for (const auto& pair : demuxers) {
    shortest = std::min(shortest, pair.second->duration() * AV_TIME_TO_SEC);
  }

  return shortest;
}

struct SourceWindow {
  int64_t start_pts{0};
  double duration_seconds{0.0};
};

static SourceWindow calculate_common_source_window(const std::map<Side, std::unique_ptr<Demuxer>>& demuxers, const std::map<Side, int64_t>& source_start_pts) {
  SourceWindow window;
  int64_t end_pts = std::numeric_limits<int64_t>::max();
  bool has_bounded_end = false;

  for (const auto& pair : demuxers) {
    const auto source_start_it = source_start_pts.find(pair.first);
    const int64_t source_start = source_start_it != source_start_pts.end() ? source_start_it->second : 0;
    window.start_pts = std::max(window.start_pts, source_start);

    const int64_t duration = pair.second->duration();
    if (duration > 0) {
      end_pts = std::min(end_pts, source_start + duration);
      has_bounded_end = true;
    }
  }

  if (has_bounded_end && end_pts > window.start_pts) {
    window.duration_seconds = (end_pts - window.start_pts) * AV_TIME_TO_SEC;
  } else {
    window.duration_seconds = calculate_shortest_duration_seconds(demuxers);
  }

  return window;
}

static const char* seek_mode_name(const SeekMode mode) {
  switch (mode) {
    case SeekMode::Responsive:
      return "RESPONSIVE";
    case SeekMode::Legacy:
      return "LEGACY";
    default:
      return "UNKNOWN";
  }
}

static const char* seek_accuracy_name(const SeekAccuracy accuracy) {
  switch (accuracy) {
    case SeekAccuracy::Exact:
      return "EXACT";
    case SeekAccuracy::Hybrid:
      return "HYBRID";
    case SeekAccuracy::Keyframe:
      return "KEYFRAME";
    default:
      return "UNKNOWN";
  }
}

static SeekAccuracy cycle_seek_accuracy(const SeekAccuracy current, const int delta) {
  static const SeekAccuracy modes[] = {SeekAccuracy::Hybrid, SeekAccuracy::Exact, SeekAccuracy::Keyframe};
  constexpr int count = sizeof(modes) / sizeof(modes[0]);
  int index = 0;
  for (int i = 0; i < count; ++i) {
    if (modes[i] == current) {
      index = i;
      break;
    }
  }
  index = (index + delta) % count;
  if (index < 0) {
    index += count;
  }
  return modes[index];
}

static const int64_t NEAR_ZERO_TIME_SHIFT_THRESHOLD = time_ms_to_av_time(0.5);

static bool compare_av_dictionaries(AVDictionary* dict1, AVDictionary* dict2) {
  if (av_dict_count(dict1) != av_dict_count(dict2)) {
    return false;
  }

  AVDictionaryEntry* entry1 = nullptr;
  AVDictionaryEntry* entry2 = nullptr;

  while ((entry1 = av_dict_get(dict1, "", entry1, AV_DICT_IGNORE_SUFFIX))) {
    entry2 = av_dict_get(dict2, entry1->key, nullptr, 0);
    if (!entry2 || std::string(entry1->value) != std::string(entry2->value)) {
      return false;
    }
  }

  return true;
}

static bool produces_same_decoded_video(const VideoCompareConfig& config) {
  if (config.right_videos.empty()) {
    return false;
  }
  const auto matches_left_decode_source = [&](const InputVideo& right_video) {
    return (config.left.file_name == right_video.file_name) && (config.left.demuxer == right_video.demuxer) && (config.left.decoder == right_video.decoder) && (config.left.hw_accel_spec == right_video.hw_accel_spec) &&
           compare_av_dictionaries(config.left.demuxer_options, right_video.demuxer_options) && compare_av_dictionaries(config.left.decoder_options, right_video.decoder_options) &&
           compare_av_dictionaries(config.left.hw_accel_options, right_video.hw_accel_options);
  };

  return std::all_of(config.right_videos.begin(), config.right_videos.end(), matches_left_decode_source);
}

static inline AVPixelFormat determine_pixel_format(const bool use_10_bpc) {
  return use_10_bpc ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24;
}

static inline int determine_sws_flags(const bool fast) {
  // Not SWS_FAST_BILINEAR: on same-size 10-bit -> RGB24 conversions it stretches the picture horizontally
  // (0 at the left edge, about +0.5 px near the right edge), while 8-bit sources stay in place, which
  // misaligns a 10-bit encode against its 8-bit source.
  return fast ? SWS_BILINEAR : (SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND);
}

static inline bool use_fast_input_alignment(const VideoCompareConfig& config) {
  return config.fast_input_alignment;
}

static int64_t source_start_frame_to_pts(const Side& side, const Demuxer* demuxer, const InputVideo& input) {
  if (input.source_start_frame < 0) {
    return 0;
  }

  const AVRational frame_rate = demuxer->guess_frame_rate();
  if (frame_rate.num <= 0 || frame_rate.den <= 0) {
    throw std::logic_error{"Cannot use filename source frame hint for " + input.file_name + " because the frame rate could not be determined"};
  }

  const int64_t source_start_pts = av_rescale_q(input.source_start_frame, av_inv_q(frame_rate), AV_R_MICROSECONDS);
  sa_log_info(side, string_sprintf("Filename source start frame hint: F%lld -> %s", static_cast<long long>(input.source_start_frame), format_position(source_start_pts * AV_TIME_TO_SEC, true).c_str()));
  return source_start_pts;
}

static void sleep_for_ms(const uint32_t ms) {
  std::chrono::milliseconds sleep(ms);
  std::this_thread::sleep_for(sleep);
}

static constexpr int AUTO_SYNC_FRAME_WIDTH = 160;
static constexpr int AUTO_SYNC_FRAME_HEIGHT = 90;
static constexpr int AUTO_SYNC_BLOCK_WIDTH = 10;
static constexpr int AUTO_SYNC_BLOCK_HEIGHT = 10;
static constexpr int AUTO_SYNC_GRID_WIDTH = AUTO_SYNC_FRAME_WIDTH / AUTO_SYNC_BLOCK_WIDTH;
static constexpr int AUTO_SYNC_GRID_HEIGHT = AUTO_SYNC_FRAME_HEIGHT / AUTO_SYNC_BLOCK_HEIGHT;
static constexpr int AUTO_SYNC_FEATURE_COUNT = AUTO_SYNC_GRID_WIDTH * AUTO_SYNC_GRID_HEIGHT;
static constexpr int AUTO_SYNC_COARSE_SAMPLE_RATE = 2;
static constexpr int AUTO_SYNC_FINE_SAMPLE_RATE = 30;
static constexpr double AUTO_SYNC_WINDOW_SECONDS = 8.0;
static constexpr double AUTO_SYNC_MIN_ANALYSIS_POSITION_SECONDS = 30.0;
static constexpr double AUTO_SYNC_LOCAL_SEARCH_SECONDS = 10.0;
static constexpr double AUTO_SYNC_SEARCH_SECONDS = 60.0;
static constexpr double AUTO_SYNC_FINE_SEARCH_SECONDS = 1.5;
static constexpr double AUTO_SYNC_LOCAL_MAX_SCORE = 48.0;
static constexpr double AUTO_SYNC_LOCAL_MIN_CONFIDENCE_GAP = 0.005;
static constexpr double AUTO_SYNC_LOCAL_MAX_REFINEMENT_DELTA_SECONDS = 0.75;
static constexpr double AUTO_SYNC_LOCAL_STRONG_FINE_MAX_SCORE = 24.0;
static constexpr double AUTO_SYNC_LOCAL_STRONG_FINE_MIN_CONFIDENCE_GAP = 0.05;
static constexpr double AUTO_SYNC_DURATION_HINT_MAX_DELTA_SECONDS = 1.25;
static constexpr double AUTO_SYNC_PREROLL_FULL_DECODE_MARGIN_SECONDS = 1.0;
static constexpr int AUTO_SYNC_MAX_DECODER_THREADS = 8;

static int auto_sync_decoder_thread_count() {
  const size_t configured = env_size_or_default("VIDEO_COMPARE_AUTOSYNC_DECODER_THREADS", 0, 0, 64);
  if (configured > 0) {
    return static_cast<int>(configured);
  }
  // Two sync decoders can run concurrently (left and right fine windows), so
  // each takes at most half of the logical processors.
  const unsigned hardware_threads = std::thread::hardware_concurrency();
  return std::max(1, std::min(AUTO_SYNC_MAX_DECODER_THREADS, static_cast<int>(hardware_threads / 2)));
}

enum class AutoSyncPhase { Idle = 0, CoarseLeft, FineLeft, HintFineRight, HintFineMatch, LocalCoarseRight, LocalCoarseMatch, LocalFineRight, LocalFineMatch, WideCoarseRight, WideCoarseMatch, WideFineRight, WideFineMatch, Complete };

static const char* auto_sync_phase_name(const AutoSyncPhase phase) {
  switch (phase) {
    case AutoSyncPhase::CoarseLeft:
      return "coarse left";
    case AutoSyncPhase::LocalCoarseRight:
      return "local coarse right";
    case AutoSyncPhase::LocalCoarseMatch:
      return "local coarse match";
    case AutoSyncPhase::FineLeft:
      return "fine left";
    case AutoSyncPhase::HintFineRight:
      return "duration hint fine right";
    case AutoSyncPhase::HintFineMatch:
      return "duration hint fine match";
    case AutoSyncPhase::LocalFineRight:
      return "local fine right";
    case AutoSyncPhase::LocalFineMatch:
      return "local fine match";
    case AutoSyncPhase::WideCoarseRight:
      return "wide coarse right";
    case AutoSyncPhase::WideCoarseMatch:
      return "wide coarse match";
    case AutoSyncPhase::WideFineRight:
      return "wide fine right";
    case AutoSyncPhase::WideFineMatch:
      return "wide fine match";
    case AutoSyncPhase::Complete:
      return "complete";
    case AutoSyncPhase::Idle:
    default:
      return "starting";
  }
}

struct AutoSyncProgress {
  std::atomic<int> phase{static_cast<int>(AutoSyncPhase::Idle)};
  std::atomic<int> left_samples{0};
  std::atomic<int> right_samples{0};
  std::atomic<bool> cancel_requested{false};
};

struct AutoSyncFeature {
  int64_t pts{0};
  std::array<float, AUTO_SYNC_FEATURE_COUNT> values{};
};

struct AutoSyncSwsContext {
  SwsContext* value{nullptr};

  ~AutoSyncSwsContext() { sws_freeContext(value); }
};

enum class AutoSyncStage { None = 0, DurationHint, Local, Wide };

static const char* auto_sync_stage_name(const AutoSyncStage stage) {
  switch (stage) {
    case AutoSyncStage::DurationHint:
      return "duration hint";
    case AutoSyncStage::Local:
      return "local";
    case AutoSyncStage::Wide:
      return "wide";
    case AutoSyncStage::None:
    default:
      return "full";
  }
}

struct AutoSyncResult {
  bool valid{false};
  int64_t right_time_shift{0};
  double score{0.0};
  double confidence_gap{0.0};
  int left_samples{0};
  int right_samples{0};
  bool refined{false};
  bool search_edge_match{false};
  // -1 when the best candidate is the first one, +1 when it is the last one.
  int edge_side{0};
  bool duration_hint_accepted{false};
  bool local_search_accepted{false};
  bool wide_search_used{false};
  // Set when the best candidate still fails the basic confidence gates; the
  // caller reports it instead of applying it.
  bool uncertain{false};
  // Set when the fine window had to be re-centered on an edge result.
  bool recentered{false};
  AutoSyncStage selected_stage{AutoSyncStage::None};
};

static bool auto_sync_fine_match_strong(const AutoSyncResult& result) {
  return result.valid && result.refined && !result.search_edge_match && result.score <= AUTO_SYNC_LOCAL_STRONG_FINE_MAX_SCORE &&
         result.confidence_gap >= AUTO_SYNC_LOCAL_STRONG_FINE_MIN_CONFIDENCE_GAP;
}

static bool auto_sync_result_confident(const AutoSyncResult& result) {
  return result.valid && result.refined && !result.search_edge_match && result.score <= AUTO_SYNC_LOCAL_MAX_SCORE && result.confidence_gap >= AUTO_SYNC_LOCAL_MIN_CONFIDENCE_GAP;
}

// Orders refined candidates from different search stages. An edge match only
// proves the minimum lies at or beyond the window boundary, so any interior
// minimum ranks above it; otherwise the lower fingerprint RMSE wins.
static bool auto_sync_result_better(const AutoSyncResult& candidate, const AutoSyncResult& current) {
  if (!candidate.valid || !candidate.refined) {
    return false;
  }
  if (!current.valid || !current.refined) {
    return true;
  }
  if (candidate.search_edge_match != current.search_edge_match) {
    return !candidate.search_edge_match;
  }
  return candidate.score < current.score;
}

// An edge candidate means the minimum may lie beyond the searched range, unless
// that edge is the start or end of the right file: nothing exists beyond it.
static void clear_file_boundary_edge(AutoSyncResult* result, const int64_t window_start_pts, const int64_t window_end_pts, const int64_t input_duration_pts) {
  if (result == nullptr || !result->search_edge_match) {
    return;
  }
  const bool at_file_start = result->edge_side < 0 && window_start_pts <= 0;
  const bool at_file_end = result->edge_side > 0 && input_duration_pts > 0 && window_end_pts >= input_duration_pts;
  if (at_file_start || at_file_end) {
    result->search_edge_match = false;
    PerfMetrics::instance().increment_counter("autosync.file_boundary_edges");
  }
}

struct AutoSyncDecoderState {
  bool try_configured_decoder{false};
};

struct AutoSyncCoarseWindow {
  int64_t start_pts{0};
  int64_t end_pts{0};
  std::vector<AutoSyncFeature> features;
};

static bool auto_sync_cancel_requested(const std::shared_ptr<AutoSyncProgress>& progress) {
  return progress != nullptr && progress->cancel_requested.load(std::memory_order_relaxed);
}

static bool append_auto_sync_feature(const AVFrame* frame, const int64_t feature_pts, SwsContext** sws_context, std::vector<AutoSyncFeature>* features) {
  if (frame == nullptr || sws_context == nullptr || features == nullptr || feature_pts == AV_NOPTS_VALUE) {
    return false;
  }

  *sws_context = sws_getCachedContext(*sws_context,
                                      frame->width,
                                      frame->height,
                                      static_cast<AVPixelFormat>(frame->format),
                                      AUTO_SYNC_FRAME_WIDTH,
                                      AUTO_SYNC_FRAME_HEIGHT,
                                      AV_PIX_FMT_GRAY8,
                                      SWS_FAST_BILINEAR,
                                      nullptr,
                                      nullptr,
                                      nullptr);
  if (*sws_context == nullptr) {
    return false;
  }

  std::array<uint8_t, AUTO_SYNC_FRAME_WIDTH * AUTO_SYNC_FRAME_HEIGHT> gray{};
  uint8_t* dst_data[4] = {gray.data(), nullptr, nullptr, nullptr};
  int dst_linesize[4] = {AUTO_SYNC_FRAME_WIDTH, 0, 0, 0};

  const int scaled_height = sws_scale(*sws_context, frame->data, frame->linesize, 0, frame->height, dst_data, dst_linesize);
  if (scaled_height != AUTO_SYNC_FRAME_HEIGHT) {
    return false;
  }

  AutoSyncFeature feature;
  feature.pts = feature_pts;

  int feature_index = 0;
  for (int gy = 0; gy < AUTO_SYNC_GRID_HEIGHT; ++gy) {
    for (int gx = 0; gx < AUTO_SYNC_GRID_WIDTH; ++gx) {
      int sum = 0;
      for (int y = 0; y < AUTO_SYNC_BLOCK_HEIGHT; ++y) {
        const int row = gy * AUTO_SYNC_BLOCK_HEIGHT + y;
        const int col = gx * AUTO_SYNC_BLOCK_WIDTH;
        const uint8_t* p = gray.data() + row * AUTO_SYNC_FRAME_WIDTH + col;
        for (int x = 0; x < AUTO_SYNC_BLOCK_WIDTH; ++x) {
          sum += p[x];
        }
      }
      feature.values[feature_index++] = static_cast<float>(sum) / static_cast<float>(AUTO_SYNC_BLOCK_WIDTH * AUTO_SYNC_BLOCK_HEIGHT);
    }
  }

  features->push_back(feature);
  return true;
}

static std::vector<AutoSyncFeature> collect_auto_sync_features_once(const InputVideo& input,
                                                                    const Side& side,
                                                                    const int64_t requested_start_pts,
                                                                    const int64_t requested_duration_pts,
                                                                    const int sample_rate,
                                                                    const std::shared_ptr<AutoSyncProgress>& progress,
                                                                    const AutoSyncPhase phase,
                                                                    const bool discard_non_reference_frames,
                                                                    const bool use_configured_decoder,
                                                                    bool* used_hardware_decoder) {
  std::vector<AutoSyncFeature> features;
  if (requested_duration_pts <= 0) {
    return features;
  }

  if (progress != nullptr) {
    progress->phase.store(static_cast<int>(phase), std::memory_order_relaxed);
  }
  if (auto_sync_cancel_requested(progress)) {
    return features;
  }

  Demuxer demuxer(side, input.demuxer, input.file_name, nullptr, nullptr);
  const std::string decoder_name = use_configured_decoder ? input.decoder : "";
  const std::string hw_accel_spec = use_configured_decoder ? input.hw_accel_spec : "";
  // Sync-only decoders are private to this worker. libavcodec defaults to a
  // single decoding thread, which made UHD HEVC collection roughly four times
  // slower than necessary. The dictionary is consumed by VideoDecoder.
  AVDictionary* sync_decoder_options = nullptr;
  av_dict_set_int(&sync_decoder_options, "threads", auto_sync_decoder_thread_count(), 0);
  VideoDecoder decoder(side, decoder_name, hw_accel_spec, demuxer.video_codec_parameters(), UNSET_PEAK_LUMINANCE, nullptr, sync_decoder_options);
  if (used_hardware_decoder != nullptr) {
    *used_hardware_decoder = decoder.is_hw_accelerated();
  }
  // Fine windows skip non-reference frames only during the keyframe pre-roll
  // that precedes the requested range; coarse windows skip them throughout.
  bool preroll_discard_active = !discard_non_reference_frames;
  decoder.codec_context()->skip_frame = AVDISCARD_NONREF;

  const int64_t duration_pts = demuxer.duration();
  const int64_t start_pts = std::max<int64_t>(0, requested_start_pts);
  const int64_t end_pts = duration_pts > 0 ? std::min<int64_t>(duration_pts, start_pts + requested_duration_pts) : start_pts + requested_duration_pts;
  if (end_pts <= start_pts) {
    return features;
  }
  const int64_t preroll_discard_end_pts = start_pts - time_ms_to_av_time(AUTO_SYNC_PREROLL_FULL_DECODE_MARGIN_SECONDS * 1000.0);

  const float seek_position = static_cast<float>((start_pts + demuxer.video_start_time()) * AV_TIME_TO_SEC);
  demuxer.seek(std::max(0.0F, seek_position), true);
  decoder.flush();

  const int64_t sample_interval_pts = time_ms_to_av_time(1000.0 / static_cast<double>(std::max(1, sample_rate)));
  int64_t next_sample_pts = start_pts;
  AutoSyncSwsContext sws_context;
  AVFrameUniquePtr previous_reference_frame{nullptr, avframe_deleter};

  auto append_feature_from_frame = [&](const AVFrame* frame, const int64_t feature_pts) {
    AVFrameUniquePtr software_frame{nullptr, avframe_deleter};
    const AVFrame* frame_for_feature = frame;
    if (frame->format == decoder.hw_pixel_format()) {
      software_frame.reset(av_frame_alloc());
      if (software_frame == nullptr) {
        throw std::runtime_error("Allocating Auto Video Sync software frame");
      }
      ffmpeg::check(av_hwframe_transfer_data(software_frame.get(), frame, 0));
      ffmpeg::check(av_frame_copy_props(software_frame.get(), frame));
      frame_for_feature = software_frame.get();
    }

    if (!append_auto_sync_feature(frame_for_feature, feature_pts, &sws_context.value, &features)) {
      return;
    }
    if (progress != nullptr) {
      std::atomic<int>& sample_counter = side.is_left() ? progress->left_samples : progress->right_samples;
      sample_counter.store(static_cast<int>(features.size()), std::memory_order_relaxed);
    }
  };

  auto receive_decoded_frames = [&]() {
    while (true) {
      if (auto_sync_cancel_requested(progress)) {
        return false;
      }

      AVFrameUniquePtr decoded{av_frame_alloc(), avframe_deleter};
      if (!decoder.receive(decoded.get(), &demuxer)) {
        break;
      }

      // VideoDecoder::receive extrapolates playback timestamps from the
      // previous output frame. That is wrong whenever skipped non-reference
      // frames leave gaps, so sync features use the decoder's own timestamp.
      const int64_t raw_pts = decoded->best_effort_timestamp != AV_NOPTS_VALUE ? decoded->best_effort_timestamp : decoded->pts;
      if (raw_pts == AV_NOPTS_VALUE) {
        continue;
      }
      const int64_t decoded_pts = av_rescale_q(raw_pts, demuxer.time_base(), AV_R_MICROSECONDS) - demuxer.video_start_time();
      decoded->pts = decoded_pts;

      if (discard_non_reference_frames) {
        while (next_sample_pts < end_pts && next_sample_pts <= decoded_pts) {
          const AVFrame* nearest_frame = decoded.get();
          if (previous_reference_frame != nullptr && previous_reference_frame->pts != AV_NOPTS_VALUE && next_sample_pts - previous_reference_frame->pts <= decoded_pts - next_sample_pts) {
            nearest_frame = previous_reference_frame.get();
          }
          append_feature_from_frame(nearest_frame, next_sample_pts);
          next_sample_pts += sample_interval_pts;
        }

        if (decoded_pts >= end_pts) {
          return false;
        }
        previous_reference_frame = std::move(decoded);
        continue;
      }

      if (decoded_pts < start_pts) {
        continue;
      }
      if (decoded_pts >= end_pts) {
        return false;
      }

      if (decoded_pts >= next_sample_pts) {
        append_feature_from_frame(decoded.get(), decoded_pts);
        while (next_sample_pts <= decoded_pts) {
          next_sample_pts += sample_interval_pts;
        }
      }
    }
    return true;
  };

  while (true) {
    if (auto_sync_cancel_requested(progress)) {
      break;
    }

    AVPacketUniquePtr packet{new AVPacket, avpacket_deleter};
    av_init_packet(packet.get());
    packet->data = nullptr;

    if (!demuxer(*packet)) {
      decoder.send(nullptr);
      receive_decoded_frames();
      break;
    }

    if (packet->stream_index != demuxer.video_stream_index()) {
      continue;
    }

    if (preroll_discard_active) {
      // Packets arrive in decode order, so every packet presented at or after
      // the margin is sent only after full decoding has been restored.
      const int64_t packet_pts = packet->pts != AV_NOPTS_VALUE ? av_rescale_q(packet->pts, demuxer.time_base(), AV_R_MICROSECONDS) - demuxer.video_start_time() : AV_NOPTS_VALUE;
      if (packet_pts == AV_NOPTS_VALUE || packet_pts >= preroll_discard_end_pts) {
        decoder.codec_context()->skip_frame = AVDISCARD_DEFAULT;
        preroll_discard_active = false;
      }
    }

    if (!decoder.send(packet.get())) {
      if (!receive_decoded_frames()) {
        break;
      }
      decoder.send(packet.get());
    }

    if (!receive_decoded_frames()) {
      break;
    }
  }

  if (discard_non_reference_frames && !auto_sync_cancel_requested(progress) && previous_reference_frame != nullptr) {
    while (next_sample_pts < end_pts) {
      append_feature_from_frame(previous_reference_frame.get(), next_sample_pts);
      next_sample_pts += sample_interval_pts;
    }
  }

  return features;
}

static std::vector<AutoSyncFeature> collect_auto_sync_features(const InputVideo& input,
                                                               const Side& side,
                                                               const int64_t requested_start_pts,
                                                               const int64_t requested_duration_pts,
                                                               const int sample_rate,
                                                               const std::shared_ptr<AutoSyncProgress>& progress,
                                                               const AutoSyncPhase phase,
                                                               const bool discard_non_reference_frames,
                                                               AutoSyncDecoderState* decoder_state) {
  const bool has_configured_decoder = !input.decoder.empty() || !input.hw_accel_spec.empty();
  const bool try_configured_decoder = decoder_state != nullptr && decoder_state->try_configured_decoder && has_configured_decoder;

  if (try_configured_decoder) {
    try {
      bool used_hardware_decoder = false;
      PerfMetrics::instance().increment_counter("autosync.decoder.configured_attempts");
      std::vector<AutoSyncFeature> features = collect_auto_sync_features_once(input,
                                                                              side,
                                                                              requested_start_pts,
                                                                              requested_duration_pts,
                                                                              sample_rate,
                                                                              progress,
                                                                              phase,
                                                                              discard_non_reference_frames,
                                                                              true,
                                                                              &used_hardware_decoder);
      PerfMetrics::instance().increment_counter(used_hardware_decoder ? "autosync.decoder.hardware_collections" : "autosync.decoder.configured_software_collections");
      return features;
    } catch (const std::exception& e) {
      if (auto_sync_cancel_requested(progress)) {
        return {};
      }

      decoder_state->try_configured_decoder = false;
      PerfMetrics::instance().increment_counter("autosync.decoder.software_fallbacks");
      sa_log_warning(side, "Auto Video Sync configured decoder failed; retrying with the default software decoder: " + std::string(e.what()));

      if (progress != nullptr) {
        std::atomic<int>& sample_counter = side.is_left() ? progress->left_samples : progress->right_samples;
        sample_counter.store(0, std::memory_order_relaxed);
      }
    }
  }

  PerfMetrics::instance().increment_counter("autosync.decoder.default_software_collections");
  return collect_auto_sync_features_once(input,
                                         side,
                                         requested_start_pts,
                                         requested_duration_pts,
                                         sample_rate,
                                         progress,
                                         phase,
                                         discard_non_reference_frames,
                                         false,
                                         nullptr);
}

static std::vector<AutoSyncFeature> collect_auto_sync_wide_features(const InputVideo& input,
                                                                  const Side& side,
                                                                  const AutoSyncCoarseWindow& wide,
                                                                  const AutoSyncCoarseWindow& local,
                                                                  const int64_t input_duration_pts,
                                                                  const std::shared_ptr<AutoSyncProgress>& progress,
                                                                  AutoSyncDecoderState* decoder_state) {
  PerfScopedTimer timer("autosync.wide_coarse_right_collect_us");
  const int64_t interval_pts = time_ms_to_av_time(1000.0 / AUTO_SYNC_COARSE_SAMPLE_RATE);
  const int64_t local_end_pts = input_duration_pts > 0 ? std::min(local.end_pts, input_duration_pts) : local.end_pts;
  // The matcher compares sample indices, so reuse requires a complete window
  // on the same fixed-rate timestamp grid as a full wide collection.
  bool reuse_local = !local.features.empty() && local.start_pts >= wide.start_pts && local.end_pts <= wide.end_pts &&
                     (local.start_pts - wide.start_pts) % interval_pts == 0 && local_end_pts > local.start_pts &&
                     local.features.size() == static_cast<size_t>((local_end_pts - local.start_pts + interval_pts - 1) / interval_pts);
  for (size_t i = 0; reuse_local && i < local.features.size(); ++i) {
    reuse_local = local.features[i].pts == local.start_pts + static_cast<int64_t>(i) * interval_pts;
  }
  PerfMetrics::instance().set_gauge("autosync.wide_coarse_right.reused_local", reuse_local ? 1.0 : 0.0, "bool");
  PerfMetrics::instance().set_gauge("autosync.wide_coarse_right.reused_samples", reuse_local ? static_cast<double>(local.features.size()) : 0.0, "frames");

  std::vector<AutoSyncFeature> features;
  const int64_t wide_sample_count = (wide.end_pts - wide.start_pts + interval_pts - 1) / interval_pts;
  if (wide_sample_count > 0) {
    features.reserve(static_cast<size_t>(wide_sample_count));
  }
  auto collect_range = [&](const int64_t start_pts, const int64_t end_pts, const char* metric_name) {
    if (end_pts <= start_pts || auto_sync_cancel_requested(progress)) {
      return;
    }
    std::vector<AutoSyncFeature> extension;
    {
      PerfScopedTimer extension_timer(metric_name);
      extension = collect_auto_sync_features(input, side, start_pts, end_pts - start_pts, AUTO_SYNC_COARSE_SAMPLE_RATE,
                                              progress, AutoSyncPhase::WideCoarseRight, true, decoder_state);
    }
    features.insert(features.end(), extension.begin(), extension.end());
  };

  if (progress != nullptr) {
    progress->right_samples.store(0, std::memory_order_relaxed);
  }
  if (reuse_local) {
    collect_range(wide.start_pts, local.start_pts, "autosync.wide_coarse_right.left_extension_collect_us");
    if (!auto_sync_cancel_requested(progress)) {
      features.insert(features.end(), local.features.begin(), local.features.end());
      collect_range(local.end_pts, wide.end_pts, "autosync.wide_coarse_right.right_extension_collect_us");
    }
  } else {
    collect_range(wide.start_pts, wide.end_pts, "autosync.wide_coarse_right.full_collect_us");
  }
  if (auto_sync_cancel_requested(progress)) {
    return {};
  }
  PerfMetrics::instance().set_gauge("autosync.wide_coarse_right_samples", static_cast<double>(features.size()), "frames");
  if (progress != nullptr) {
    progress->right_samples.store(static_cast<int>(features.size()), std::memory_order_relaxed);
  }
  return features;
}

// Builds a fixed-rate grid from densely sampled features by taking the feature
// nearest to each grid timestamp. Grid features carry the grid timestamp, the
// same convention the reference-frame coarse collector uses.
static std::vector<AutoSyncFeature> subsample_auto_sync_features(const std::vector<AutoSyncFeature>& dense_features, const int64_t start_pts, const int64_t duration_pts, const int sample_rate) {
  std::vector<AutoSyncFeature> features;
  if (dense_features.empty() || duration_pts <= 0) {
    return features;
  }
  const int64_t interval_pts = time_ms_to_av_time(1000.0 / static_cast<double>(std::max(1, sample_rate)));
  const int64_t last_dense_pts = dense_features.back().pts;
  size_t nearest = 0;
  for (int64_t grid_pts = start_pts; grid_pts < start_pts + duration_pts && grid_pts <= last_dense_pts + interval_pts / 2; grid_pts += interval_pts) {
    while (nearest + 1 < dense_features.size() && std::llabs(dense_features[nearest + 1].pts - grid_pts) <= std::llabs(dense_features[nearest].pts - grid_pts)) {
      ++nearest;
    }
    AutoSyncFeature feature = dense_features[nearest];
    feature.pts = grid_pts;
    features.push_back(feature);
  }
  return features;
}

static AutoSyncResult match_auto_sync_features(const std::vector<AutoSyncFeature>& left_features,
                                               const std::vector<AutoSyncFeature>& right_features,
                                               const int64_t left_source_start_pts,
                                               const int64_t right_source_start_pts,
                                               const AVRational& right_time_multiplier) {
  AutoSyncResult result;
  result.left_samples = static_cast<int>(left_features.size());
  result.right_samples = static_cast<int>(right_features.size());

  if (left_features.size() < 8 || right_features.size() < left_features.size()) {
    return result;
  }

  const size_t candidate_count = right_features.size() - left_features.size() + 1;
  size_t best_start = 0;
  double best_score = std::numeric_limits<double>::infinity();
  std::vector<double> candidate_scores(candidate_count, std::numeric_limits<double>::infinity());

  for (size_t candidate = 0; candidate < candidate_count; ++candidate) {
    double sum = 0.0;
    size_t count = 0;

    for (size_t frame = 0; frame < left_features.size(); ++frame) {
      const auto& left = left_features[frame].values;
      const auto& right = right_features[candidate + frame].values;
      for (size_t i = 0; i < left.size(); ++i) {
        const double d = static_cast<double>(left[i]) - static_cast<double>(right[i]);
        sum += d * d;
        ++count;
      }
    }

    const double score = std::sqrt(sum / static_cast<double>(std::max<size_t>(1, count)));
    candidate_scores[candidate] = score;
    if (score < best_score) {
      best_score = score;
      best_start = candidate;
    }
  }

  result.valid = true;
  result.score = best_score;
  double second_best_score = std::numeric_limits<double>::infinity();
  const int64_t candidate_spacing_pts = candidate_count > 1 ? std::llabs(right_features[1].pts - right_features[0].pts) : 0;
  const int64_t confidence_exclusion_pts = std::max<int64_t>(time_ms_to_av_time(100.0), candidate_spacing_pts * 2);
  const int64_t best_pts = right_features[best_start].pts;
  for (size_t candidate = 0; candidate < candidate_count; ++candidate) {
    if (std::llabs(right_features[candidate].pts - best_pts) <= confidence_exclusion_pts) {
      continue;
    }
    second_best_score = std::min(second_best_score, candidate_scores[candidate]);
  }
  if (!std::isinf(second_best_score)) {
    // A perfect match scores 0 (identical pictures): the floor keeps it the most confident result instead of a rejected one.
    constexpr double min_score_divisor = 1e-3;
    result.confidence_gap = (second_best_score - best_score) / std::max(best_score, min_score_divisor);
  }
  result.search_edge_match = candidate_count > 1 && (best_start == 0 || best_start + 1 == candidate_count);
  result.edge_side = !result.search_edge_match ? 0 : (best_start == 0 ? -1 : 1);
  const int64_t right_pts = right_features[best_start].pts;
  result.right_time_shift = (right_pts + right_source_start_pts - calculate_dynamic_time_shift(right_time_multiplier, right_pts, true)) - (left_features.front().pts + left_source_start_pts);
  return result;
}

static AutoSyncResult find_auto_video_sync(const InputVideo& left_input,
                                           const InputVideo& right_input,
                                           const Side& active_right,
                                           const int64_t current_left_pts,
                                           const int64_t shortest_duration_pts,
                                           const int64_t left_duration_pts,
                                           const int64_t right_duration_pts,
                                           const int64_t current_static_right_time_shift,
                                           const int64_t left_source_start_pts,
                                           const int64_t right_source_start_pts,
                                           const AVRational& right_time_multiplier,
                                           const std::shared_ptr<AutoSyncProgress>& progress) {
  const int64_t window_pts = time_ms_to_av_time(AUTO_SYNC_WINDOW_SECONDS * 1000.0);
  const int64_t preferred_analysis_left_pts = std::max<int64_t>(current_left_pts, time_ms_to_av_time(AUTO_SYNC_MIN_ANALYSIS_POSITION_SECONDS * 1000.0));
  const int64_t latest_analysis_left_pts = shortest_duration_pts > window_pts ? shortest_duration_pts - window_pts : 0;
  const int64_t analysis_left_pts = shortest_duration_pts > 0 ? std::min(preferred_analysis_left_pts, latest_analysis_left_pts) : preferred_analysis_left_pts;
  PerfMetrics::instance().set_gauge("autosync.analysis_left_pts_us", static_cast<double>(analysis_left_pts), "us");
  PerfMetrics::instance().set_gauge("autosync.analysis_anchor_advanced", analysis_left_pts > current_left_pts ? 1.0 : 0.0, "bool");
  const int64_t nominal_right_pts_before_dynamic = analysis_left_pts + left_source_start_pts + current_static_right_time_shift - right_source_start_pts;
  const int64_t nominal_right_pts = nominal_right_pts_before_dynamic + calculate_dynamic_time_shift(right_time_multiplier, nominal_right_pts_before_dynamic, false);
  AutoSyncDecoderState left_decoder_state;
  left_decoder_state.try_configured_decoder = !left_input.decoder.empty() || !left_input.hw_accel_spec.empty();
  AutoSyncDecoderState right_decoder_state;
  right_decoder_state.try_configured_decoder = !right_input.decoder.empty() || !right_input.hw_accel_spec.empty();

  if (progress != nullptr) {
    progress->left_samples.store(0, std::memory_order_relaxed);
    progress->right_samples.store(0, std::memory_order_relaxed);
  }

  std::vector<AutoSyncFeature> left_features;
  std::vector<AutoSyncFeature> fine_left_features;
  auto ensure_fine_left_features = [&]() {
    if (!fine_left_features.empty()) {
      return true;
    }

    if (progress != nullptr) {
      progress->left_samples.store(0, std::memory_order_relaxed);
    }
    {
      PerfScopedTimer timer("autosync.fine_left_collect_us");
      fine_left_features = collect_auto_sync_features(left_input, LEFT, analysis_left_pts, window_pts, AUTO_SYNC_FINE_SAMPLE_RATE, progress, AutoSyncPhase::FineLeft, false, &left_decoder_state);
    }
    PerfMetrics::instance().set_gauge("autosync.fine_left_samples", static_cast<double>(fine_left_features.size()), "frames");
    return !auto_sync_cancel_requested(progress);
  };

  auto make_coarse_window = [&](const double search_seconds) {
    const int64_t search_pts = time_ms_to_av_time(search_seconds * 1000.0);
    AutoSyncCoarseWindow window;
    window.start_pts = std::max<int64_t>(0, nominal_right_pts - search_pts);
    window.end_pts = std::max<int64_t>(window.start_pts + window_pts, nominal_right_pts + search_pts + window_pts);
    return window;
  };

  auto collect_coarse_window = [&](const AutoSyncCoarseWindow& window, const AutoSyncPhase collect_phase, const std::string& metric_prefix) {
    if (progress != nullptr) {
      progress->right_samples.store(0, std::memory_order_relaxed);
    }

    std::vector<AutoSyncFeature> features;
    {
      PerfScopedTimer timer(metric_prefix + "_collect_us");
      features = collect_auto_sync_features(right_input,
                                             active_right,
                                             window.start_pts,
                                             window.end_pts - window.start_pts,
                                             AUTO_SYNC_COARSE_SAMPLE_RATE,
                                             progress,
                                             collect_phase,
                                             true,
                                             &right_decoder_state);
    }
    PerfMetrics::instance().set_gauge(metric_prefix + "_samples", static_cast<double>(features.size()), "frames");
    return features;
  };

  auto match_coarse_window = [&](const AutoSyncCoarseWindow& window, const AutoSyncPhase match_phase, const std::string& metric_prefix) {
    const std::vector<AutoSyncFeature>& right_features = window.features;
    if (auto_sync_cancel_requested(progress)) {
      return AutoSyncResult{};
    }

    if (progress != nullptr) {
      progress->phase.store(static_cast<int>(match_phase), std::memory_order_relaxed);
    }
    AutoSyncResult coarse;
    {
      PerfScopedTimer timer(metric_prefix + "_match_us");
      coarse = match_auto_sync_features(left_features, right_features, left_source_start_pts, right_source_start_pts, right_time_multiplier);
    }
    clear_file_boundary_edge(&coarse, window.start_pts, window.end_pts, right_duration_pts);
    PerfMetrics::instance().set_gauge(metric_prefix + "_score", coarse.score, "rmse");
    PerfMetrics::instance().set_gauge(metric_prefix + "_confidence_gap", coarse.confidence_gap, "ratio");
    PerfMetrics::instance().set_gauge(metric_prefix + "_edge_match", coarse.search_edge_match ? 1.0 : 0.0, "bool");
    return coarse;
  };

  const int64_t fine_search_pts = time_ms_to_av_time(AUTO_SYNC_FINE_SEARCH_SECONDS * 1000.0);
  auto fine_right_window_start = [&](const int64_t right_time_shift) {
    const int64_t fine_nominal_right_pts_before_dynamic = analysis_left_pts + left_source_start_pts + right_time_shift - right_source_start_pts;
    const int64_t fine_nominal_right_pts = fine_nominal_right_pts_before_dynamic + calculate_dynamic_time_shift(right_time_multiplier, fine_nominal_right_pts_before_dynamic, false);
    return std::max<int64_t>(0, fine_nominal_right_pts - fine_search_pts);
  };

  auto refine_window = [&](const AutoSyncResult& coarse, const AutoSyncPhase right_collect_phase, const AutoSyncPhase match_phase, const std::string& metric_prefix) {
    if (!coarse.valid) {
      return coarse;
    }

    const bool collect_fine_left = fine_left_features.empty();
    std::future<bool> fine_left_future;
    if (collect_fine_left) {
      fine_left_future = std::async(std::launch::async, ensure_fine_left_features);
    }

    const int64_t fine_right_start_pts = fine_right_window_start(coarse.right_time_shift);
    const int64_t fine_right_duration_pts = window_pts + fine_search_pts * 2;
    if (progress != nullptr) {
      progress->right_samples.store(0, std::memory_order_relaxed);
    }

    std::vector<AutoSyncFeature> fine_right_features;
    {
      PerfScopedTimer timer(metric_prefix + "_collect_us");
      fine_right_features = collect_auto_sync_features(right_input,
                                                       active_right,
                                                       fine_right_start_pts,
                                                       fine_right_duration_pts,
                                                       AUTO_SYNC_FINE_SAMPLE_RATE,
                                                       progress,
                                                       right_collect_phase,
                                                       false,
                                                       &right_decoder_state);
    }
    PerfMetrics::instance().set_gauge(metric_prefix + "_samples", static_cast<double>(fine_right_features.size()), "frames");
    const bool fine_left_ready = collect_fine_left ? fine_left_future.get() : true;
    if (!fine_left_ready) {
      return AutoSyncResult{};
    }
    if (auto_sync_cancel_requested(progress)) {
      return AutoSyncResult{};
    }

    if (progress != nullptr) {
      progress->phase.store(static_cast<int>(match_phase), std::memory_order_relaxed);
    }
    AutoSyncResult fine;
    {
      PerfScopedTimer timer(metric_prefix + "_match_us");
      fine = match_auto_sync_features(fine_left_features, fine_right_features, left_source_start_pts, right_source_start_pts, right_time_multiplier);
    }
    clear_file_boundary_edge(&fine, fine_right_start_pts, fine_right_start_pts + fine_right_duration_pts, right_duration_pts);
    PerfMetrics::instance().set_gauge(metric_prefix + "_score", fine.score, "rmse");
    PerfMetrics::instance().set_gauge(metric_prefix + "_confidence_gap", fine.confidence_gap, "ratio");
    PerfMetrics::instance().set_gauge(metric_prefix + "_edge_match", fine.search_edge_match ? 1.0 : 0.0, "bool");
    PerfMetrics::instance().set_gauge(metric_prefix + "_shift_us", static_cast<double>(fine.right_time_shift), "us");
    if (fine.valid) {
      fine.refined = true;
      return fine;
    }
    return coarse;
  };

  // A fine match on the first or last candidate means the true minimum may lie
  // just outside the +/-1.5-second fine window. Re-center once on that edge and
  // keep whichever of the two refined results is better.
  auto refine_coarse_result = [&](const AutoSyncResult& coarse, const AutoSyncPhase right_collect_phase, const AutoSyncPhase match_phase, const std::string& metric_prefix) {
    const AutoSyncResult fine = refine_window(coarse, right_collect_phase, match_phase, metric_prefix);
    if (!fine.refined || !fine.search_edge_match || auto_sync_cancel_requested(progress)) {
      return fine;
    }
    if (fine_right_window_start(fine.right_time_shift) == fine_right_window_start(coarse.right_time_shift)) {
      return fine;
    }
    PerfMetrics::instance().increment_counter("autosync.fine_recentered");
    const AutoSyncResult recentered = refine_window(fine, right_collect_phase, match_phase, metric_prefix + "_recentered");
    if (auto_sync_cancel_requested(progress)) {
      return AutoSyncResult{};
    }
    if (!auto_sync_result_better(recentered, fine)) {
      return fine;
    }
    AutoSyncResult result = recentered;
    result.recentered = true;
    return result;
  };

  AutoSyncResult best_candidate;
  auto consider_candidate = [&](const AutoSyncResult& candidate, const AutoSyncStage stage) {
    if (auto_sync_result_better(candidate, best_candidate)) {
      best_candidate = candidate;
      best_candidate.selected_stage = stage;
    }
  };
  auto complete = [&](AutoSyncResult result, const AutoSyncStage stage) {
    result.selected_stage = stage;
    if (progress != nullptr) {
      progress->phase.store(static_cast<int>(AutoSyncPhase::Complete), std::memory_order_relaxed);
    }
    return result;
  };

  const bool skip_duration_hint = env_flag_enabled("VIDEO_COMPARE_AUTOSYNC_SKIP_DURATION_HINT");
  PerfMetrics::instance().set_gauge("autosync.duration_hint_skipped", skip_duration_hint ? 1.0 : 0.0, "bool");
  if (left_duration_pts > 0 && right_duration_pts > 0 && !skip_duration_hint) {
    AutoSyncResult duration_hint;
    duration_hint.valid = true;
    duration_hint.right_time_shift = duration_aligned_time_shift(left_duration_pts, right_duration_pts, right_time_multiplier);
    PerfMetrics::instance().set_gauge("autosync.duration_hint_us", static_cast<double>(duration_hint.right_time_shift), "us");
    AutoSyncResult hinted = refine_coarse_result(duration_hint, AutoSyncPhase::HintFineRight, AutoSyncPhase::HintFineMatch, "autosync.hint_fine_right");
    if (auto_sync_cancel_requested(progress)) {
      return AutoSyncResult{};
    }

    // The container-duration difference is only a starting point: lead-in and
    // tail trims differ independently. A strong, non-edge visual match inside
    // the fine window is accepted wherever it lies; weaker matches must also
    // stay close to the duration-derived offset.
    const int64_t hint_delta_pts = hinted.valid ? std::llabs(hinted.right_time_shift - duration_hint.right_time_shift) : std::numeric_limits<int64_t>::max();
    const bool hint_match_strong = hinted.refined && hinted.score <= AUTO_SYNC_LOCAL_STRONG_FINE_MAX_SCORE && hinted.confidence_gap >= AUTO_SYNC_LOCAL_STRONG_FINE_MIN_CONFIDENCE_GAP;
    // A re-centered hint result was found outside the original hint window by
    // following an edge, which can lead into a repeated or static scene; it is
    // only kept as a candidate so the local search can arbitrate.
    const bool hint_strong_non_edge = auto_sync_fine_match_strong(hinted) && !hinted.recentered;
    const bool hint_close = hint_delta_pts <= time_ms_to_av_time(AUTO_SYNC_DURATION_HINT_MAX_DELTA_SECONDS * 1000.0);
    const bool accept_hint = hint_strong_non_edge || (hinted.refined && !hinted.recentered && (!hinted.search_edge_match || hint_match_strong) && hinted.score <= AUTO_SYNC_LOCAL_MAX_SCORE &&
                                                      hinted.confidence_gap >= AUTO_SYNC_LOCAL_MIN_CONFIDENCE_GAP && hint_close);
    PerfMetrics::instance().set_gauge("autosync.duration_hint_delta_us", static_cast<double>(hint_delta_pts), "us");
    PerfMetrics::instance().set_gauge("autosync.duration_hint_match_strong", hint_match_strong ? 1.0 : 0.0, "bool");
    PerfMetrics::instance().set_gauge("autosync.duration_hint_strong_non_edge", hint_strong_non_edge ? 1.0 : 0.0, "bool");
    PerfMetrics::instance().set_gauge("autosync.duration_hint_trustworthy", accept_hint ? 1.0 : 0.0, "bool");
    if (accept_hint) {
      hinted.duration_hint_accepted = true;
      PerfMetrics::instance().increment_counter("autosync.duration_hint.accepted");
      return complete(hinted, AutoSyncStage::DurationHint);
    }
    consider_candidate(hinted, AutoSyncStage::DurationHint);
  }

  // The coarse left window is a 2-fps subsample of the fine left window, which
  // is needed for refinement anyway. When the hint was skipped, collect the
  // fine left window concurrently with the local coarse right window.
  const bool collect_fine_left_for_coarse = fine_left_features.empty();
  std::future<bool> fine_left_for_coarse_future;
  if (collect_fine_left_for_coarse) {
    fine_left_for_coarse_future = std::async(std::launch::async, ensure_fine_left_features);
  }
  AutoSyncCoarseWindow local_coarse_window = make_coarse_window(AUTO_SYNC_LOCAL_SEARCH_SECONDS);
  local_coarse_window.features = collect_coarse_window(local_coarse_window, AutoSyncPhase::LocalCoarseRight, "autosync.local_coarse_right");
  if (collect_fine_left_for_coarse && !fine_left_for_coarse_future.get()) {
    return AutoSyncResult{};
  }
  left_features = subsample_auto_sync_features(fine_left_features, analysis_left_pts, window_pts, AUTO_SYNC_COARSE_SAMPLE_RATE);
  PerfMetrics::instance().set_gauge("autosync.coarse_left_samples", static_cast<double>(left_features.size()), "frames");
  if (auto_sync_cancel_requested(progress)) {
    return AutoSyncResult{};
  }

  AutoSyncResult local_coarse = match_coarse_window(local_coarse_window, AutoSyncPhase::LocalCoarseMatch, "autosync.local_coarse_right");
  if (auto_sync_cancel_requested(progress)) {
    return AutoSyncResult{};
  }
  const bool local_coarse_candidate_trustworthy = local_coarse.valid && local_coarse.score <= AUTO_SYNC_LOCAL_MAX_SCORE;
  PerfMetrics::instance().set_gauge("autosync.local.coarse_candidate_trustworthy", local_coarse_candidate_trustworthy ? 1.0 : 0.0, "bool");
  AutoSyncResult local = local_coarse_candidate_trustworthy ? refine_coarse_result(local_coarse, AutoSyncPhase::LocalFineRight, AutoSyncPhase::LocalFineMatch, "autosync.local_fine_right") : local_coarse;
  if (auto_sync_cancel_requested(progress)) {
    return AutoSyncResult{};
  }

  const int64_t max_refinement_delta_pts = time_ms_to_av_time(AUTO_SYNC_LOCAL_MAX_REFINEMENT_DELTA_SECONDS * 1000.0);
  const int64_t refinement_delta_pts = local.valid && local_coarse.valid ? std::llabs(local.right_time_shift - local_coarse.right_time_shift) : std::numeric_limits<int64_t>::max();
  const bool local_score_trustworthy = local.valid && local_coarse.valid && local.score <= AUTO_SYNC_LOCAL_MAX_SCORE && local_coarse.score <= AUTO_SYNC_LOCAL_MAX_SCORE;
  const bool local_gap_trustworthy = local_coarse.valid && local_coarse.confidence_gap >= AUTO_SYNC_LOCAL_MIN_CONFIDENCE_GAP;
  const bool local_fine_match_strong = auto_sync_fine_match_strong(local);
  const bool local_coarse_and_fine_agree = !local_coarse.search_edge_match && refinement_delta_pts <= max_refinement_delta_pts;
  const bool local_position_trustworthy = local.refined && !local.search_edge_match && (local_coarse_and_fine_agree || local_fine_match_strong);
  const bool accept_local = local_score_trustworthy && local_gap_trustworthy && local_position_trustworthy;
  PerfMetrics::instance().set_gauge("autosync.local.score_trustworthy", local_score_trustworthy ? 1.0 : 0.0, "bool");
  PerfMetrics::instance().set_gauge("autosync.local.gap_trustworthy", local_gap_trustworthy ? 1.0 : 0.0, "bool");
  PerfMetrics::instance().set_gauge("autosync.local.fine_match_strong", local_fine_match_strong ? 1.0 : 0.0, "bool");
  PerfMetrics::instance().set_gauge("autosync.local.coarse_and_fine_agree", local_coarse_and_fine_agree ? 1.0 : 0.0, "bool");
  PerfMetrics::instance().set_gauge("autosync.local.position_trustworthy", local_position_trustworthy ? 1.0 : 0.0, "bool");
  PerfMetrics::instance().set_gauge("autosync.local.refinement_delta_us", static_cast<double>(refinement_delta_pts), "us");

  if (accept_local) {
    local.local_search_accepted = true;
    PerfMetrics::instance().increment_counter("autosync.local.accepted");
    return complete(local, AutoSyncStage::Local);
  }
  consider_candidate(local, AutoSyncStage::Local);

  PerfMetrics::instance().increment_counter("autosync.wide_fallbacks");
  AutoSyncCoarseWindow wide_coarse_window = make_coarse_window(AUTO_SYNC_SEARCH_SECONDS);
  wide_coarse_window.features = collect_auto_sync_wide_features(right_input, active_right, wide_coarse_window, local_coarse_window, right_duration_pts, progress, &right_decoder_state);

  AutoSyncResult wide_coarse = match_coarse_window(wide_coarse_window, AutoSyncPhase::WideCoarseMatch, "autosync.wide_coarse_right");
  if (auto_sync_cancel_requested(progress)) {
    return AutoSyncResult{};
  }
  // Refining the same coarse candidate the local stage already refined would
  // only decode the same fine window again.
  const bool wide_repeats_local = local.refined && local_coarse.valid && wide_coarse.valid && wide_coarse.right_time_shift == local_coarse.right_time_shift;
  PerfMetrics::instance().set_gauge("autosync.wide.repeats_local_candidate", wide_repeats_local ? 1.0 : 0.0, "bool");
  AutoSyncResult wide = wide_repeats_local ? local : refine_coarse_result(wide_coarse, AutoSyncPhase::WideFineRight, AutoSyncPhase::WideFineMatch, "autosync.wide_fine_right");
  if (auto_sync_cancel_requested(progress)) {
    return AutoSyncResult{};
  }
  consider_candidate(wide, AutoSyncStage::Wide);

  // Return the best refined candidate from every stage. A candidate that still
  // ends on a search edge or fails the basic score/separation gates is marked
  // uncertain so the caller reports it instead of silently applying it.
  AutoSyncResult result = best_candidate.valid ? best_candidate : wide;
  const AutoSyncStage selected_stage = best_candidate.valid ? best_candidate.selected_stage : AutoSyncStage::Wide;
  result.duration_hint_accepted = false;
  result.local_search_accepted = false;
  result.wide_search_used = true;
  result.uncertain = !auto_sync_result_confident(result);
  PerfMetrics::instance().set_gauge("autosync.final.uncertain", result.uncertain ? 1.0 : 0.0, "bool");
  return complete(result, selected_stage);
}

static size_t estimate_video_frame_bytes(const int width, const int height, const AVPixelFormat pixel_format) {
  const int buffer_size = av_image_get_buffer_size(pixel_format, width, height, 64);
  return buffer_size > 0 ? static_cast<size_t>(buffer_size) : 0;
}

static AVFrame* allocate_converted_frame_buffer(const Side& side, const int width, const int height, const AVPixelFormat pixel_format) {
  AVFrame* frame = av_frame_alloc();
  if (frame == nullptr) {
    throw std::runtime_error("Allocating converted frame");
  }
  if (av_image_alloc(frame->data, frame->linesize, width, height, pixel_format, 64) < 0) {
    av_frame_free(&frame);
    throw std::runtime_error("Allocating converted picture");
  }
  frame->extended_data = frame->data;
  frame->width = width;
  frame->height = height;
  frame->format = pixel_format;

  if (PerfMetrics::instance().enabled()) {
    const size_t frame_bytes = estimate_video_frame_bytes(width, height, pixel_format);
    PerfMetrics::instance().increment_counter("pipeline." + side.to_string() + ".converted_frame_alloc_count");
    if (frame_bytes > 0) {
      PerfMetrics::instance().record_value("pipeline." + side.to_string() + ".converted_frame_alloc_bytes", static_cast<double>(frame_bytes), "bytes");
    }
  }

  return frame;
}

static void free_converted_frame_buffer(AVFrame* frame) {
  if (frame == nullptr) {
    return;
  }

  av_freep(&frame->data[0]);
  av_frame_free(&frame);
}

class ConvertedFramePool : public std::enable_shared_from_this<ConvertedFramePool> {
 public:
  ConvertedFramePool(const Side& side, const size_t max_entries) : side_(side), max_entries_(max_entries) {}

  ~ConvertedFramePool() { clear(); }

  void configure(const int width, const int height, const AVPixelFormat pixel_format) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (width_ == width && height_ == height && pixel_format_ == pixel_format) {
      record_gauges_locked();
      return;
    }

    clear_locked();
    width_ = width;
    height_ = height;
    pixel_format_ = pixel_format;
    generation_++;
    record_gauges_locked();
  }

  AVFrameUniquePtr acquire(const int width, const int height, const AVPixelFormat pixel_format) {
    configure(width, height, pixel_format);

    AVFrame* frame = nullptr;
    uint64_t generation = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      generation = generation_;
      if (!frames_.empty()) {
        frame = frames_.back();
        frames_.pop_back();
        PerfMetrics::instance().increment_counter(metric_prefix_ + ".hits");
      } else {
        PerfMetrics::instance().increment_counter(metric_prefix_ + ".misses");
      }
      record_gauges_locked();
    }

    if (frame == nullptr) {
      frame = allocate_converted_frame_buffer(side_, width, height, pixel_format);
    }

    auto pool = shared_from_this();
    return AVFrameUniquePtr(frame, [pool, generation, width, height, pixel_format](AVFrame* released) {
      pool->release(released, generation, width, height, pixel_format);
    });
  }

  void clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    clear_locked();
    record_gauges_locked();
  }

 private:
  void release(AVFrame* frame, const uint64_t generation, const int width, const int height, const AVPixelFormat pixel_format) {
    if (frame == nullptr) {
      return;
    }

    uint8_t* data[AV_NUM_DATA_POINTERS] = {};
    int linesize[AV_NUM_DATA_POINTERS] = {};
    for (int i = 0; i < AV_NUM_DATA_POINTERS; ++i) {
      data[i] = frame->data[i];
      linesize[i] = frame->linesize[i];
    }

    av_frame_unref(frame);

    for (int i = 0; i < AV_NUM_DATA_POINTERS; ++i) {
      frame->data[i] = data[i];
      frame->linesize[i] = linesize[i];
    }
    frame->extended_data = frame->data;
    frame->width = width;
    frame->height = height;
    frame->format = pixel_format;

    std::lock_guard<std::mutex> lock(mutex_);
    const bool reusable = generation == generation_ && width == width_ && height == height_ && pixel_format == pixel_format_ && frames_.size() < max_entries_;
    if (reusable) {
      frames_.push_back(frame);
      PerfMetrics::instance().increment_counter(metric_prefix_ + ".returns");
      record_gauges_locked();
      return;
    }

    PerfMetrics::instance().increment_counter(metric_prefix_ + ".drops");
    record_gauges_locked();
    free_converted_frame_buffer(frame);
  }

  void clear_locked() {
    for (AVFrame* frame : frames_) {
      free_converted_frame_buffer(frame);
    }
    frames_.clear();
  }

  void record_gauges_locked() const {
    if (!PerfMetrics::instance().enabled()) {
      return;
    }

    PerfMetrics::instance().set_gauge(metric_prefix_ + ".entries", static_cast<double>(frames_.size()), "frames");
    PerfMetrics::instance().set_gauge(metric_prefix_ + ".max_entries", static_cast<double>(max_entries_), "frames");
  }

  const Side side_;
  const size_t max_entries_;
  const std::string metric_prefix_{"pipeline." + side_.to_string() + ".converted_frame_pool"};
  mutable std::mutex mutex_;
  std::vector<AVFrame*> frames_;
  int width_{0};
  int height_{0};
  AVPixelFormat pixel_format_{AV_PIX_FMT_NONE};
  uint64_t generation_{0};
};

// Show a centered "Press H for help" hint the first time video-compare runs.
// An empty marker in the SDL per-user preference directory records that the hint was shown.
// Persistence failures are ignored so startup can continue.
static void maybe_show_first_launch_help_hint(Display& display) {
  char* pref_path = SDL_GetPrefPath("Pixop", "video-compare");
  if (pref_path == nullptr) {
    std::cerr << "Unable to locate preferences directory; skipping first-launch help hint (" << SDL_GetError() << ")" << std::endl;
    return;
  }

  const std::string marker_path = std::string(pref_path) + "help_hint_seen";
  SDL_free(pref_path);

  std::ifstream marker(marker_path.c_str());
  if (marker) {
    return;
  }

  display.set_pending_message("Press H for help");

  std::ofstream created(marker_path.c_str());
  if (!created) {
    std::cerr << "Unable to record first-launch help hint (" << marker_path << ")" << std::endl;
  }
}

VideoCompare::~VideoCompare() = default;

VideoCompare::VideoCompare(const VideoCompareConfig& config, playback_keyframe::KeyframeNavigationLandingObserver keyframe_landing_observer)
    : config_(config),
      same_decoded_video_both_sides_(produces_same_decoded_video(config)),
      auto_loop_mode_(config.auto_loop_mode),
      seek_mode_(config.seek_mode),
      seek_accuracy_(config.seek_accuracy),
      frame_buffer_size_(config.frame_buffer_size),
      frame_buffer_on_demand_(config.frame_buffer_on_demand && config.frame_buffer_size > 1),
      decoded_frame_queue_size_(env_size_or_default("VIDEO_COMPARE_DECODED_FRAME_QUEUE_SIZE", frame_buffer_on_demand_ ? ON_DEMAND_PIPELINE_QUEUE_SIZE : DEFAULT_DECODED_FRAME_QUEUE_SIZE, 1, QUEUE_SIZE)),
      filtered_frame_queue_size_(env_size_or_default("VIDEO_COMPARE_FILTERED_FRAME_QUEUE_SIZE", frame_buffer_on_demand_ ? ON_DEMAND_PIPELINE_QUEUE_SIZE : DEFAULT_FILTERED_FRAME_QUEUE_SIZE, 1, QUEUE_SIZE)),
      converted_frame_queue_size_(env_size_or_default("VIDEO_COMPARE_CONVERTED_FRAME_QUEUE_SIZE", frame_buffer_on_demand_ ? ON_DEMAND_PIPELINE_QUEUE_SIZE : DEFAULT_CONVERTED_FRAME_QUEUE_SIZE, 1, MAX_CONVERTED_FRAME_QUEUE_SIZE)),
      converted_frame_pool_size_(env_size_or_default("VIDEO_COMPARE_CONVERTED_FRAME_POOL_SIZE", frame_buffer_on_demand_ ? ON_DEMAND_CONVERTED_FRAME_POOL_SIZE : DEFAULT_CONVERTED_FRAME_POOL_SIZE, 0, converted_frame_queue_size_)),
      disable_pipeline_wakeup_(env_flag_enabled("VIDEO_COMPARE_DISABLE_PIPELINE_WAKEUP")),
      time_shift_(config.time_shift),
      time_shift_offset_av_time_(time_ms_to_av_time(static_cast<double>(config.time_shift.offset_ms))),
      use_10_bpc_(config.use_10_bpc),
      dither_enabled_(config.dither),
      keyframe_landing_observer_(std::move(keyframe_landing_observer)) {
  if (config.restart.active && !config.right_videos.empty()) {
    // "Restart now": the right video that was shown (the files are the same, so is their count).
    active_right_index_ = std::min(config.restart.active_right_index, config.right_videos.size() - 1);
    active_right_index_for_workers_.store(active_right_index_, std::memory_order_relaxed);
  }
  PerfMetrics& perf = PerfMetrics::instance();
  if (perf.enabled()) {
    perf.add_metadata("app.version", VersionInfo::version);
    perf.add_metadata("config.seek_mode", seek_mode_name(config.seek_mode));
    perf.add_metadata("config.seek_accuracy", seek_accuracy_name(config.seek_accuracy));
    perf.add_metadata("config.bit_depth", config.use_10_bpc ? "10" : "8");
    perf.add_metadata("config.dither", config.dither ? "true" : "false");
    perf.add_metadata("config.frame_buffer_size", std::to_string(config.frame_buffer_size));
    perf.add_metadata("config.frame_buffer_on_demand", config.frame_buffer_on_demand ? "true" : "false");
    perf.add_metadata("config.packet_queue_size", std::to_string(QUEUE_SIZE));
    perf.add_metadata("config.decoded_frame_queue_size", std::to_string(decoded_frame_queue_size_));
    perf.add_metadata("config.filtered_frame_queue_size", std::to_string(filtered_frame_queue_size_));
    perf.add_metadata("config.converted_frame_queue_size", std::to_string(converted_frame_queue_size_));
    perf.add_metadata("config.converted_frame_pool_size", std::to_string(converted_frame_pool_size_));
    perf.add_metadata("config.pipeline_wakeup", disable_pipeline_wakeup_ ? "disabled" : "enabled");
    perf.add_metadata("config.same_decoded_video_both_sides", same_decoded_video_both_sides_ ? "true" : "false");
    perf.add_metadata("config.auto_crop_mode", auto_crop_mode_name(config.auto_crop_mode));
    perf.add_metadata("input.left", config.left.file_name);
    perf.add_metadata("input.right_count", std::to_string(config.right_videos.size()));
    for (size_t i = 0; i < config.right_videos.size(); ++i) {
      perf.add_metadata("input.right" + std::to_string(i + 1), config.right_videos[i].file_name);
    }
    perf.sample_memory("constructor_start");
  }

  auto install_processor = [&](auto& processor_map, const ReadyToSeek::ProcessorThread thread, const Side& side, auto processor) {
    processor_map[side] = std::move(processor);
    ready_to_seek_.init(thread, side);
  };

  // Initialize all right videos
  if (config.right_videos.empty()) {
    throw std::logic_error{"At least one right video must be supplied"};
  }

  // Initialize left video demuxer and decoder
  install_processor(demuxers_, ReadyToSeek::ProcessorThread::Demultiplexer, LEFT, std::make_unique<Demuxer>(LEFT, config.left.demuxer, config.left.file_name, config.left.demuxer_options, config.left.decoder_options));
  install_processor(
      video_decoders_, ReadyToSeek::ProcessorThread::Decoder, LEFT,
      std::make_unique<VideoDecoder>(LEFT, config.left.decoder, config.left.hw_accel_spec, demuxers_[LEFT]->video_codec_parameters(), UNSET_PEAK_LUMINANCE, config.left.hw_accel_options, config.left.decoder_options));

  // Initialize all right video demuxers and decoders
  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    const auto& right_config = config.right_videos[i];
    Side right_side = Side::Right(i);

    // Store file name in the unified map
    right_video_info_[right_side].file_name = right_config.file_name;

    install_processor(demuxers_, ReadyToSeek::ProcessorThread::Demultiplexer, right_side, std::make_unique<Demuxer>(right_side, right_config.demuxer, right_config.file_name, right_config.demuxer_options, right_config.decoder_options));
    install_processor(video_decoders_, ReadyToSeek::ProcessorThread::Decoder, right_side,
                      std::make_unique<VideoDecoder>(right_side, right_config.decoder, right_config.hw_accel_spec, demuxers_[right_side]->video_codec_parameters(), UNSET_PEAK_LUMINANCE, right_config.hw_accel_options,
                                                     right_config.decoder_options));
  }

  perf.sample_memory("constructor_decoders_opened");

  if (config.seek_mode == SeekMode::Responsive) {
    for (const auto& pair : demuxers_) {
      const int before_count = pair.second->keyframe_index_count();
      const int after_count = pair.second->prime_keyframe_index();
      if (config.verbose && after_count > before_count) {
        std::cout << string_sprintf("Seek keyframe: primed %s index (%d -> %d keyframes)", pair.first.to_string().c_str(), before_count, after_count) << std::endl;
      }
    }
  }

  source_start_pts_[LEFT] = source_start_frame_to_pts(LEFT, demuxers_[LEFT].get(), config.left);
  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    const Side right_side = Side::Right(i);
    source_start_pts_[right_side] = source_start_frame_to_pts(right_side, demuxers_[right_side].get(), config.right_videos[i]);
  }

  const int64_t initial_source_start_pts = std::max_element(source_start_pts_.begin(), source_start_pts_.end(), [](const auto& lhs, const auto& rhs) { return lhs.second < rhs.second; })->second;
  if (initial_source_start_pts > 0) {
    for (const auto& pair : demuxers_) {
      const Side& side = pair.first;
      const int64_t side_source_start_pts = source_start_pts_.at(side);
      const int64_t side_local_start_pts = std::max<int64_t>(0, initial_source_start_pts - side_source_start_pts);
      const float side_start_position = static_cast<float>((side_local_start_pts + pair.second->video_start_time()) * AV_TIME_TO_SEC);
      pair.second->seek(side_start_position, true);
    }
    std::cout << string_sprintf("Filename frame sync: starting comparison at source position %s", format_position(initial_source_start_pts * AV_TIME_TO_SEC, true).c_str()) << std::endl;
  }

  // Create VideoFilterContext to manage all videos for consistent auto-filter determination
  VideoFilterContext video_filter_context;
  video_filter_context.add(LEFT, demuxers_[LEFT].get(), video_decoders_[LEFT].get(), config.left.color_trc);

  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    const auto& right_config = config.right_videos[i];
    Side right_side = Side::Right(i);
    video_filter_context.add(right_side, demuxers_[right_side].get(), video_decoders_[right_side].get(), right_config.color_trc, av_q2d(compute_right_time_multiplier(right_side)));
  }

  perf.sample_memory("constructor_before_auto_crop");
  AutoCropResult auto_crop = determine_auto_crop_filters(config, demuxers_, video_decoders_);
  perf.sample_memory("constructor_after_auto_crop");
  auto auto_crop_filter_for = [&](const Side& side) -> std::string {
    const auto it = auto_crop.sides.find(side);
    return it != auto_crop.sides.end() ? it->second.filter : "";
  };

  for (const auto& pair : auto_crop.sides) {
    const Side& side = pair.first;
    const AutoCropSideResult& side_result = pair.second;
    if (!side_result.filter.empty()) {
      sa_log_info(side, string_sprintf("Auto crop selected: %s (%s)", side_result.filter.c_str(), side_result.reason.c_str()));
    } else if (side_result.reason == "user filters already contain crop") {
      sa_log_info(side, "Auto crop skipped because user filters already contain crop.");
    } else if (config.verbose && !side_result.reason.empty()) {
      sa_log_info(side, "Auto crop skipped: " + side_result.reason);
    }
  }

  if (perf.enabled()) {
    perf.add_metadata("filter.LEFT.auto_crop", auto_crop_filter_for(LEFT));
    perf.add_metadata("filter.RIGHT.auto_crop", auto_crop_filter_for(RIGHT));
  }

  // Initialize filterers using VideoFilterContext for consistent auto-filter determination
  tone_state_ = std::make_shared<ToneMapState>(config.tone);
  const std::string left_video_filters = merge_auto_crop_filter(config.left.video_filters, auto_crop_filter_for(LEFT));
  install_processor(video_filterers_, ReadyToSeek::ProcessorThread::Filterer, LEFT,
                    std::make_unique<VideoFilterer>(LEFT, demuxers_[LEFT].get(), video_decoders_[LEFT].get(), tone_state_, left_video_filters, config.left.color_space,
                                                    config.left.color_range, config.left.color_primaries, config.left.color_trc, &video_filter_context, config.disable_auto_filters));

  // For each right video, use VideoFilterContext for auto-filter determination
  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    const auto& right_config = config.right_videos[i];
    Side right_side = Side::Right(i);

    const std::string right_video_filters = merge_auto_crop_filter(right_config.video_filters, auto_crop_filter_for(right_side));
    install_processor(video_filterers_, ReadyToSeek::ProcessorThread::Filterer, right_side,
                      std::make_unique<VideoFilterer>(right_side, demuxers_[right_side].get(), video_decoders_[right_side].get(), tone_state_, right_video_filters, right_config.color_space,
                                                      right_config.color_range, right_config.color_primaries, right_config.color_trc, &video_filter_context, config.disable_auto_filters));
  }

  // Calculate canvas dimensions from conversion-size policy
  {
    const auto dims = calculate_canvas_dimensions(config_, video_filterers_);
    canvas_width_ = dims.first;
    canvas_height_ = dims.second;
  }
  if (perf.enabled()) {
    perf.add_metadata("output.max_width", std::to_string(canvas_width_));
    perf.add_metadata("output.max_height", std::to_string(canvas_height_));
  }

  perf.sample_memory("constructor_filterers_created");

  // Initialize format converters
  const bool initial_fast_input_alignment = use_fast_input_alignment(config_);
  recreate_format_converters(determine_sws_flags(initial_fast_input_alignment));

  // Calculate the shared source window used by absolute timeline seeks.
  const SourceWindow source_window = calculate_common_source_window(demuxers_, source_start_pts_);
  common_source_start_pts_ = source_window.start_pts;
  shortest_duration_ = source_window.duration_seconds;

  timer_ = std::make_unique<Timer>();

  // Initialize queues for all videos
  for (const auto& pair : demuxers_) {
    const Side& side = pair.first;
    const std::string side_name = side.to_string();
    packet_queues_[side] = std::make_unique<PacketQueue>(QUEUE_SIZE, side_name + ".packet");
    decoded_frame_queues_[side] = std::make_shared<DecodedFrameQueue>(decoded_frame_queue_size_, side_name + ".decoded");
    filtered_frame_queues_[side] = std::make_unique<FrameQueue>(filtered_frame_queue_size_, side_name + ".filtered");
    converted_frame_queues_[side] = std::make_unique<FrameQueue>(converted_frame_queue_size_, side_name + ".converted");
    converted_frame_pools_[side] = std::make_shared<ConvertedFramePool>(side, converted_frame_pool_size_);
    configure_converted_frame_pool_for_side(side);
    side_seeking_[side].store(false, std::memory_order_relaxed);

    // Initialize media frame detection state
    auto& detection_state = media_frame_detection_states_[side];
    detection_state.cardinality.store(MediaFrameCardinality::Unknown, std::memory_order_relaxed);
    detection_state.decoded_count.store(0, std::memory_order_relaxed);
    detection_state.last_counted_pts.store(std::numeric_limits<int64_t>::min(), std::memory_order_relaxed);
  }
  auto dump_video_info = [&](const Side& side, const std::string& file_name) {
    const std::string dimensions = string_sprintf("%dx%d", video_decoders_[side]->width(), video_decoders_[side]->height());
    const std::string pixel_format_and_color_space =
        stringify_pixel_format(video_decoders_[side]->pixel_format(), video_decoders_[side]->color_range(), video_decoders_[side]->color_space(), video_decoders_[side]->color_primaries(), video_decoders_[side]->color_trc());

    std::string aspect_ratio;

    if (video_decoders_[side]->is_anamorphic(demuxers_[side].get())) {
      const AVRational display_aspect_ratio = video_decoders_[side]->display_aspect_ratio(demuxers_[side].get());
      aspect_ratio = string_sprintf(" [DAR %d:%d]", display_aspect_ratio.num, display_aspect_ratio.den);
    }

    // clang-format off
    auto info = string_sprintf(
      "Input: %9s%s, %s, %s, %s, %s, %s, %s, %s, %s, %s",
      dimensions.c_str(),
      aspect_ratio.c_str(),
      format_duration(demuxers_[side]->duration() * AV_TIME_TO_SEC).c_str(),
      stringify_frame_rate(demuxers_[side]->guess_frame_rate(), video_decoders_[side]->codec_context()->field_order).c_str(),
      stringify_decoder(video_decoders_[side].get()).c_str(),
      pixel_format_and_color_space.c_str(),
      demuxers_[side]->format_name().c_str(),
      file_name.c_str(),
      stringify_file_size(demuxers_[side]->file_size(), 2).c_str(),
      stringify_bit_rate(demuxers_[side]->bit_rate(), 1).c_str(),
      video_filterers_[side]->resolved_filter_description().c_str()
    );
    // clang-format on

    sa_log_info(side, info);
  };

  dump_video_info(LEFT, config.left.file_name.c_str());
  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    Side right_side = Side::Right(i);
    dump_video_info(right_side, config.right_videos[i].file_name.c_str());
  }

  // Initialize metadata overlay
  auto collect_metadata = [&](const Side& side) -> VideoMetadata {
    VideoMetadata metadata;

    const std::string dimensions = string_sprintf("%dx%d", video_decoders_[side]->width(), video_decoders_[side]->height());
    metadata.set(MetadataProperties::RESOLUTION, dimensions);

    const AVRational sample_aspect_ratio = video_decoders_[side]->sample_aspect_ratio(demuxers_[side].get(), true);
    const AVRational display_aspect_ratio = video_decoders_[side]->display_aspect_ratio(demuxers_[side].get());

    if (sample_aspect_ratio.num > 0) {
      metadata.set(MetadataProperties::SAMPLE_ASPECT_RATIO, string_sprintf("%d:%d", sample_aspect_ratio.num, sample_aspect_ratio.den));
      metadata.set(MetadataProperties::DISPLAY_ASPECT_RATIO, string_sprintf("%d:%d", display_aspect_ratio.num, display_aspect_ratio.den));
    } else {
      metadata.set(MetadataProperties::SAMPLE_ASPECT_RATIO, "unknown");
      metadata.set(MetadataProperties::DISPLAY_ASPECT_RATIO, "unknown");
    }

    metadata.set(MetadataProperties::CODEC, video_decoders_[side]->codec()->name);
    metadata.set(MetadataProperties::FRAME_RATE, stringify_frame_rate_only(demuxers_[side]->guess_frame_rate()));
    metadata.set(MetadataProperties::FIELD_ORDER, stringify_field_order(video_decoders_[side]->codec_context()->field_order, "unknown"));
    metadata.set(MetadataProperties::DURATION, format_duration(demuxers_[side]->duration() * AV_TIME_TO_SEC));
    metadata.set(MetadataProperties::BIT_RATE, stringify_bit_rate(demuxers_[side]->bit_rate(), 1));
    metadata.set(MetadataProperties::FILE_SIZE, stringify_file_size(demuxers_[side]->file_size(), 2));
    metadata.set(MetadataProperties::CONTAINER, demuxers_[side]->format_name());
    metadata.set(MetadataProperties::PIXEL_FORMAT, av_get_pix_fmt_name(video_decoders_[side]->pixel_format()));
    metadata.set(MetadataProperties::COLOR_SPACE, av_color_space_name(video_decoders_[side]->color_space()));
    metadata.set(MetadataProperties::COLOR_PRIMARIES, av_color_primaries_name(video_decoders_[side]->color_primaries()));
    metadata.set(MetadataProperties::TRANSFER_CURVE, av_color_transfer_name(video_decoders_[side]->color_trc()));
    metadata.set(MetadataProperties::COLOR_RANGE, av_color_range_name(video_decoders_[side]->color_range()));
    unsigned max_cll = 0;
    unsigned max_fall = 0;
    if (demuxers_[side]->get_content_light_metadata(&max_cll, &max_fall)) {
      metadata.set(MetadataProperties::MAX_CLL, max_cll > 0 ? string_sprintf("%u nits", max_cll) : "unknown");
      metadata.set(MetadataProperties::MAX_FALL, max_fall > 0 ? string_sprintf("%u nits", max_fall) : "unknown");
    }
    metadata.set(MetadataProperties::HARDWARE_ACCELERATION, video_decoders_[side]->is_hw_accelerated() ? video_decoders_[side]->hw_accel_name() : "None");
    metadata.set(MetadataProperties::FILTERS, video_filterers_[side]->resolved_filter_description());

    return metadata;
  };

  for (size_t i = 0; i < config.right_videos.size(); ++i) {
    Side right_side = Side::Right(i);
    right_video_info_[right_side].metadata = collect_metadata(right_side);
  }

  left_video_metadata_ = collect_metadata(LEFT);

  update_decoder_mode(time_shift_offset_av_time_, time_shift_.multiplier);

  const Side active_right = Side::Right(active_right_index_);
  const auto right_it = right_video_info_.find(active_right);
  const std::string right_file_name = (right_it != right_video_info_.end()) ? right_it->second.file_name : right_video_info_.begin()->second.file_name;

  perf.sample_memory("constructor_before_display");
  display_ = std::make_unique<Display>(config_.display_number, config_.display_mode, config_.verbose, config_.fit_window_to_usable_bounds, config_.high_dpi_allowed, config_.ui_scale, config_.font_selection, config_.aspect_lock_mode,
                                       config_.aspect_view_mode, use_10_bpc_, use_fast_input_alignment(config_), config_.bilinear_texture_filtering, config_.conversion_fit, config_.window_size, canvas_width_, canvas_height_,
                                       common_source_start_pts_ * AV_TIME_TO_SEC, shortest_duration_, config_.wheel_sensitivity, config_.start_in_subtraction_mode, config_.start_in_fullscreen, config_.app_icon, config_.window_size_from_settings, config_.saved_window_placement, config_.left.file_name, right_file_name);
  display_->set_remember_window_size(config_.remember_window_size);
  display_->set_remember_preferences(config_.remember_preferences);
  display_->set_settings_store(config_.settings_store);  // after the two lines above: it may start the daily update check
  display_->set_fps_pinned(config_.show_rates);
  display_->set_session_setting_values(config_.session_setting_values);
  display_->set_restart_generation(config_.restart.generation);
  if (config_.verbose) {
    const ToneSettings tone = config_.tone;
    std::cout << "Tone mapping:          " << tone_mode_cli_name(tone.mode) << string_sprintf(" (exposure %+.1f EV, source peak %.0f nits, preview look %s)", tone.exposure_ev, tone.peak_nits, tone.preview_look ? "on" : "off") << std::endl;
    std::cout << "Playback:              seek " << seek_mode_name(seek_mode_) << ", accuracy " << seek_accuracy_name(seek_accuracy_) << ", dither " << (dither_enabled_ ? "on" : "off") << ", auto-loop "
              << (auto_loop_mode_ == Display::Loop::ForwardOnly ? "on" : (auto_loop_mode_ == Display::Loop::PingPong ? "pp" : "off")) << std::endl;
    std::cout << "Frame buffer:          " << frame_buffer_size_ << " frame(s), history on demand " << (frame_buffer_on_demand_ ? "on" : "off") << std::endl;
  }
  display_->set_num_right_videos(right_video_info_.size());
  display_->set_active_right_index(active_right_index_);
  display_->update_metadata(left_video_metadata_, right_video_info_[active_right].metadata);
  display_->set_frame_rates(av_q2d(demuxers_[LEFT]->guess_frame_rate()), av_q2d(demuxers_[active_right]->guess_frame_rate()));
  if (config_.restart.active) {
    display_->apply_restart_view(config_.restart.view);
  }

  // Heads-up notes about inputs the shared display transform cannot treat alike.
  {
    std::vector<std::string> hdr_sides;
    std::vector<std::string> sdr_sides;
    for (const auto& pair : video_filterers_) {
      (pair.second->is_hdr() ? hdr_sides : sdr_sides).push_back(pair.first.to_string());
    }
    if (!hdr_sides.empty() && !sdr_sides.empty()) {
      auto join = [](const std::vector<std::string>& names) {
        std::string joined;
        for (const std::string& name : names) {
          joined += (joined.empty() ? "" : ",") + name;
        }
        return joined;
      };
      const std::string message = string_sprintf("HDR on %s only (%s is SDR): check the transfer tag of the encode", join(hdr_sides).c_str(), join(sdr_sides).c_str());
      std::cerr << "Warning: " << message << std::endl;
      display_->notify_user(message);
    }
    for (const auto& pair : video_filterers_) {
      if (pair.second->dolby_vision_profile5_unconverted()) {
        const std::string message = string_sprintf("%s: Dolby Vision profile 5 without libplacebo: colours are wrong", pair.first.to_string().c_str());
        std::cerr << "Warning: " << message << std::endl;
        display_->notify_user(message);
        break;
      }
    }
  }

  scope_manager_ = std::make_unique<ScopeManager>(config.scopes, use_10_bpc_, display_->display_number());  // the display the main window opened on

  // Move focus to main window if any scope windows are enabled
  if (config.scopes.histogram || config.scopes.vectorscope || config.scopes.waveform) {
    display_->focus_main_window();
  }

  // Display is constructed (SDL is initialized and the centered-message path is ready).
  maybe_show_first_launch_help_hint(*display_);
  perf.sample_memory("constructor_end");
}

void VideoCompare::recreate_format_converter_for_side(const Side& side, const int sws_flags) {
  const AVPixelFormat output_pixel_format = determine_pixel_format(use_10_bpc_);

  const auto& filterer = video_filterers_.at(side);
  ready_to_seek_.init(ReadyToSeek::ProcessorThread::Converter, side);
  format_converters_[side] = std::make_unique<FormatConverter>(filterer->dest_width(), filterer->dest_height(), canvas_width_, canvas_height_, filterer->dest_pixel_format(), output_pixel_format, video_decoders_[side]->color_space(),
                                                               video_decoders_[side]->color_range(), config_.conversion_fit, side, sws_flags, dither_enabled_, tone_state_);
  configure_converted_frame_pool_for_side(side);
}

void VideoCompare::recreate_format_converters(const int sws_flags) {
  format_converters_.clear();

  for (const auto& pair : video_filterers_) {
    recreate_format_converter_for_side(pair.first, sws_flags);
  }
}

void VideoCompare::configure_converted_frame_pool_for_side(const Side& side) {
  const auto pool_it = converted_frame_pools_.find(side);
  const auto converter_it = format_converters_.find(side);
  if (pool_it == converted_frame_pools_.end() || converter_it == format_converters_.end()) {
    return;
  }

  pool_it->second->configure(static_cast<int>(converter_it->second->dest_width()), static_cast<int>(converter_it->second->dest_height()), converter_it->second->dest_pixel_format());
}

AVFrameUniquePtr VideoCompare::acquire_converted_frame(const Side& side) {
  const auto& converter = format_converters_.at(side);
  if (converted_frame_pool_size_ == 0) {
    return AVFrameUniquePtr(allocate_converted_frame_buffer(side, static_cast<int>(converter->dest_width()), static_cast<int>(converter->dest_height()), converter->dest_pixel_format()), avframe_and_data_deleter);
  }

  return converted_frame_pools_.at(side)->acquire(static_cast<int>(converter->dest_width()), static_cast<int>(converter->dest_height()), converter->dest_pixel_format());
}

void VideoCompare::operator()() {
  PerfScopedTimer run_timer("app.run_us");
  PerfMetrics::instance().sample_memory("before_threads");

  // Launch all threads
  for (const auto& pair : demuxers_) {
    const Side& side = pair.first;

    stages_.emplace_back([this, side]() { demultiplex(side); });
    stages_.emplace_back([this, side]() { decode_video(side); });
    stages_.emplace_back([this, side]() { filter_video(side); });
    stages_.emplace_back([this, side]() { format_convert_video(side); });
  }

  compare();

  // A normal quit (window closed or Q): keep the window size for the next start when the settings ask for it.
  if (display_->get_quit() && !exception_holder_.has_exception()) {
    display_->remember_window_size_for_next_start();
  }

  for (auto& stage : stages_) {
    stage.join();
  }

  exception_holder_.rethrow_stored_exception();
  PerfMetrics::instance().sample_memory("after_threads");
}

void VideoCompare::demultiplex(const Side& side) {
  ScopedLogSide scoped_log_side(side);

  try {
    while (keep_running()) {
      // Wait for decoder to drain
      if (is_side_seeking(side) && ready_to_seek_.get(ReadyToSeek::ProcessorThread::Decoder, side)) {
        ready_to_seek_.set(ReadyToSeek::ProcessorThread::Demultiplexer, side);
        notify_pipeline_state_changed();

        wait_for_pipeline_state_change("demux_seek", PIPELINE_IDLE_WAIT_MS, [&]() {
          return !is_side_seeking(side) || !ready_to_seek_.get(ReadyToSeek::ProcessorThread::Decoder, side);
        });
        continue;
      }
      // Sleep if we are finished for now
      if (packet_queues_[side]->is_stopped() || (side.is_right() && single_decoder_mode_)) {
        wait_for_pipeline_state_change("demux_idle", PIPELINE_IDLE_WAIT_MS, [&]() {
          return !packet_queues_[side]->is_stopped() && !(side.is_right() && single_decoder_mode_);
        });
        continue;
      }

      // Create AVPacket
      AVPacketUniquePtr packet{new AVPacket, avpacket_deleter};
      av_init_packet(packet.get());
      packet->data = nullptr;

      // Read frame into AVPacket
      if (!(*demuxers_[side])(*packet)) {
        // Enter wait state if EOF
        packet_queues_[side]->stop();
        notify_pipeline_state_changed();
        continue;
      }

      // Move into queue if first video stream
      if (packet->stream_index == demuxers_[side]->video_stream_index()) {
        packet_queues_[side]->push(std::move(packet));
      }
    }
  } catch (...) {
    exception_holder_.store_current_exception();
    quit_all_queues();
  }
}

void VideoCompare::decode_video(const Side& side) {
  ScopedLogSide scoped_log_side(side);

  try {
    while (keep_running()) {
      // Sleep if we are finished for now
      if (decoded_frame_queues_[side]->is_stopped() || (side.is_right() && single_decoder_mode_)) {
        if (is_side_seeking(side)) {
          // Flush the decoder
          video_decoders_[side]->flush();

          // Seeks are now OK
          ready_to_seek_.set(ReadyToSeek::ProcessorThread::Decoder, side);
          notify_pipeline_state_changed();
        }

        wait_for_pipeline_state_change("decode_idle", PIPELINE_IDLE_WAIT_MS, [&]() {
          return !decoded_frame_queues_[side]->is_stopped() && !(side.is_right() && single_decoder_mode_);
        });
        continue;
      }

      AVPacketUniquePtr packet{nullptr, avpacket_deleter};

      // Read packet from queue
      if (!packet_queues_[side]->pop(packet)) {
        // Flush remaining frames cached in the decoder
        while (process_packet(side, packet.get())) {
          ;
        }

        // Enter wait state
        decoded_frame_queues_[side]->stop();
        if (single_decoder_mode_) {
          for (auto& pair : decoded_frame_queues_) {
            if (pair.first.is_right()) {
              pair.second->stop();
            }
          }
        }
        notify_pipeline_state_changed();
        continue;
      }

      // If the packet didn't send, receive more frames and try again
      while (!is_side_seeking(side) && !process_packet(side, packet.get())) {
        ;
      }
    }
  } catch (...) {
    exception_holder_.store_current_exception();
    quit_all_queues();
  }
}

bool VideoCompare::process_packet(const Side& side, AVPacket* packet) {
  bool sent = video_decoders_[side]->send(packet);

  while (true) {
    AVFrameSharedPtr frame_decoded{av_frame_alloc(), avframe_deleter};

    // If a whole frame has been decoded, adjust time stamps and add to queue
    if (!video_decoders_[side]->receive(frame_decoded.get(), demuxers_[side].get())) {
      break;
    }

    AVFrameSharedPtr frame_for_filtering;

    if (frame_decoded->format == video_decoders_[side]->hw_pixel_format()) {
      AVFrameSharedPtr sw_frame_decoded{av_frame_alloc(), avframe_deleter};

      // Transfer data from GPU to CPU
      if (av_hwframe_transfer_data(sw_frame_decoded.get(), frame_decoded.get(), 0) < 0) {
        throw std::runtime_error("Error transferring frame from GPU to CPU");
      }
      if (av_frame_copy_props(sw_frame_decoded.get(), frame_decoded.get()) < 0) {
        throw std::runtime_error("Copying SW frame properties");
      }

      frame_for_filtering = sw_frame_decoded;
    } else {
      frame_for_filtering = frame_decoded;
    }

    if (!decoded_frame_queues_[side]->push(frame_for_filtering)) {
      return sent;
    }
    note_decoded_frame(side, frame_for_filtering->pts);

    // Send the decoded frame to all right filterers when a single decoder drives all sides.
    if (single_decoder_mode_ && side.is_left()) {
      const Side worker_active_right = Side::Right(active_right_index_for_workers_.load(std::memory_order_relaxed));
      for (auto& pair : decoded_frame_queues_) {
        if (pair.first.is_right()) {
          if (seek_mode_ == SeekMode::Responsive && pair.first != worker_active_right) {
            continue;
          }
          pair.second->push(frame_for_filtering);
          note_decoded_frame(pair.first, frame_for_filtering->pts);
        }
      }
    }
  }

  return sent;
}

void VideoCompare::filter_decoded_frame(const Side& side, AVFrameSharedPtr frame_decoded) {
  // send decoded frame to filterer
  if (!video_filterers_[side]->send(frame_decoded.get())) {
    throw std::runtime_error("Error while feeding the filter graph");
  }

  while (true) {
    AVFrameUniquePtr frame_filtered{av_frame_alloc(), avframe_deleter};

    // get next filtered frame
    if (!video_filterers_[side]->receive(frame_filtered.get())) {
      break;
    }

    if (!filtered_frame_queues_[side]->push(std::move(frame_filtered))) {
      return;
    }
  }

  return;
}

void VideoCompare::filter_video(const Side& side) {
  ScopedLogSide scoped_log_side(side);

  try {
    while (keep_running()) {
      if (filtered_frame_queues_[side]->is_stopped()) {
        if (is_side_seeking(side)) {
          ready_to_seek_.set(ReadyToSeek::ProcessorThread::Filterer, side);
          notify_pipeline_state_changed();
        }

        wait_for_pipeline_state_change("filter_idle", PIPELINE_IDLE_WAIT_MS, [&]() {
          return !filtered_frame_queues_[side]->is_stopped();
        });
        continue;
      }

      AVFrameSharedPtr frame_to_filter;

      if (decoded_frame_queues_[side]->pop(frame_to_filter)) {
        filter_decoded_frame(side, frame_to_filter);
      } else if (decoded_frame_queues_[side]->is_stopped() || is_side_seeking(side)) {
        // Close the filter source
        video_filterers_[side]->close_src();

        // Flush the filter graph
        filter_decoded_frame(side, nullptr);

        // Stop filtering
        filtered_frame_queues_[side]->stop();
        notify_pipeline_state_changed();
      }
    }
  } catch (...) {
    exception_holder_.store_current_exception();
    quit_all_queues();
  }
}

void VideoCompare::format_convert_video(const Side& side) {
  ScopedLogSide scoped_log_side(side);

  try {
    while (keep_running()) {
      if (converted_frame_queues_[side]->is_stopped()) {
        if (is_side_seeking(side)) {
          ready_to_seek_.set(ReadyToSeek::ProcessorThread::Converter, side);
          notify_pipeline_state_changed();
        }

        wait_for_pipeline_state_change("convert_idle", PIPELINE_IDLE_WAIT_MS, [&]() {
          return !converted_frame_queues_[side]->is_stopped();
        });
        continue;
      }

      AVFrameUniquePtr frame_filtered{nullptr, avframe_deleter};

      if (filtered_frame_queues_[side]->pop(frame_filtered)) {
        // Timed without the queue push below: push blocks while the display waits on the other side, which is not conversion time.
        AVFrameUniquePtr frame_converted{nullptr, avframe_deleter};
        {
          PerfScopedTimer convert_timer("pipeline." + side.to_string() + ".format_convert_us");

          // scale and convert pixel format before pushing to frame queue for displaying
          frame_converted = acquire_converted_frame(side);

          if (av_frame_copy_props(frame_converted.get(), frame_filtered.get()) < 0) {
            throw std::runtime_error("Copying filtered frame properties");
          }
          (*format_converters_[side])(frame_filtered.get(), frame_converted.get());
        }

        converted_frame_queues_[side]->push(std::move(frame_converted));
      } else if (filtered_frame_queues_[side]->is_stopped() || is_side_seeking(side)) {
        // Stop filtering
        converted_frame_queues_[side]->stop();
        notify_pipeline_state_changed();
      }
    }
  } catch (...) {
    exception_holder_.store_current_exception();
    quit_all_queues();
  }
}

bool VideoCompare::keep_running() const {
  return !display_->get_quit() && !exception_holder_.has_exception();
}

void VideoCompare::notify_pipeline_state_changed() {
  pipeline_wakeup_generation_.fetch_add(1, std::memory_order_release);
  pipeline_wakeup_.notify_all();
}

void VideoCompare::wait_for_pipeline_state_change(const char* reason, const uint32_t timeout_ms) {
  wait_for_pipeline_state_change(reason, timeout_ms, []() { return false; });
}

void VideoCompare::wait_for_pipeline_state_change(const char* reason, const uint32_t timeout_ms, const std::function<bool()>& should_wake) {
  const uint64_t observed_generation = pipeline_wakeup_generation_.load(std::memory_order_acquire);
  const int64_t perf_start_us = PerfMetrics::instance().enabled() ? PerfMetrics::now_us() : 0;
  const std::string prefix = std::string("pipeline.wait.") + reason;

  if (disable_pipeline_wakeup_) {
    sleep_for_ms(SLEEP_PERIOD_MS);
    if (perf_start_us != 0 && PerfMetrics::instance().enabled()) {
      PerfMetrics::instance().record_value(prefix + "_us", static_cast<double>(PerfMetrics::now_us() - perf_start_us), "us");
      PerfMetrics::instance().increment_counter(prefix + ".disabled_sleep");
    }
    return;
  }

  std::unique_lock<std::mutex> lock(pipeline_wakeup_mutex_);
  const bool signaled = pipeline_wakeup_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() {
    return should_wake() || pipeline_wakeup_generation_.load(std::memory_order_acquire) != observed_generation || !keep_running();
  });

  if (perf_start_us != 0 && PerfMetrics::instance().enabled()) {
    PerfMetrics::instance().record_value(prefix + "_us", static_cast<double>(PerfMetrics::now_us() - perf_start_us), "us");
    PerfMetrics::instance().increment_counter(prefix + (signaled ? ".signaled" : ".timeout"));
  }
}

void VideoCompare::quit_all_queues() {
  for (const auto& pair : demuxers_) {
    const Side& side = pair.first;

    converted_frame_queues_[side]->quit();
    filtered_frame_queues_[side]->quit();
    decoded_frame_queues_[side]->quit();
    packet_queues_[side]->quit();
  }
  notify_pipeline_state_changed();
}

AVRational VideoCompare::compute_right_time_multiplier(const Side& right_side) const {
  if (time_shift_.multiplier.num != time_shift_.multiplier.den) {
    return time_shift_.multiplier;
  }
  return playback_timing::frame_rate_matching_multiplier(demuxers_.at(LEFT)->guess_frame_rate(), demuxers_.at(right_side)->guess_frame_rate());
}

bool VideoCompare::compute_single_decoder_mode(const int right_time_shift, const AVRational& right_time_multiplier) const {
  const auto left_source_start_it = source_start_pts_.find(LEFT);
  const int64_t left_source_start_pts = left_source_start_it != source_start_pts_.end() ? left_source_start_it->second : 0;
  bool all_source_starts_match_left = true;
  for (const auto& pair : source_start_pts_) {
    if (pair.first.is_right() && pair.second != left_source_start_pts) {
      all_source_starts_match_left = false;
      break;
    }
  }

  return same_decoded_video_both_sides_ && all_source_starts_match_left && (av_q2d(right_time_multiplier) == 1.0) && (abs(right_time_shift) < NEAR_ZERO_TIME_SHIFT_THRESHOLD);
}

void VideoCompare::update_decoder_mode(const int right_time_shift, const AVRational& right_time_multiplier) {
  const bool next_single_decoder_mode = compute_single_decoder_mode(right_time_shift, right_time_multiplier);
  const bool previous_single_decoder_mode = single_decoder_mode_.exchange(next_single_decoder_mode);

  auto& metrics = PerfMetrics::instance();
  if (metrics.enabled()) {
    metrics.set_gauge("pipeline.single_decoder_mode", next_single_decoder_mode ? 1.0 : 0.0, "bool");
    if (next_single_decoder_mode != previous_single_decoder_mode) {
      metrics.increment_counter(next_single_decoder_mode ? "pipeline.single_decoder_mode.entered" : "pipeline.single_decoder_mode.left");
    }
  }
}

void VideoCompare::note_decoded_frame(const Side& side, const int64_t pts) {
  auto& detection_state = media_frame_detection_states_.at(side);
  auto& last_pts = detection_state.last_counted_pts;
  const int64_t previous_pts = last_pts.exchange(pts, std::memory_order_relaxed);

  if (previous_pts == pts) {
    return;
  }

  const int decoded_count = detection_state.decoded_count.fetch_add(1, std::memory_order_relaxed) + 1;

  if (decoded_count == 1) {
    detection_state.cardinality.store(MediaFrameCardinality::SingleFrame, std::memory_order_relaxed);
  } else if (decoded_count >= 2) {
    detection_state.cardinality.store(MediaFrameCardinality::MultiFrame, std::memory_order_relaxed);
  }
}

bool VideoCompare::is_side_seeking(const Side& side) const {
  auto it = side_seeking_.find(side);
  return it != side_seeking_.end() && it->second.load(std::memory_order_relaxed);
}

void VideoCompare::set_side_seeking(const Side& side, const bool seeking) {
  auto it = side_seeking_.find(side);
  if (it != side_seeking_.end()) {
    it->second.store(seeking, std::memory_order_relaxed);
    notify_pipeline_state_changed();
  }
}

void VideoCompare::set_sides_seeking(const std::vector<Side>& sides, const bool seeking) {
  for (const auto& side : sides) {
    set_side_seeking(side, seeking);
  }
}

void VideoCompare::clear_all_side_seeking() {
  for (auto& pair : side_seeking_) {
    pair.second.store(false, std::memory_order_relaxed);
  }
  notify_pipeline_state_changed();
}

void VideoCompare::refresh_side_filter_metadata(const Side& side, const std::string& filters) {
  if (side.is_left()) {
    left_video_metadata_.set(MetadataProperties::FILTERS, filters);
  } else {
    right_video_info_[side].metadata.set(MetadataProperties::FILTERS, filters);
  }
}

void VideoCompare::refresh_side_hardware_metadata(const Side& side) {
  const auto& decoder = video_decoders_[side];
  const std::string value = decoder->is_hw_accelerated() ? decoder->hw_accel_name() : "None";
  if (config_.verbose) {
    sa_log_info(side, "Metadata: hardware acceleration is now " + value);
  }

  if (side.is_left()) {
    left_video_metadata_.set(MetadataProperties::HARDWARE_ACCELERATION, value);
  } else {
    right_video_info_[side].metadata.set(MetadataProperties::HARDWARE_ACCELERATION, value);
  }
}

bool VideoCompare::handle_pending_crop_request(const Side& active_right) {
  const PendingCropRequest crop_request = display_->get_and_clear_pending_crop_request();
  if (!crop_request.clear_requested && !crop_request.valid) {
    return false;
  }

  const video_filter_state::InteractiveCropTargets crop_targets = video_filter_state::resolve_interactive_crop_targets(crop_request.apply_left, crop_request.apply_right, crop_request.swap_left_right, crop_request.right_target_index);
  const video_filter_state::SelectedRight selected_right = video_filter_state::selected_right(crop_targets.right_index, right_video_info_.size());
  const Side resolved_left_side = LEFT;
  const Side resolved_right_side = selected_right.valid ? Side::Right(selected_right.index) : active_right;

  static constexpr int kMinCropDimension = 2;

  struct PreparedSideCrop {
    bool valid{false};
    bool no_content_intersection{false};
    SDL_Rect mapped{};
    SDL_Rect composed{};
  };

  auto prepare_crop_for_side = [&](const Side& side) -> PreparedSideCrop {
    PreparedSideCrop result;

    const int side_w = std::max(1, static_cast<int>(video_filterers_[side]->dest_width()));
    const int side_h = std::max(1, static_cast<int>(video_filterers_[side]->dest_height()));
    const std::pair<int, int> crop_space = video_filterers_[side]->crop_space_dimensions();
    if (canvas_width_ == 0 || canvas_height_ == 0) {
      return result;
    }
    if (side_w < kMinCropDimension || side_h < kMinCropDimension || crop_space.first < kMinCropDimension || crop_space.second < kMinCropDimension) {
      return result;
    }
    const auto clamp_to = [](const int value, const int min_value, const int max_value) { return std::max(min_value, std::min(value, max_value)); };

    SDL_Rect mapped;
    if (config_.conversion_fit == ConversionFit::Native) {
      const MappedContentRect mapped_content =
          canvas_selection_to_content_crop(ConversionFit::Native, static_cast<int>(canvas_width_), static_cast<int>(canvas_height_), side_w, side_h, {crop_request.rect.x, crop_request.rect.y, crop_request.rect.w, crop_request.rect.h});
      if (!mapped_content.valid) {
        result.no_content_intersection = true;
        return result;
      }
      mapped = {
          clamp_to(mapped_content.x, 0, side_w - 1),
          clamp_to(mapped_content.y, 0, side_h - 1),
          std::max(kMinCropDimension, mapped_content.width),
          std::max(kMinCropDimension, mapped_content.height),
      };
    } else {
      // Stretch mapping is the pre-helper formula so a positive 1px canvas selection
      // that rounds to 0 is still lifted to kMinCropDimension (see tests/test_conversion_geometry.cpp).
      mapped = {
          clamp_to(static_cast<int>(std::llround(static_cast<double>(crop_request.rect.x) * side_w / canvas_width_)), 0, side_w - 1),
          clamp_to(static_cast<int>(std::llround(static_cast<double>(crop_request.rect.y) * side_h / canvas_height_)), 0, side_h - 1),
          std::max(kMinCropDimension, static_cast<int>(std::llround(static_cast<double>(crop_request.rect.w) * side_w / canvas_width_))),
          std::max(kMinCropDimension, static_cast<int>(std::llround(static_cast<double>(crop_request.rect.h) * side_h / canvas_height_))),
      };
    }
    mapped.w = std::min(mapped.w, side_w - mapped.x);
    mapped.h = std::min(mapped.h, side_h - mapped.y);
    if (mapped.w < kMinCropDimension || mapped.h < kMinCropDimension) {
      return result;
    }

    const CropState previous = video_filter_state::current_crop_from_history(crop_history_[side]);
    const CropState composed_state = video_filter_state::map_display_rect_to_crop_space({mapped.x, mapped.y, mapped.w, mapped.h}, side_w, side_h, previous, crop_space.first, crop_space.second);
    if (composed_state.rect.w < kMinCropDimension || composed_state.rect.h < kMinCropDimension) {
      return result;
    }

    result.valid = true;
    result.mapped = mapped;
    result.composed = {composed_state.rect.x, composed_state.rect.y, composed_state.rect.w, composed_state.rect.h};
    return result;
  };

  std::vector<Side> affected;
  auto commit_crop_for_side = [&](const Side& side, const PreparedSideCrop& prepared) {
    const CropState next{{prepared.composed.x, prepared.composed.y, prepared.composed.w, prepared.composed.h}, true};
    if (!push_crop_state_to_side(side, next)) {
      return false;
    }
    affected.push_back(side);
    return true;
  };

  bool crop_changed = false;
  if (crop_request.clear_requested) {
    return undo_last_crop_operation();
  } else if (crop_request.valid) {
    const bool apply_both = crop_targets.apply_to_left && crop_targets.apply_to_right;
    const bool left_supported = !crop_targets.apply_to_left || (video_filterers_.find(resolved_left_side) != video_filterers_.end() && video_filterers_.at(resolved_left_side)->interactive_crop_supported());
    const bool right_supported = !crop_targets.apply_to_right || (video_filterers_.find(resolved_right_side) != video_filterers_.end() && video_filterers_.at(resolved_right_side)->interactive_crop_supported());
    if (!left_supported || !right_supported) {
      if (crop_request.apply_left && crop_request.apply_right) {
        display_->notify_user("Cannot apply crop: post-filters change spatial coordinates");
      } else if (crop_request.apply_left) {
        display_->notify_user("Cannot crop left: post-filters change spatial coordinates");
      } else {
        display_->notify_user("Cannot crop right: post-filters change spatial coordinates");
      }
      return false;
    }

    const PreparedSideCrop left_prep = crop_targets.apply_to_left ? prepare_crop_for_side(resolved_left_side) : PreparedSideCrop{};
    const PreparedSideCrop right_prep = crop_targets.apply_to_right ? prepare_crop_for_side(resolved_right_side) : PreparedSideCrop{};

    if (apply_both) {
      if (!left_prep.valid || !right_prep.valid) {
        if (left_prep.no_content_intersection || right_prep.no_content_intersection) {
          display_->notify_user("Crop selection does not intersect content on both sides");
        }
      } else {
        crop_changed = commit_crop_for_side(resolved_left_side, left_prep) || crop_changed;
        crop_changed = commit_crop_for_side(resolved_right_side, right_prep) || crop_changed;
      }
    } else {
      if (crop_targets.apply_to_left) {
        if (!left_prep.valid) {
          if (left_prep.no_content_intersection && config_.conversion_fit == ConversionFit::Native) {
            display_->notify_user(string_sprintf("Crop selection does not intersect %s content", resolved_left_side.to_string().c_str()));
          }
        } else {
          crop_changed = commit_crop_for_side(resolved_left_side, left_prep) || crop_changed;
        }
      }
      if (crop_targets.apply_to_right) {
        if (!right_prep.valid) {
          if (right_prep.no_content_intersection && config_.conversion_fit == ConversionFit::Native) {
            display_->notify_user(string_sprintf("Crop selection does not intersect %s content", resolved_right_side.to_string().c_str()));
          }
        } else {
          crop_changed = commit_crop_for_side(resolved_right_side, right_prep) || crop_changed;
        }
      }
    }
  }

  if (!crop_changed) {
    return false;
  }

  record_crop_operation(affected);
  scope_update_state_.reset();
  return true;
}

bool VideoCompare::push_crop_state_to_side(const Side& dest, const CropState& source) {
  CropState next;
  if (!video_filter_state::record_crop_if_changed(crop_history_[dest], video_filterers_.at(dest)->crop_state(), source, next)) {
    return false;
  }
  return video_filterers_.at(dest)->set_crop_state(next);
}

bool VideoCompare::pop_crop_state_from_side(const Side& dest) {
  auto& history = crop_history_[dest];
  if (history.empty()) {
    return false;
  }
  history.pop_back();
  return video_filterers_.at(dest)->set_crop_state(video_filter_state::current_crop_from_history(history));
}

void VideoCompare::record_crop_operation(std::vector<Side> sides) {
  if (!sides.empty()) {
    crop_operations_.push_back(std::move(sides));
  }
}

bool VideoCompare::undo_last_crop_operation() {
  if (crop_operations_.empty()) {
    return false;
  }
  const std::vector<Side> sides = crop_operations_.back();
  crop_operations_.pop_back();
  bool changed = false;
  for (const Side& side : sides) {
    changed = pop_crop_state_from_side(side) || changed;
  }
  if (changed) {
    scope_update_state_.reset();
  }
  return changed;
}

bool VideoCompare::handle_pending_crop_copy() {
  const PendingCropCopy pending = display_->get_and_clear_pending_crop_copy();
  if (pending.request == CropCopyRequest::None) {
    return false;
  }

  const video_filter_state::CropCopyPlan plan = video_filter_state::resolve_crop_copy(pending.request, pending.swap_left_right, pending.right_target_index, right_video_info_.size());
  if (!plan.valid) {
    return false;
  }

  const Side source_side = plan.source_is_left ? LEFT : Side::Right(plan.source_right_index);
  if (video_filterers_.find(source_side) == video_filterers_.end()) {
    return false;
  }
  const CropState source = video_filterers_.at(source_side)->crop_state();
  const std::pair<int, int> source_space = video_filterers_.at(source_side)->crop_space_dimensions();

  std::vector<Side> destinations;
  if (plan.dest_is_left) {
    destinations.push_back(LEFT);
  }
  if (plan.copy_to_all_rights) {
    for (const auto& pair : video_filterers_) {
      if (pair.first.is_right()) {
        destinations.push_back(pair.first);
      }
    }
  } else if (!plan.dest_is_left) {
    destinations.push_back(Side::Right(plan.dest_right_index));
  }

  std::vector<Side> affected;
  for (const Side& dest : destinations) {
    if (video_filterers_.find(dest) == video_filterers_.end()) {
      continue;
    }
    const std::pair<int, int> dest_space = video_filterers_.at(dest)->crop_space_dimensions();
    const CropState mapped = video_filter_state::map_crop_state(source, source_space.first, source_space.second, dest_space.first, dest_space.second);
    if (push_crop_state_to_side(dest, mapped)) {
      affected.push_back(dest);
    }
  }

  if (affected.empty()) {
    return false;
  }

  if (pending.request == CropCopyRequest::LeftToAllRights) {
    display_->notify_user("Copied left crop to all right videos");
  } else {
    display_->notify_user("Copied right crop to left");
  }

  record_crop_operation(affected);
  scope_update_state_.reset();
  return true;
}

bool VideoCompare::handle_pending_crop_clear() {
  const PendingCropClear pending = display_->get_and_clear_pending_crop_clear();
  if (pending.request == CropClearRequest::None) {
    return false;
  }

  const video_filter_state::CropClearPlan plan = video_filter_state::resolve_crop_clear(pending.request, pending.swap_left_right, pending.right_target_index, right_video_info_.size());
  if (!plan.valid) {
    return false;
  }

  const Side dest = plan.dest_is_left ? LEFT : Side::Right(plan.dest_right_index);
  if (video_filterers_.find(dest) == video_filterers_.end()) {
    return false;
  }
  if (!push_crop_state_to_side(dest, CropState{})) {
    return false;
  }

  if (pending.request == CropClearRequest::VisualLeft) {
    display_->notify_user("Cleared left crop");
  } else {
    display_->notify_user("Cleared right crop");
  }

  record_crop_operation({dest});
  scope_update_state_.reset();
  return true;
}

void VideoCompare::publish_settings_snapshot() {
  SettingsSnapshot snapshot;
  if (tone_state_ != nullptr) {
    const ToneSettings tone = tone_state_->get();
    snapshot.set(SettingId::ToneMode, tone_mode_cli_name(tone.mode));
    snapshot.set(SettingId::ToneExposure, string_sprintf("%.1f", tone.exposure_ev));
    snapshot.set(SettingId::TonePeakNits, string_sprintf("%.0f", tone.peak_nits));
    snapshot.set(SettingId::ToneLook, tone.preview_look ? "on" : "off");
  }
  snapshot.set(SettingId::Dither, dither_enabled_ ? "on" : "off");
  snapshot.set(SettingId::SeekMode, seek_mode_ == SeekMode::Legacy ? "legacy" : "responsive");
  snapshot.set(SettingId::SeekAccuracy, seek_accuracy_ == SeekAccuracy::Exact ? "exact" : (seek_accuracy_ == SeekAccuracy::Hybrid ? "hybrid" : "keyframe"));
  snapshot.set(SettingId::AutoLoop, auto_loop_mode_ == Display::Loop::ForwardOnly ? "on" : (auto_loop_mode_ == Display::Loop::PingPong ? "pp" : "off"));
  if (frame_buffer_on_demand_) {
    // set_auto_loop_mode refuses a non-Off mode here; the dialog greys the row instead of saving a value that cannot apply.
    snapshot.set_disabled(SettingId::AutoLoop, "Not available: this session uses 'Rebuild history on demand'");
  }
  // The decoder each side uses now: the same "Hardware Acceleration" values the metadata overlay shows (it follows an auto reopen in software).
  const auto active_right_info = right_video_info_.find(Side::Right(active_right_index_));
  if (active_right_info != right_video_info_.end()) {
    set_hw_decoder_snapshot(&snapshot, left_video_metadata_.get(MetadataProperties::HARDWARE_ACCELERATION), active_right_info->second.metadata.get(MetadataProperties::HARDWARE_ACCELERATION));
  }
  display_->set_settings_snapshot(snapshot);
}

void VideoCompare::announce_mode_change(const std::string& message, std::string* notification) {
  if (notification != nullptr) {
    *notification = message;
  }
  display_->notify_user(message);
}

bool VideoCompare::apply_tone_settings(const ToneSettings& next) {
  if (tone_state_ == nullptr) {
    return false;
  }
  const ToneSettings previous = tone_state_->get();
  if (!tone_state_->set(next)) {
    return false;
  }
  // The tone mode and the preview look are preferences: kept for the next start. The exposure depends on the content and the source peak
  // is only changed in the settings dialog (which saves it): neither is saved here.
  if (next.mode != previous.mode) {
    display_->save_runtime_preference(SettingId::ToneMode, tone_mode_cli_name(next.mode));
  }
  if (next.preview_look != previous.preview_look) {
    display_->save_runtime_preference(SettingId::ToneLook, next.preview_look ? "on" : "off");
  }
  for (auto& pair : video_filterers_) {
    pair.second->sync_tone_state();
  }
  scope_update_state_.reset();
  return true;
}

bool VideoCompare::set_tone_mode(const ToneMode mode, std::string* notification) {
  if (tone_state_ == nullptr) {
    return false;
  }
  ToneSettings next = tone_state_->get();
  next.mode = mode;
  if (!apply_tone_settings(next)) {
    return false;
  }
  announce_mode_change(string_sprintf("Tone set to '%s' (refreshing current position)", tone_mode_label(mode)), notification);
  return true;
}

bool VideoCompare::set_tone_exposure(const double exposure_ev, std::string* notification) {
  if (tone_state_ == nullptr) {
    return false;
  }
  ToneSettings next = tone_state_->get();
  next.exposure_ev = clamp_exposure_ev(exposure_ev);
  if (!apply_tone_settings(next)) {
    return false;
  }
  announce_mode_change(string_sprintf("Exposure set to %+.1f EV%s (refreshing current position)", next.exposure_ev, next.mode == ToneMode::Off ? " (no effect in 'Raw HDR')" : ""), notification);
  return true;
}

bool VideoCompare::set_tone_peak_nits(const double peak_nits, std::string* notification) {
  if (tone_state_ == nullptr) {
    return false;
  }
  ToneSettings next = tone_state_->get();
  next.peak_nits = std::min(10000.0, std::max(1.0, std::round(peak_nits)));
  if (!apply_tone_settings(next)) {
    return false;
  }
  announce_mode_change(string_sprintf("Source peak set to %.0f nits%s (refreshing current position)", next.peak_nits, next.mode == ToneMode::Bt2390 ? "" : " (used by SDR BT.2390 only)"), notification);
  return true;
}

bool VideoCompare::set_tone_look(const bool enabled, std::string* notification) {
  if (tone_state_ == nullptr) {
    return false;
  }
  ToneSettings next = tone_state_->get();
  next.preview_look = enabled;
  if (!apply_tone_settings(next)) {
    return false;
  }
  announce_mode_change(string_sprintf("Preview look set to '%s'%s (refreshing current position)", enabled ? "ON" : "OFF", next.mode == ToneMode::Mobius ? "" : " (used by SDR Mobius only)"), notification);
  return true;
}

bool VideoCompare::set_dither_enabled(const bool enabled, std::string* notification) {
  if (dither_enabled_ == enabled) {
    return false;
  }
  dither_enabled_ = enabled;
  display_->save_runtime_preference(SettingId::Dither, enabled ? "on" : "off");
  pending_dither_change_ = true;
  scope_update_state_.reset();
  announce_mode_change(string_sprintf("Dither set to '%s'%s (refreshing current position)", dither_enabled_ ? "ON" : "OFF", use_10_bpc_ ? " (no effect in 10-bit mode)" : ""), notification);
  return true;
}

void VideoCompare::set_seek_mode(const SeekMode mode, std::string* notification) {
  if (seek_mode_ == mode) {
    return;
  }
  seek_mode_ = mode;
  display_->save_runtime_preference(SettingId::SeekMode, mode == SeekMode::Legacy ? "legacy" : "responsive");
  announce_mode_change(string_sprintf("Seek mode set to '%s'", seek_mode_name(seek_mode_)), notification);
}

void VideoCompare::set_seek_accuracy(const SeekAccuracy accuracy, std::string* notification) {
  if (seek_accuracy_ == accuracy) {
    return;
  }
  seek_accuracy_ = accuracy;
  display_->save_runtime_preference(SettingId::SeekAccuracy, accuracy == SeekAccuracy::Exact ? "exact" : (accuracy == SeekAccuracy::Hybrid ? "hybrid" : "keyframe"));
  announce_mode_change(string_sprintf("Seek accuracy set to '%s'", seek_accuracy_name(seek_accuracy_)), notification);
}

void VideoCompare::set_auto_loop_mode(const Display::Loop mode, std::string* notification) {
  if (auto_loop_mode_ == mode) {
    return;
  }
  if (mode != Display::Loop::Off && frame_buffer_on_demand_) {
    // main.cpp rejects the same pair of options at start; the on-demand buffer never reports "full".
    announce_mode_change("Auto-loop is not available with --frame-buffer-on-demand", notification);
    return;
  }
  auto_loop_mode_ = mode;
  announce_mode_change(string_sprintf("Auto-loop set to '%s'%s", mode == Display::Loop::ForwardOnly ? "forward" : (mode == Display::Loop::PingPong ? "ping-pong" : "off"), mode == Display::Loop::Off ? "" : " (starts when the buffer is full)"),
                       notification);
}

bool VideoCompare::apply_pending_setting_changes(std::string* notification) {
  bool refresh = false;
  for (const SettingChange& change : display_->take_pending_setting_changes()) {
    const bool on = change.value == "on";
    switch (change.id) {
      case SettingId::ToneMode: {
        ToneMode mode = ToneMode::Mobius;
        if (parse_tone_mode(change.value, &mode)) {
          refresh = set_tone_mode(mode, notification) || refresh;
        }
        break;
      }
      case SettingId::ToneExposure:
        refresh = set_tone_exposure(std::strtod(change.value.c_str(), nullptr), notification) || refresh;
        break;
      case SettingId::TonePeakNits: {
        const double nits = std::strtod(change.value.c_str(), nullptr);
        if (nits > 0.0) {
          refresh = set_tone_peak_nits(nits, notification) || refresh;
        }
        break;
      }
      case SettingId::ToneLook:
        refresh = set_tone_look(on, notification) || refresh;
        break;
      case SettingId::Dither:
        refresh = set_dither_enabled(on, notification) || refresh;
        break;
      case SettingId::SeekMode:
        if (change.value == "responsive" || change.value == "legacy") {
          set_seek_mode(change.value == "legacy" ? SeekMode::Legacy : SeekMode::Responsive, notification);
        }
        break;
      case SettingId::SeekAccuracy:
        if (change.value == "keyframe") {
          set_seek_accuracy(SeekAccuracy::Keyframe, notification);
        } else if (change.value == "hybrid") {
          set_seek_accuracy(SeekAccuracy::Hybrid, notification);
        } else if (change.value == "exact") {
          set_seek_accuracy(SeekAccuracy::Exact, notification);
        }
        break;
      case SettingId::AutoLoop:
        if (change.value == "off") {
          set_auto_loop_mode(Display::Loop::Off, notification);
        } else if (change.value == "on") {
          set_auto_loop_mode(Display::Loop::ForwardOnly, notification);
        } else if (change.value == "pp") {
          set_auto_loop_mode(Display::Loop::PingPong, notification);
        }
        break;
      default:
        break;  // owned by Display, applied there
    }
  }
  return refresh;
}

bool VideoCompare::handle_pending_mode_requests(std::string* notification) {
  bool force_seek_current_position = false;

  auto notify_mode_change = [&](const std::string& message) {
    if (notification != nullptr) {
      *notification = message;
    }
    display_->notify_user(message);
  };

  // Changes made in the settings dialog (absolute values), applied before the shortcut requests below.
  if (apply_pending_setting_changes(notification)) {
    force_seek_current_position = true;
  }

  if (display_->get_toggle_seek_mode_requested()) {
    set_seek_mode((seek_mode_ == SeekMode::Responsive) ? SeekMode::Legacy : SeekMode::Responsive, notification);
  }

  const int seek_accuracy_delta = display_->get_seek_accuracy_delta();
  if (seek_accuracy_delta != 0) {
    set_seek_accuracy(cycle_seek_accuracy(seek_accuracy_, seek_accuracy_delta), notification);
  }

  const int tone_mapping_delta = display_->get_tone_mapping_delta();
  const int tone_exposure_delta = display_->get_tone_exposure_delta();
  if ((tone_mapping_delta != 0 || tone_exposure_delta != 0) && tone_state_ != nullptr) {
    const ToneSettings current = tone_state_->get();
    ToneSettings next = current;
    std::string description;

    if (tone_mapping_delta != 0) {
      next.mode = cycle_tone_mode(current.mode, tone_mapping_delta);
      description = string_sprintf("Tone set to '%s'", tone_mode_label(next.mode));
    }
    if (tone_exposure_delta != 0) {
      if (next.mode == ToneMode::Off) {
        if (tone_mapping_delta == 0) {
          notify_mode_change("Exposure has no effect in 'Raw HDR'");
        }
      } else {
        constexpr int exposure_steps = static_cast<int>((TONE_EXPOSURE_MAX_EV - TONE_EXPOSURE_MIN_EV) / TONE_EXPOSURE_STEP_EV) + 1;
        const int index = static_cast<int>(std::lround((clamp_exposure_ev(current.exposure_ev) - TONE_EXPOSURE_MIN_EV) / TONE_EXPOSURE_STEP_EV));
        const int next_index = ((index + tone_exposure_delta) % exposure_steps + exposure_steps) % exposure_steps;
        next.exposure_ev = TONE_EXPOSURE_MIN_EV + next_index * TONE_EXPOSURE_STEP_EV;
        description = string_sprintf("%sExposure set to %+.1f EV", description.empty() ? "" : (description + ", ").c_str(), next.exposure_ev);
      }
    }

    if (!description.empty()) {
      if (apply_tone_settings(next)) {
        force_seek_current_position = true;
        notify_mode_change(description + " (refreshing current position)");
      } else {
        notify_mode_change(description + " (unchanged)");
      }
    }
  }

  if (display_->get_bit_depth_toggle_requested()) {
    use_10_bpc_ = !use_10_bpc_;
    display_->save_runtime_preference(SettingId::TenBpc, use_10_bpc_ ? "on" : "off");
    pending_bit_depth_change_ = true;
    force_seek_current_position = true;
    scope_update_state_.reset();
    notify_mode_change(string_sprintf("Video bit depth set to '%s' (refreshing current position)", use_10_bpc_ ? "10 bits" : "8 bits"));
  }

  if (display_->get_dither_toggle_requested()) {
    set_dither_enabled(!dither_enabled_, notification);
    force_seek_current_position = true;
  }

  return force_seek_current_position;
}

std::vector<Side> VideoCompare::consume_filter_changes() {
  std::vector<Side> changed_sides;
  for (const auto& pair : video_filterers_) {
    if (pair.second->consume_filter_change()) {
      changed_sides.push_back(pair.first);
    }
  }
  return changed_sides;
}

void VideoCompare::dump_debug_info(const int frame_number, const int64_t effective_right_time_shift, const int average_refresh_time) {
  std::cout << "FRAME: " << frame_number << std::endl;
  std::cout << "keep_running()=" << keep_running() << std::endl;
  std::cout << "has_exception()=" << exception_holder_.has_exception() << std::endl;
  std::cout << "seeking=" << seeking_ << std::endl;
  std::cout << "effective_right_time_shift=" << effective_right_time_shift << std::endl;
  std::cout << "single_decoder_mode=" << single_decoder_mode_ << std::endl;
  std::cout << "average_refresh_time=" << average_refresh_time << std::endl;
  std::cout << "active_right_index=" << active_right_index_ << std::endl;

  for (const auto& pair : packet_queues_) {
    std::cout << pair.first.to_string() << " packet demuxer: size=" << pair.second->size() << ", is_stopped=" << pair.second->is_stopped() << ", quit=" << pair.second->is_quit() << std::endl;
  }
  for (const auto& pair : decoded_frame_queues_) {
    std::cout << pair.first.to_string() << " decoder: size=" << pair.second->size() << ", is_stopped=" << pair.second->is_stopped() << ", quit=" << pair.second->is_quit() << std::endl;
  }
  for (const auto& pair : filtered_frame_queues_) {
    std::cout << pair.first.to_string() << " filterer: size=" << pair.second->size() << ", is_stopped=" << pair.second->is_stopped() << ", quit=" << pair.second->is_quit() << std::endl;
  }
  for (const auto& pair : converted_frame_queues_) {
    std::cout << pair.first.to_string() << " format converter: size=" << pair.second->size() << ", is_stopped=" << pair.second->is_stopped() << ", quit=" << pair.second->is_quit() << std::endl;
  }
  for (const auto& pair : media_frame_detection_states_) {
    const MediaFrameCardinality cardinality = pair.second.cardinality.load(std::memory_order_relaxed);
    std::cout << pair.first.to_string() << " media frame cardinality: " << (cardinality == MediaFrameCardinality::Unknown ? "Unknown" : (cardinality == MediaFrameCardinality::SingleFrame ? "SingleFrame" : "MultiFrame")) << std::endl;
  }

  std::cout << "all_are_idle()=" << ready_to_seek_.all_are_idle() << std::endl;

  std::cout << "--------------------------------------------------" << std::endl;
}

struct SideState {
  SideState(const Side& side, const Demuxer* demuxer, const int64_t source_start_pts) : side_(side), start_time_(demuxer->video_start_time() * AV_TIME_TO_SEC), source_start_pts_(source_start_pts), frame_duration_deque_(8) {
    if (start_time_ > 0) {
      sa_log_info(side, string_sprintf("Video has a start time of %s - timestamps will be shifted so they start at zero!", format_position(start_time_, true).c_str()));
    }
  }

  const Side side_;

  const float start_time_;
  const int64_t source_start_pts_;

  std::deque<AVFrameUniquePtr> frames_;
  AVFrameUniquePtr frame_{nullptr, avframe_deleter};

  int64_t first_pts_ = INT64_MIN;
  int64_t pts_ = 0;
  int64_t delta_pts_ = 0;
  int32_t previous_decoded_picture_number_ = -1;
  int32_t decoded_picture_number_ = 0;
  int64_t effective_time_shift_ = 0;

  sorted_flat_deque<int64_t> frame_duration_deque_;

  int last_filter_generation_ = -1;
  unsigned last_hw_fallback_generation_ = 0;
  std::string last_filter_description_;
};

struct SideStateStore {
  explicit SideStateStore(const size_t side_count) {
    states_.reserve(side_count);
    right_states_.reserve(side_count > 0 ? side_count - 1 : 0);
  }

  void emplace(const Side& side, const Demuxer* demuxer, const int64_t source_start_pts) {
    states_.emplace_back(side, demuxer, source_start_pts);
    SideState* state = &states_.back();

    if (side.is_left()) {
      left_state_ = state;
    } else if (side.is_right()) {
      const size_t index = side.right_index();
      if (right_states_.size() <= index) {
        right_states_.resize(index + 1, nullptr);
      }
      right_states_[index] = state;
    }
  }

  SideState& at(const Side& side) {
    if (side.is_left() && left_state_ != nullptr) {
      return *left_state_;
    }

    if (side.is_right()) {
      const size_t index = side.right_index();
      if (index < right_states_.size() && right_states_[index] != nullptr) {
        return *right_states_[index];
      }
    }

    throw std::out_of_range("SideStateStore missing side " + side.to_string());
  }

  const SideState& at(const Side& side) const {
    return const_cast<SideStateStore*>(this)->at(side);
  }

  std::vector<SideState>& states() { return states_; }
  const std::vector<SideState>& states() const { return states_; }

  std::vector<Side> sides() const {
    std::vector<Side> result;
    result.reserve(states_.size());
    for (const auto& state : states_) {
      result.push_back(state.side_);
    }
    return result;
  }

 private:
  std::vector<SideState> states_;
  SideState* left_state_{nullptr};
  std::vector<SideState*> right_states_;
};

void VideoCompare::compare() {
  try {
#ifdef _DEBUG
    std::string previous_state;
#endif

    // Create SideState for all videos
    SideStateStore side_states(demuxers_.size());
    for (const auto& pair : demuxers_) {
      const Side& side = pair.first;
      const auto& demuxer = pair.second;

      side_states.emplace(side, demuxer.get(), source_start_pts_.at(side));
    }

    SideState& left = side_states.at(LEFT);
    // Use active right video
    Side active_right = Side::Right(active_right_index_);
    SideState* right_ptr = &side_states.at(active_right);

    int frame_offset = 0;

    // After "Restart now" the right time shift of the previous session comes back (frame shifts and Auto video sync results).
    int64_t manual_right_time_shift = config_.restart.active ? config_.restart.manual_right_time_shift : 0;
    int64_t static_right_time_shift = time_shift_offset_av_time_ + manual_right_time_shift;
    bool restore_position_pending = config_.restart.active;
    int restore_verify_refreshes = -1;  // >= 0 after the restore seek: refreshes seen while waiting for the restored frame (verbose log)
    int total_right_time_shifted = 0;
    AVRational right_time_multiplier = compute_right_time_multiplier(active_right);
    auto notify_frame_rate_multiplier = [&]() {
      if (right_time_multiplier.num == right_time_multiplier.den) {
        return;
      }

      const std::string left_rate = left_video_metadata_.get(MetadataProperties::FRAME_RATE, "unknown");
      const std::string right_rate = right_video_info_[active_right].metadata.get(MetadataProperties::FRAME_RATE, "unknown");
      display_->notify_user(string_sprintf("FPS mismatch: L %s / R %s; auto speed x%d/%d", left_rate.c_str(), right_rate.c_str(), right_time_multiplier.num, right_time_multiplier.den));
    };
    auto update_display_transport_status = [&]() {
      const ToneSettings tone = tone_state_->get();
      const double right_offset_seconds = static_cast<double>(right_ptr->effective_time_shift_) * AV_TIME_TO_SEC;
      const std::string right_offset =
          right_time_multiplier.num == right_time_multiplier.den
              ? string_sprintf("R offset %+dfr %+.3fs", total_right_time_shifted, right_offset_seconds)
              : string_sprintf("R offset %+dfr %+.3fs x%d/%d", total_right_time_shifted, right_offset_seconds, right_time_multiplier.num, right_time_multiplier.den);
      display_->update_transport_status(seek_mode_name(seek_mode_),
                                        seek_accuracy_name(seek_accuracy_),
                                        tone_mode_label(tone.mode),
                                        tone.mode == ToneMode::Off ? "" : string_sprintf("%+.1f EV", tone.exposure_ev + 0.0),
                                        use_10_bpc_ ? "10 bits" : "8 bits",
                                        use_10_bpc_ ? "" : (dither_enabled_ ? "Dither" : "No dither"),
                                        right_offset);
    };
    notify_frame_rate_multiplier();

    int forward_navigate_frames = 0;

    bool auto_loop_triggered = false;

    // On-demand frame buffer (--frame-buffer-on-demand): only the displayed frame is kept in RAM until
    // previous-frame stepping or an in-buffer loop is requested. The history is then rebuilt by an exact
    // seek (frame_buffer_size_ - 1) frames back, followed by re-decoding forward to the displayed frame.
    struct HistoryRebuildState {
      enum class Phase { Idle, Seeking, Decoding };
      Phase phase{Phase::Idle};
      int64_t end_left_pts{0};
      int pending_previous_steps{0};
      Display::Loop pending_loop{Display::Loop::Off};
      std::chrono::steady_clock::time_point started_at;

      bool active() const { return phase != Phase::Idle; }
    };
    HistoryRebuildState history_rebuild;
    bool history_ready = false;
    static const char* HISTORY_REBUILD_MESSAGE = "Building frame history...";

    // for refreshing the display only
    Timer display_refresh_timer;
    sorted_flat_deque<uint32_t> refresh_time_deque(8);

    // for the full cycle
    Timer full_cycle_timer;
    sorted_flat_deque<uint32_t> full_cycle_time_deque(NOMINAL_FPS_UPDATE_RATE_US / 1000);

    std::string previous_frame_combo_tag;
    int32_t unique_frame_combo_tags_processed = 0;
    std::string fps_message = "Gathering stats... hold onto your pixels!";

    double next_refresh_at = 0;

    struct SeekRefinementState {
      bool active{false};
      bool pending_after_preview{false};
      uint64_t generation{0};
      Side right_side{NONE};
      int64_t target_left_pts{0};
      int64_t target_right_pts{0};

      void cancel() {
        active = false;
        pending_after_preview = false;
        right_side = NONE;
        generation++;
      }

      void request_after_preview(const Side& side, const int64_t left_pts, const int64_t right_pts) {
        active = false;
        pending_after_preview = true;
        right_side = side;
        target_left_pts = left_pts;
        target_right_pts = right_pts;
        generation++;
      }

      void start_pending() {
        if (!pending_after_preview) {
          return;
        }
        active = true;
        pending_after_preview = false;
        generation++;
      }
    };
    SeekRefinementState seek_refinement;

    // When a decode-ahead seek is canceled by a newer seek, the newer (relative) seek is based on the canceled target
    // rather than on the intermediate frame shown when canceling.
    struct SeekBaseOverride {
      bool valid{false};
      uint64_t frame_number{0};
      float left_position{0.0F};
    };
    SeekBaseOverride seek_base_override;

    struct AutoSyncJobState {
      bool active{false};
      size_t right_index{0};
      Side right_side{NONE};
      std::future<AutoSyncResult> future;
      std::shared_ptr<AutoSyncProgress> progress;

      ~AutoSyncJobState() {
        cancel();
      }

      void cancel() {
        if (progress != nullptr) {
          progress->cancel_requested.store(true, std::memory_order_relaxed);
        }
      }
    };
    AutoSyncJobState auto_sync_job;
    bool auto_sync_on_open_pending = config_.auto_sync_on_open && !config_.restart.active;  // a restart keeps the offset it had

    const bool log_event_routing = env_flag_enabled("VIDEO_COMPARE_LOG_EVENT_ROUTING");
    auto pump_pending_events = [&]() {
      SDL_Event event;
      while (SDL_PollEvent(&event) != 0) {
        display_->mark_input_received();

        const uint32_t wid = SDLEventInfo::window_id(event);
        const bool consumed_by_scope = scope_manager_->handle_event(event);
        if (!consumed_by_scope) {
          display_->handle_event(event);
        }

        if (log_event_routing) {
          std::cerr << "[event] type=" << SDLEventInfo::type_name(event.type) << " (" << event.type << ")"
                    << " windowID=" << wid << " -> " << (consumed_by_scope ? "scope" : "display") << std::endl;
        }
      }
    };

    for (uint64_t frame_number = 0;; ++frame_number) {
      PerfScopedTimer compare_loop_timer("compare.loop_us");
      if (PerfMetrics::instance().enabled() && (frame_number % 120) == 0) {
        PerfMetrics::instance().set_gauge("buffer.LEFT.frames", static_cast<double>(left.frames_.size()), "frames");
        if (right_ptr != nullptr) {
          PerfMetrics::instance().set_gauge("buffer." + right_ptr->side_.to_string() + ".frames", static_cast<double>(right_ptr->frames_.size()), "frames");
        }
        PerfMetrics::instance().sample_memory("compare_loop");
      }

      // Set FPS message if needed
      if (display_->get_show_fps()) {
        display_->set_pending_message(fps_message, true);
      }
      if (seek_refinement.active) {
        display_->set_pending_message("Syncing...");
      }

      full_cycle_timer.update();

      // Event model:
      // - Only *one* place pumps SDL events (this main loop).
      // - Scope windows may consume events.
      // - Destruction is deferred: scope windows set close_requested_ and are destroyed later by reconcile().
      display_->begin_input_frame();
      pump_pending_events();

      // Handle scope windows
      const SDL_Rect roi = display_->get_visible_roi_in_single_frame_coordinates();
      const ScopeWindow::Roi scope_window_roi{roi.x, roi.y, roi.w, roi.h};

      for (const auto type : ScopeWindow::all_types()) {
        if (display_->get_toggle_scope_window_requested(type)) {
          const bool opened = scope_manager_->request_toggle(type);
          if (opened) {
            // Ensure the main window retains keyboard focus after opening a scope
            display_->focus_main_window();
            scope_update_state_.reset();
          }
        }
      }

      scope_manager_->set_roi(scope_window_roi);
      scope_manager_->reconcile();
      if (scope_manager_->has_fatal_error()) {
        throw std::runtime_error(scope_manager_->fatal_error_message());
      }
      if (scope_manager_->consume_refresh_request()) {
        scope_update_state_.reset();
      }

      if (!keep_running()) {
        if (display_->restart_requested() && !exception_holder_.has_exception()) {
          // "Restart now": what the next session needs to show the same thing (docs/restart-settings-plan.md).
          RestartState& state = restart_state_;
          state.active = true;
          state.changed_keys = display_->pending_restart_keys();
          if (frame_offset >= 0 && static_cast<size_t>(frame_offset) < left.frames_.size() && left.frames_[frame_offset] != nullptr) {
            state.left_frame_pts = left.frames_[frame_offset]->pts;
            state.position_seconds = static_cast<double>(state.left_frame_pts + left.source_start_pts_ - common_source_start_pts_) * AV_TIME_TO_SEC;
            state.position_known = true;
          }
          state.active_right_index = active_right_index_;
          state.manual_right_time_shift = manual_right_time_shift;
          state.tone = tone_state_->get();
          state.dither = dither_enabled_;
          state.use_10_bpc = use_10_bpc_;
          state.seek_mode = seek_mode_;
          state.seek_accuracy = seek_accuracy_;
          state.auto_loop_mode = auto_loop_mode_;
          const auto scope_types = ScopeWindow::all_types();
          for (size_t i = 0; i < scope_types.size() && i < 3; ++i) {
            state.scopes_open[i] = scope_manager_->is_open(scope_types[i]);
          }
          state.view = display_->capture_restart_view();
          if (config_.verbose) {
            std::string keys;
            for (const std::string& key : state.changed_keys) {
              keys += (keys.empty() ? "" : ", ") + key;
            }
            std::cout << string_sprintf("Restart: left frame pts %lld (%.6f s), right %zu, right time shift %+.6f s, %s; changed: %s", static_cast<long long>(state.left_frame_pts), state.position_seconds, active_right_index_ + 1,
                                        static_cast<double>(manual_right_time_shift) * AV_TIME_TO_SEC, state.view.playing ? "playing" : "paused", keys.empty() ? "none" : keys.c_str())
                      << std::endl;
          }
        }
        auto_sync_job.cancel();
        break;
      }

#ifdef _DEBUG
      if ((frame_number % 100) == 0) {
        dump_debug_info(frame_number, right_ptr->effective_time_shift_, refresh_time_deque.average());
      }
#endif

      const int format_conversion_sws_flags = determine_sws_flags(display_->get_fast_input_alignment());
      bool force_seek_new_active_right = false;
      // Update active right video index from display and switch if changed
      size_t new_active_index = display_->get_active_right_index();
      if (new_active_index != active_right_index_) {
        active_right_index_ = new_active_index;
        active_right_index_for_workers_.store(active_right_index_, std::memory_order_relaxed);
        active_right = Side::Right(active_right_index_);
        right_ptr = &side_states.at(active_right);
        force_seek_new_active_right = seek_mode_ == SeekMode::Responsive;
        right_time_multiplier = compute_right_time_multiplier(active_right);

        keyframe_navigation_.reset_session();

        display_->update_right_video(right_video_info_[active_right].file_name, right_video_info_[active_right].metadata);
        display_->set_frame_rates(av_q2d(demuxers_.at(LEFT)->guess_frame_rate()), av_q2d(demuxers_.at(active_right)->guess_frame_rate()));
        notify_frame_rate_multiplier();
        scope_update_state_.reset();
      }
      // Update format converter flags for all videos
      for (auto& pair : format_converters_) {
        pair.second->set_pending_flags(format_conversion_sws_flags);
      }

      // Allow 50 ms of lag without resetting timer (and ticking playback)
      if (display_->get_tick_playback() || (display_->get_possibly_tick_playback() && (timer_->us_until_target() < -50000))) {
        timer_->reset();
      }

      const int frame_navigation_delta = display_->get_frame_navigation_delta();
      const int keyframe_navigation_delta = display_->get_keyframe_navigation_delta();

      // Normalize delta values to a sane fallback so we can reuse them for seeks/time shifts.
      const int64_t right_delta = playback_timing::normalized_delta(right_ptr->delta_pts_);
      const int64_t left_or_right_delta = (left.delta_pts_ > 0) ? left.delta_pts_ : right_delta;

      // Positive delta means "decode N next frames" (shift+D).
      if (frame_navigation_delta > 0) {
        forward_navigate_frames += frame_navigation_delta;
      }

      // Transport "+1 frame" button: move to the next newer buffered frame when viewing an older one (like D),
      // otherwise decode the next frame (like Shift+D).
      int step_forward_buffer_delta = 0;
      if (display_->get_frame_step_forward_requested() && !history_rebuild.active()) {
        if (frame_offset > 0) {
          step_forward_buffer_delta = -1;
        } else {
          forward_navigate_frames++;
        }
      }

      // After "Restart now": back to the frame that was shown, once both sides show frames (the time shift is already restored).
      if (restore_position_pending && !left.frames_.empty() && !right_ptr->frames_.empty()) {
        restore_position_pending = false;
        if (config_.restart.position_known) {
          display_->request_exact_seek_seconds(config_.restart.position_seconds);
          restore_verify_refreshes = 0;
        }
        if (config_.restart.view.valid && !config_.restart.view.playing) {
          display_->pause_playback();
        }
        if (config_.verbose && config_.restart.position_known) {
          std::cout << string_sprintf("Restoring position %.6f s (left frame pts %lld), right %zu, right time shift %+.6f s", config_.restart.position_seconds, static_cast<long long>(config_.restart.left_frame_pts), active_right_index_ + 1,
                                      static_cast<double>(manual_right_time_shift) * AV_TIME_TO_SEC)
                    << std::endl;
        }
      }

      const float display_seek_relative = display_->get_seek_relative();
      float seek_relative = display_seek_relative;
      bool seek_from_start = display_->get_seek_from_start();

      auto current_local_pts = [](const SideState& side_state) -> int64_t {
        return side_state.frame_ != nullptr ? side_state.frame_->pts : std::max<int64_t>(0, side_state.pts_ + side_state.effective_time_shift_);
      };
      auto current_local_position = [&](const SideState& side_state) -> float {
        return static_cast<float>(current_local_pts(side_state) * AV_TIME_TO_SEC + side_state.start_time_);
      };

      // Negative delta means "seek backward by N frames" (shift+A) using average frame duration.
      if (frame_navigation_delta < 0) {
        seek_relative = playback_navigation::seek_relative_after_backward_navigation(seek_relative, frame_navigation_delta, left_or_right_delta);
        seek_from_start = false;
      }

      bool skip_update = false;

      std::string mode_change_notification;

      // handle pending mode/filter requests and crop request / crop copy / crop clear
      const bool crop_force_seek_current_position = handle_pending_crop_request(active_right) || handle_pending_crop_copy() || handle_pending_crop_clear();
      const bool mode_force_seek_current_position = handle_pending_mode_requests(&mode_change_notification);
      publish_settings_snapshot();  // after the requests, so the dialog shows a value changed by a click in the same loop

      const int shift_right_frames = display_->get_shift_right_frames();
      bool auto_video_sync_force_seek_current_position = false;

      if (auto_sync_job.active) {
        const AutoSyncProgress& progress = *auto_sync_job.progress;
        const AutoSyncPhase phase = static_cast<AutoSyncPhase>(progress.phase.load(std::memory_order_relaxed));
        const int left_samples = progress.left_samples.load(std::memory_order_relaxed);
        const int right_samples = progress.right_samples.load(std::memory_order_relaxed);
        display_->set_pending_message(string_sprintf("Auto video sync: %s (L%d R%d)", auto_sync_phase_name(phase), left_samples, right_samples));

        if (auto_sync_job.future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
          try {
            const AutoSyncResult auto_sync = auto_sync_job.future.get();
            const bool still_same_right = auto_sync_job.right_index == active_right_index_ && auto_sync_job.right_side == active_right;
            auto_sync_job.active = false;
            auto_sync_job.progress.reset();

            if (!still_same_right) {
              PerfMetrics::instance().increment_counter("autosync.result.ignored_active_right_changed");
              display_->clear_auto_sync_ui();
              display_->notify_user("Auto video sync ignored: active right video changed");
            } else if (auto_sync.valid && auto_sync.uncertain) {
              // Keep the current offset: the best candidate did not pass the
              // confidence gates, so applying it could silently desynchronize.
              PerfMetrics::instance().set_gauge("autosync.result.valid", 1.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.uncertain", 1.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.applied", 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.refined", auto_sync.refined ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.wide_search_used", auto_sync.wide_search_used ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.selected_stage", static_cast<double>(auto_sync.selected_stage), "enum");
              PerfMetrics::instance().set_gauge("autosync.result.edge_match", auto_sync.search_edge_match ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.score", auto_sync.score, "rmse");
              PerfMetrics::instance().set_gauge("autosync.result.confidence_gap", auto_sync.confidence_gap, "ratio");
              PerfMetrics::instance().set_gauge("autosync.result.right_time_shift_us", static_cast<double>(auto_sync.right_time_shift), "us");
              const int64_t candidate_right_time_shift = auto_sync.right_time_shift;
              display_->set_auto_sync_ui_result(false, 0.0);
              display_->notify_user(string_sprintf("Auto video sync uncertain: best right offset %+.3fs not applied", static_cast<double>(candidate_right_time_shift) * AV_TIME_TO_SEC));
              if (config_.verbose) {
                std::cout << string_sprintf("Auto video sync uncertain: path=%s left samples=%d right samples=%d score=%.3f gap=%.3f refined=%d edge=%d best right offset=%+.3fs (not applied)",
                                            auto_sync_stage_name(auto_sync.selected_stage),
                                            auto_sync.left_samples,
                                            auto_sync.right_samples,
                                            auto_sync.score,
                                            auto_sync.confidence_gap,
                                            auto_sync.refined ? 1 : 0,
                                            auto_sync.search_edge_match ? 1 : 0,
                                            static_cast<double>(candidate_right_time_shift) * AV_TIME_TO_SEC)
                          << std::endl;
              }
            } else if (auto_sync.valid) {
              PerfMetrics::instance().set_gauge("autosync.result.valid", 1.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.uncertain", 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.applied", 1.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.selected_stage", static_cast<double>(auto_sync.selected_stage), "enum");
              PerfMetrics::instance().set_gauge("autosync.result.refined", auto_sync.refined ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.duration_hint_accepted", auto_sync.duration_hint_accepted ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.local_search_accepted", auto_sync.local_search_accepted ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.wide_search_used", auto_sync.wide_search_used ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.score", auto_sync.score, "rmse");
              PerfMetrics::instance().set_gauge("autosync.result.confidence_gap", auto_sync.confidence_gap, "ratio");
              PerfMetrics::instance().set_gauge("autosync.result.right_time_shift_us", static_cast<double>(auto_sync.right_time_shift), "us");
              manual_right_time_shift = auto_sync.right_time_shift - time_shift_offset_av_time_;
              static_right_time_shift = time_shift_offset_av_time_ + manual_right_time_shift;
              total_right_time_shifted = static_cast<int>(std::llround(static_cast<double>(manual_right_time_shift) / static_cast<double>(right_delta)));
              seek_relative = 0.0F;
              seek_from_start = false;
              auto_video_sync_force_seek_current_position = true;
              display_->set_auto_sync_ui_result(true, static_cast<double>(static_right_time_shift) * AV_TIME_TO_SEC);
              const char* search_path = auto_sync.selected_stage != AutoSyncStage::None ? auto_sync_stage_name(auto_sync.selected_stage) : (auto_sync.duration_hint_accepted ? "duration hint" : (auto_sync.local_search_accepted ? "local" : (auto_sync.wide_search_used ? "wide" : "full")));
              display_->notify_user(string_sprintf("Auto video sync: %s %s right offset %+.3fs", search_path, auto_sync.refined ? "refined" : "applied", static_cast<double>(static_right_time_shift) * AV_TIME_TO_SEC));
              if (config_.verbose) {
                std::cout << string_sprintf("Auto video sync: path=%s left samples=%d right samples=%d score=%.3f gap=%.3f refined=%d right offset=%+.3fs",
                                            search_path,
                                            auto_sync.left_samples,
                                            auto_sync.right_samples,
                                            auto_sync.score,
                                            auto_sync.confidence_gap,
                                            auto_sync.refined ? 1 : 0,
                                            static_cast<double>(static_right_time_shift) * AV_TIME_TO_SEC)
                          << std::endl;
              }
            } else {
              PerfMetrics::instance().set_gauge("autosync.result.valid", 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.duration_hint_accepted", auto_sync.duration_hint_accepted ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.local_search_accepted", auto_sync.local_search_accepted ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.wide_search_used", auto_sync.wide_search_used ? 1.0 : 0.0, "bool");
              PerfMetrics::instance().set_gauge("autosync.result.left_samples", static_cast<double>(auto_sync.left_samples), "frames");
              PerfMetrics::instance().set_gauge("autosync.result.right_samples", static_cast<double>(auto_sync.right_samples), "frames");
              display_->set_auto_sync_ui_result(false, 0.0);
              display_->notify_user(string_sprintf("Auto video sync failed: not enough visual samples (%d/%d)", auto_sync.left_samples, auto_sync.right_samples));
            }
          } catch (const std::exception& e) {
            auto_sync_job.active = false;
            auto_sync_job.progress.reset();
            PerfMetrics::instance().increment_counter("autosync.result.exception");
            display_->set_auto_sync_ui_result(false, 0.0);
            display_->notify_user(string_sprintf("Auto video sync failed: %s", e.what()));
            if (config_.verbose) {
              std::cout << "Auto video sync failed: " << e.what() << std::endl;
            }
          }
          if (display_->resume_playback_after_auto_sync()) {
            timer_->reset();
          }
        }
      }

      // Different frame rates usually mean different masters with different lead-ins: search the offset once, as soon as
      // both videos show frames. Not for still images, nor when the filenames already give the source positions.
      if (auto_sync_on_open_pending && !left.frames_.empty() && !right_ptr->frames_.empty()) {
        const auto left_cardinality = media_frame_detection_states_.at(LEFT).cardinality.load(std::memory_order_relaxed);
        const auto right_cardinality = media_frame_detection_states_.at(active_right).cardinality.load(std::memory_order_relaxed);
        if (left_cardinality != MediaFrameCardinality::Unknown && right_cardinality != MediaFrameCardinality::Unknown) {
          auto_sync_on_open_pending = false;
          const bool multi_frame = left_cardinality == MediaFrameCardinality::MultiFrame && right_cardinality == MediaFrameCardinality::MultiFrame;
          const bool has_source_positions = left.source_start_pts_ != 0 || right_ptr->source_start_pts_ != 0;
          if (multi_frame && !has_source_positions && !auto_sync_job.active && std::fabs(av_q2d(right_time_multiplier) - 1.0) > 0.0005) {
            display_->request_automatic_video_sync();
          }
        }
      }

      if (display_->get_auto_video_sync_requested()) {
        if (auto_sync_job.active) {
          display_->notify_user("Auto video sync is already running");
        } else {
          auto_sync_job.active = true;
          auto_sync_job.right_index = active_right_index_;
          auto_sync_job.right_side = active_right;
          auto_sync_job.progress = std::make_shared<AutoSyncProgress>();
          const InputVideo left_input = config_.left;
          const InputVideo right_input = config_.right_videos.at(active_right_index_);
          const int64_t job_left_pts = current_local_pts(left);
          const int64_t job_shortest_duration_pts = time_ms_to_av_time(shortest_duration_ * 1000.0);
          const int64_t job_left_duration_pts = demuxers_[LEFT]->duration();
          const int64_t job_right_duration_pts = demuxers_[active_right]->duration();
          const int64_t job_static_right_time_shift = static_right_time_shift;
          const int64_t job_left_source_start_pts = left.source_start_pts_;
          const int64_t job_right_source_start_pts = right_ptr->source_start_pts_;
          const AVRational job_right_time_multiplier = right_time_multiplier;
          const Side job_active_right = active_right;
          const std::shared_ptr<AutoSyncProgress> job_progress = auto_sync_job.progress;

          display_->set_pending_message("Auto video sync: starting");
          std::promise<AutoSyncResult> promise;
          auto_sync_job.future = promise.get_future();
          std::thread([left_input, right_input, job_active_right, job_left_pts, job_shortest_duration_pts, job_left_duration_pts, job_right_duration_pts, job_static_right_time_shift, job_left_source_start_pts, job_right_source_start_pts, job_right_time_multiplier, job_progress, promise = std::move(promise)]() mutable {
            try {
              promise.set_value(find_auto_video_sync(left_input,
                                                     right_input,
                                                     job_active_right,
                                                     job_left_pts,
                                                     job_shortest_duration_pts,
                                                     job_left_duration_pts,
                                                     job_right_duration_pts,
                                                     job_static_right_time_shift,
                                                     job_left_source_start_pts,
                                                     job_right_source_start_pts,
                                                     job_right_time_multiplier,
                                                     job_progress));
            } catch (...) {
              promise.set_exception(std::current_exception());
            }
          }).detach();
        }
      }

      const bool force_seek_current_position = crop_force_seek_current_position || mode_force_seek_current_position || force_seek_new_active_right || auto_video_sync_force_seek_current_position;

      // Keyframe navigation (upstream #156/#186): resolve one queued keyframe step into a seek_relative for the
      // fork's seek path below. The request maps the fork's source-aware timeline (filename source start hints)
      // onto upstream's left-aligned comparison timeline: left_pts is local, and the active right's source start
      // offset is folded into the static right time shift.
      const auto make_seek_request = [&](float request_seek_relative, bool request_seek_from_start, bool request_force_seek_current_position, int request_shift_right_frames, int64_t request_unadjusted_static_right_time_shift) {
        playback_seek::SeekRequest request;
        request.seek_relative = request_seek_relative;
        request.seek_from_start = request_seek_from_start;
        request.force_seek_current_position = request_force_seek_current_position;
        request.all_sides_multi_frame =
            std::all_of(media_frame_detection_states_.cbegin(), media_frame_detection_states_.cend(), [](const auto& kv) { return kv.second.cardinality.load(std::memory_order_relaxed) == MediaFrameCardinality::MultiFrame; });
        request.shift_right_frames = request_shift_right_frames;
        request.shortest_duration = shortest_duration_;
        request.left_pts = left.pts_ - left.source_start_pts_;
        request.unadjusted_static_right_time_shift = request_unadjusted_static_right_time_shift;
        request.time_shift_multiplier = right_time_multiplier;
        request.left.start_time = left.start_time_;
        request.left.first_pts = left.first_pts_;
        request.left.delta_pts = left.delta_pts_;
        request.left.duration_seconds = demuxers_.at(LEFT)->duration() * AV_TIME_TO_SEC;
        request.left.single_frame = media_frame_detection_states_.at(LEFT).cardinality.load(std::memory_order_relaxed) == MediaFrameCardinality::SingleFrame;

        for (const auto& side_state : side_states.states()) {
          if (!side_state.side_.is_right()) {
            continue;
          }

          playback_seek::SeekSideInput right_input;
          right_input.start_time = side_state.start_time_;
          right_input.first_pts = side_state.first_pts_;
          right_input.delta_pts = side_state.delta_pts_;
          right_input.duration_seconds = demuxers_.at(side_state.side_)->duration() * AV_TIME_TO_SEC;
          right_input.single_frame = media_frame_detection_states_.at(side_state.side_).cardinality.load(std::memory_order_relaxed) == MediaFrameCardinality::SingleFrame;
          request.rights.push_back(right_input);
        }

        return request;
      };

      if (display_seek_relative != 0.0F || seek_from_start || frame_navigation_delta != 0 || shift_right_frames != 0 || force_seek_current_position || display_->get_play()) {
        keyframe_navigation_.reset_session();
      }

      playback_keyframe::KeyframeNavigationResolve keyframe_resolve;
      playback_seek::SeekRequest keyframe_request;
      const bool keyframe_only_input = frame_navigation_delta == 0 && seek_relative == 0.0F && !seek_from_start && shift_right_frames == 0 && !force_seek_current_position;
      Demuxer& left_demuxer = *demuxers_[LEFT];
      Demuxer& active_demuxer = *demuxers_.at(active_right);

      int keyframe_step_direction = 0;
      if (keyframe_only_input && (keyframe_navigation_delta != 0 || keyframe_navigation_.has_pending_steps())) {
        const bool keyframe_gate_in_sync = is_in_sync(left.pts_, right_ptr->pts_, left.delta_pts_, right_ptr->delta_pts_);
        const Side& lagging_side = left.pts_ < right_ptr->pts_ ? LEFT : active_right;
        // A drained input cannot catch up, even if its reported duration extends farther.
        const bool keyframe_gate_ready = keyframe_gate_in_sync || converted_frame_queues_.at(lagging_side)->is_drained();
        const playback_keyframe::KeyframeNavigationBegin nav_begin = keyframe_navigation_.begin_frame(keyframe_navigation_delta, keyframe_gate_ready);
        keyframe_step_direction = nav_begin.direction;
        if (nav_begin.queue_overflow > 0) {
          display_->set_pending_message("Keyframe navigation queue full (32 pending steps)");
        }
      }

      if (keyframe_step_direction != 0) {
        const int64_t keyframe_static_shift = time_shift_offset_av_time_ + manual_right_time_shift + left.source_start_pts_ - right_ptr->source_start_pts_;
        keyframe_request = make_seek_request(0.0F, false, false, 0, keyframe_static_shift);

        const playback_keyframe::DisplayedDemuxerAnchors displayed_anchors = playback_keyframe::displayed_demuxer_anchors(playback_keyframe::displayed_frame_at_offset(left.frames_, frame_offset), left_demuxer,
                                                                                                                          playback_keyframe::displayed_frame_at_offset(right_ptr->frames_, frame_offset), active_demuxer);

        keyframe_resolve = keyframe_navigation_.resolve_step(keyframe_step_direction, left_demuxer, active_demuxer, keyframe_request, active_right_index_, displayed_anchors.left_demuxer_seconds, displayed_anchors.left_valid,
                                                             displayed_anchors.right_demuxer_seconds, displayed_anchors.right_valid);
        if (const char* nav_message = playback_keyframe::keyframe_navigation_message(keyframe_resolve.status)) {
          display_->set_pending_message(nav_message);
        }
        if (keyframe_resolve.status == playback_keyframe::KeyframeNavigationStatus::SeekReady) {
          seek_relative = keyframe_resolve.seek_relative;
          seek_from_start = false;
        }
      }

      const bool keyframe_seek = keyframe_resolve.status == playback_keyframe::KeyframeNavigationStatus::SeekReady;
      const bool bit_depth_change_pending = pending_bit_depth_change_;
      const bool dither_change_pending = pending_dither_change_;

      bool history_rebuild_seek = false;
      bool buffer_offset_delta_consumed = false;

      if (frame_buffer_on_demand_) {
        const bool other_seek_requested = seek_from_start || (seek_relative != 0.0F) || (shift_right_frames != 0) || force_seek_current_position || keyframe_seek;
        const Display::Loop requested_loop = display_->get_buffer_play_loop_mode();
        const int requested_previous_steps = std::max(0, display_->get_frame_buffer_offset_delta());

        auto release_history = [&]() {
          history_ready = false;
          for (auto& side_state : side_states.states()) {
            while (side_state.frames_.size() > 1) {
              side_state.frames_.pop_back();
            }
          }
          frame_offset = 0;
        };
        auto cancel_history_rebuild = [&]() {
          history_rebuild.phase = HistoryRebuildState::Phase::Idle;
          forward_navigate_frames = 0;
          release_history();
          display_->clear_pending_message();
        };

        // Stepping back during playback pauses first, like the regular in-buffer navigation.
        if (requested_previous_steps > 0 && display_->get_play() && !history_rebuild.active() && !history_ready && !other_seek_requested) {
          display_->pause_playback();
        }

        if (history_rebuild.active()) {
          if (other_seek_requested || display_->get_play()) {
            cancel_history_rebuild();
          } else {
            if (requested_loop != Display::Loop::Off) {
              history_rebuild.pending_loop = requested_loop;
              display_->set_buffer_play_loop_mode(Display::Loop::Off);
            }
            history_rebuild.pending_previous_steps += requested_previous_steps;
            buffer_offset_delta_consumed = true;

            if (history_rebuild.phase == HistoryRebuildState::Phase::Decoding) {
              const int64_t tolerance = std::max<int64_t>(left.delta_pts_ > 0 ? left.delta_pts_ / 2 : 0, time_ms_to_av_time(4.0));
              const bool reached_end = !left.frames_.empty() && left.frames_.front() != nullptr && left.frames_.front()->pts >= (history_rebuild.end_left_pts - tolerance);
              const bool decode_stopped = converted_frame_queues_[LEFT]->is_stopped() && converted_frame_queues_[LEFT]->is_empty();
              const bool timed_out = std::chrono::steady_clock::now() - history_rebuild.started_at > std::chrono::seconds(30);

              if (reached_end || decode_stopped || timed_out) {
                history_rebuild.phase = HistoryRebuildState::Phase::Idle;
                history_ready = true;
                forward_navigate_frames = 0;

                const int common_frames = static_cast<int>(std::min(left.frames_.size(), right_ptr->frames_.size()));
                frame_offset = std::min(history_rebuild.pending_previous_steps, std::max(0, common_frames - 1));
                display_->clear_pending_message();
                if (history_rebuild.pending_loop != Display::Loop::Off) {
                  display_->set_buffer_play_loop_mode(history_rebuild.pending_loop);
                }
                timer_->reset();

                if (config_.verbose) {
                  std::cout << string_sprintf("Frame history: %d frame(s) ready in %.1f ms%s", common_frames,
                                              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - history_rebuild.started_at).count(), reached_end ? "" : " (stopped early)")
                            << std::endl;
                }
              } else {
                forward_navigate_frames = std::max(forward_navigate_frames, 1);
              }
            }
          }
        } else if (history_ready && (display_->get_play() || other_seek_requested)) {
          // Resuming playback or seeking elsewhere releases the history; playback continues from the newest decoded frame.
          release_history();
        } else if (!history_ready && !other_seek_requested && !display_->get_play() && (requested_loop != Display::Loop::Off || requested_previous_steps > 0) && !left.frames_.empty() && left.frames_.front() != nullptr &&
                   !right_ptr->frames_.empty()) {
          const int64_t frame_duration = left.delta_pts_ > 0 ? left.delta_pts_ : left_or_right_delta;

          history_rebuild.phase = HistoryRebuildState::Phase::Seeking;
          history_rebuild.end_left_pts = left.frames_.front()->pts;
          history_rebuild.pending_previous_steps = requested_previous_steps;
          history_rebuild.pending_loop = requested_loop;
          history_rebuild.started_at = std::chrono::steady_clock::now();
          if (requested_loop != Display::Loop::Off) {
            display_->set_buffer_play_loop_mode(Display::Loop::Off);
          }

          seek_relative = -static_cast<float>(static_cast<double>(frame_buffer_size_ - 1) * static_cast<double>(frame_duration) * AV_TIME_TO_SEC);
          seek_from_start = false;
          history_rebuild_seek = true;
          buffer_offset_delta_consumed = true;
          display_->set_pending_message(HISTORY_REBUILD_MESSAGE);

          if (config_.verbose) {
            std::cout << string_sprintf("Frame history: rebuilding %d frame(s) before %.3fs", static_cast<int>(frame_buffer_size_ - 1), history_rebuild.end_left_pts * AV_TIME_TO_SEC) << std::endl;
          }
        }
      }

      // if seeking is required, drain packet and frame queues. An absolute seek
      // to 0.0 is still a real request, so seek_from_start participates here.
      if (seek_from_start || (seek_relative != 0.0F) || (shift_right_frames != 0) || force_seek_current_position || keyframe_seek) {
        // History rebuilds and pasted timestamps (Ctrl+V) must land on the exact frame, regardless of the
        // user's seek accuracy preference. Other seeks keep the chosen accuracy.
        const bool pasted_timestamp_seek = seek_from_start && display_->get_seek_exact_requested();
        struct SeekAccuracyOverride {
          SeekAccuracy& accuracy;
          const SeekAccuracy saved;
          SeekAccuracyOverride(SeekAccuracy& accuracy, const bool exact) : accuracy(accuracy), saved(accuracy) {
            if (exact) {
              accuracy = SeekAccuracy::Exact;
            }
          }
          ~SeekAccuracyOverride() { accuracy = saved; }
        } seek_accuracy_override(seek_accuracy_, history_rebuild_seek || pasted_timestamp_seek || keyframe_seek);

        PerfScopedTimer seek_total_timer("seek.total_us");
        PerfMetrics::instance().increment_counter("seek.requests");
        seek_refinement.cancel();

        Timer seek_timer;
        const bool responsive_seek = seek_mode_ == SeekMode::Responsive;
        const bool fast_preview_seek = responsive_seek && (seek_accuracy_ == SeekAccuracy::Hybrid || seek_accuracy_ == SeekAccuracy::Keyframe);

        if (shift_right_frames != 0) {
          manual_right_time_shift += shift_right_frames * right_delta;
        }

        static_right_time_shift = time_shift_offset_av_time_ + manual_right_time_shift;
        total_right_time_shifted = static_cast<int>(std::llround(static_cast<double>(manual_right_time_shift) / static_cast<double>(right_delta)));

        float next_left_position;

        // the left video is the "master"
        const float min_left_position = (left.first_pts_ > INT64_MIN) ? (left.first_pts_ * AV_TIME_TO_SEC + left.start_time_) : left.start_time_;
        const float left_position = current_local_position(left);
        const bool use_seek_base_override = seek_base_override.valid && seek_base_override.frame_number == frame_number;
        const float relative_seek_base_position = use_seek_base_override ? seek_base_override.left_position : left_position;
        seek_base_override.valid = false;
        const bool left_is_single_frame = media_frame_detection_states_.at(LEFT).cardinality.load(std::memory_order_relaxed) == MediaFrameCardinality::SingleFrame;

        if (seek_from_start && !left_is_single_frame) {
          const int64_t target_common_source_pts = common_source_start_pts_ + static_cast<int64_t>(std::llround(shortest_duration_ * seek_relative / AV_TIME_TO_SEC));
          const int64_t target_local_left_pts = std::max<int64_t>(0, target_common_source_pts - left.source_start_pts_);
          next_left_position = static_cast<float>(target_local_left_pts * AV_TIME_TO_SEC + left.start_time_);
        } else {
          if (left_is_single_frame) {
            // force state transition for single frame media files
            seek_relative = left.delta_pts_ * AV_TIME_TO_SEC;
          }

          next_left_position = relative_seek_base_position + seek_relative;
        }

        if (keyframe_seek) {
          // Land on the resolved union keyframe: the comparison timeline is left demuxer time.
          next_left_position = keyframe_resolve.comparison_timeline_position;
        }

        // Clamp seeks so we never go before the first decoded PTS.
        next_left_position = std::max(next_left_position, min_left_position);

        int64_t target_left_pts = static_cast<int64_t>((next_left_position - left.start_time_) / AV_TIME_TO_SEC);
        int64_t target_source_pts = target_left_pts + left.source_start_pts_;
        const int64_t active_minimum_source_pts = std::max(left.source_start_pts_, right_ptr->source_start_pts_);
        if (target_source_pts < active_minimum_source_pts) {
          target_source_pts = active_minimum_source_pts;
          target_left_pts = std::max<int64_t>(0, target_source_pts - left.source_start_pts_);
          next_left_position = static_cast<float>(target_left_pts * AV_TIME_TO_SEC + left.start_time_);
        }

        auto compute_right_position = [&](const SideState& right_state) -> float { return current_local_position(right_state); };
        auto compute_next_right_position = [&](SideState& right_state) -> float {
          const float min_right_position = (right_state.first_pts_ > INT64_MIN) ? (right_state.first_pts_ * AV_TIME_TO_SEC + right_state.start_time_) : right_state.start_time_;
          const bool right_is_single_frame = media_frame_detection_states_.at(right_state.side_).cardinality.load(std::memory_order_relaxed) == MediaFrameCardinality::SingleFrame;

          if (right_is_single_frame) {
            seek_relative = right_state.delta_pts_ * AV_TIME_TO_SEC;
          }

          const int64_t target_right_pts_before_dynamic = target_source_pts + static_right_time_shift - right_state.source_start_pts_;
          float next_right_position = static_cast<float>(target_right_pts_before_dynamic * AV_TIME_TO_SEC + right_state.start_time_);
          next_right_position = std::max(next_right_position, min_right_position);
          next_right_position += static_cast<float>(calculate_dynamic_time_shift(right_time_multiplier, (next_right_position - right_state.start_time_) / AV_TIME_TO_SEC, false)) * AV_TIME_TO_SEC;

          return next_right_position;
        };

        const float active_next_right_position = compute_next_right_position(*right_ptr);
        const int64_t target_right_pts = static_cast<int64_t>((active_next_right_position - right_ptr->start_time_) / AV_TIME_TO_SEC);

        auto find_buffered_frame_index = [](const SideState& side_state, const int64_t target_pts) -> int {
          int best_index = -1;
          int64_t best_distance = std::numeric_limits<int64_t>::max();

          for (size_t i = 0; i < side_state.frames_.size(); ++i) {
            const AVFrame* frame = side_state.frames_[i].get();
            if (frame == nullptr) {
              continue;
            }
            const int64_t distance = std::llabs(frame->pts - target_pts);
            if (distance < best_distance) {
              best_distance = distance;
              best_index = static_cast<int>(i);
            }
          }

          const int64_t tolerance = std::max<int64_t>(side_state.delta_pts_ > 0 ? side_state.delta_pts_ : 0, time_ms_to_av_time(20.0));
          return (best_index >= 0 && best_distance <= tolerance) ? best_index : -1;
        };

        if (responsive_seek && !display_->get_play() && !force_seek_current_position && shift_right_frames == 0 && !history_rebuild_seek && !keyframe_seek) {
          const int left_buffer_index = find_buffered_frame_index(left, target_left_pts);
          const int right_buffer_index = find_buffered_frame_index(*right_ptr, target_right_pts);

          if (left_buffer_index >= 0 && right_buffer_index >= 0 && left_buffer_index == right_buffer_index) {
            frame_offset = left_buffer_index;
            skip_update = true;
            display_->clear_transport_seek_preview();

            if (config_.verbose) {
              std::cout << string_sprintf("Seek responsive: buffer hit at index %d for %.3fs (%.1f ms)", frame_offset, next_left_position - left.start_time_, -seek_timer.us_until_target() / 1000.0) << std::endl;
            }
            continue;
          } else if (config_.verbose) {
            std::cout << string_sprintf("Seek responsive: buffer miss for %.3fs (left=%d, right=%d)", next_left_position - left.start_time_, left_buffer_index, right_buffer_index) << std::endl;
          }
        }

        const std::vector<Side> seek_sides = responsive_seek ? std::vector<Side>{LEFT, active_right} : [&]() {
          return side_states.sides();
        }();

        std::map<Side, float> next_right_positions;
        std::map<Side, int64_t> target_right_pts_by_side;
        for (const auto& side : seek_sides) {
          if (!side.is_right()) {
            continue;
          }

          SideState& right_state = side_states.at(side);
          const float next_right_position = (side == active_right) ? active_next_right_position : compute_next_right_position(right_state);
          next_right_positions[side] = next_right_position;
          target_right_pts_by_side[side] = static_cast<int64_t>((next_right_position - right_state.start_time_) / AV_TIME_TO_SEC);
        }

        // Decode-ahead: for a forward seek with no keyframe between the newest decoded frame and the target, keep the
        // running pipeline (including the frames already queued ahead) and discard frames up to the target, instead of
        // draining, seeking back to the keyframe preceding the target and decoding from there. Exact seeks (Ctrl+V
        // included) and the paused hybrid path qualify; keyframe accuracy keeps its keyframe snapping and
        // legacy mode its keyframe landing. Anything that needs a pipeline rebuild (filter, crop, tone, bit depth or dither
        // change, time shift, decoder mode change) uses the regular seek.
        static constexpr double DECODE_AHEAD_MAX_SECONDS_COMPLETE_INDEX = 60.0;
        static constexpr double DECODE_AHEAD_MAX_SECONDS_PARTIAL_INDEX = 1.5;
        auto decode_ahead_side_rejection = [&](const Side& side, const int64_t target_pts, const float target_position) -> std::string {
          const SideState& side_state = side_states.at(side);
          if (media_frame_detection_states_.at(side).cardinality.load(std::memory_order_relaxed) != MediaFrameCardinality::MultiFrame) {
            return "not a multi-frame input";
          }
          if (video_filterers_.at(side)->has_pending_filter_change()) {
            return "pending filter change";
          }
          if (side_state.frames_.empty() || side_state.frames_.front() == nullptr) {
            return "no decoded frame";
          }
          if (converted_frame_queues_.at(side)->is_stopped() && converted_frame_queues_.at(side)->is_empty()) {
            return "decoding stopped";
          }

          const int64_t frame_duration = normalized_delta(side_state.delta_pts_);
          const int64_t current_pts = side_state.frames_.front()->pts;
          if (target_pts <= current_pts + frame_duration / 2) {
            return "target not ahead of the decoded position";
          }
          const Demuxer& demuxer = *demuxers_.at(side);
          const int64_t duration = demuxer.duration();
          // the last frame starts about one frame duration before the end; targets past it go through the regular seek
          if (duration > 0 && target_pts > duration - frame_duration / 2) {
            return "target at or past the last frame";
          }

          // Index timestamps may be DTS (mov), so a keyframe less than a frame after the current position is ignored.
          const float current_position = static_cast<float>(current_pts * AV_TIME_TO_SEC + side_state.start_time_);
          float keyframe_position = 0.0F;
          if (demuxer.indexed_keyframe_position(target_position, true, &keyframe_position) && keyframe_position > current_position + static_cast<float>(frame_duration * AV_TIME_TO_SEC)) {
            return string_sprintf("indexed keyframe at %.3fs is closer to the target", keyframe_position - side_state.start_time_);
          }

          // Without a complete index an unindexed keyframe may lie in between, so only short distances are decoded ahead.
          const bool complete_index = demuxer.has_complete_keyframe_index();
          const double max_distance = complete_index ? DECODE_AHEAD_MAX_SECONDS_COMPLETE_INDEX : DECODE_AHEAD_MAX_SECONDS_PARTIAL_INDEX;
          const double distance = static_cast<double>(target_pts - current_pts) * AV_TIME_TO_SEC;
          if (distance > max_distance) {
            return string_sprintf("forward distance %.3fs exceeds %.1fs (%s keyframe index)", distance, max_distance, complete_index ? "complete" : "partial");
          }
          return "";
        };

        bool decode_ahead = false;
        const bool decode_ahead_accuracy = !fast_preview_seek || (seek_accuracy_ == SeekAccuracy::Hybrid && !display_->get_play());
        if (responsive_seek && decode_ahead_accuracy && !force_seek_current_position && shift_right_frames == 0 && !history_rebuild_seek && !keyframe_seek && !bit_depth_change_pending && !dither_change_pending &&
            compute_single_decoder_mode(static_right_time_shift, right_time_multiplier) == single_decoder_mode_.load()) {
          std::string rejection;
          for (const auto& side : seek_sides) {
            rejection = decode_ahead_side_rejection(side, side.is_left() ? target_left_pts : target_right_pts_by_side.at(side), side.is_left() ? next_left_position : next_right_positions.at(side));
            if (!rejection.empty()) {
              rejection = side.to_string() + ": " + rejection;
              break;
            }
          }
          decode_ahead = rejection.empty();
          if (config_.verbose && !decode_ahead) {
            std::cout << "Seek decode-ahead: not used (" << rejection << ")" << std::endl;
          }
        }
        if (decode_ahead) {
          PerfMetrics::instance().increment_counter("seek.decode_ahead");
        }

        struct SeekWorkerResult {
          bool seek_failed{false};
          bool dims_changed{false};
          bool refinement_requested{false};
          bool decode_ahead_used{false};
          bool decode_ahead_canceled{false};
          int64_t target_left_pts{0};
          int64_t target_right_pts{0};
        };

        const size_t current_common_frame_count = std::min(left.frames_.size(), right_ptr->frames_.size());
        const int current_last_common_frame_index = current_common_frame_count > 0 ? static_cast<int>(current_common_frame_count - 1) : -1;
        if (frame_offset >= 0 && frame_offset <= current_last_common_frame_index) {
          const auto& left_frames_ref = !display_->get_swap_left_right() ? left.frames_ : right_ptr->frames_;
          const auto& right_frames_ref = !display_->get_swap_left_right() ? right_ptr->frames_ : left.frames_;
          const AVFrame* left_display_frame = left_frames_ref[frame_offset].get();
          const AVFrame* right_display_frame = right_frames_ref[frame_offset].get();
          // A right video selected after another one changed the canvas still holds a frame of the old size: keep the current picture.
          if (display_->frame_matches_canvas(left_display_frame) && display_->frame_matches_canvas(right_display_frame)) {
            display_->set_pending_message("Syncing...");
            display_refresh_timer.update();
            update_display_transport_status();
            display_->possibly_refresh(left_display_frame, right_display_frame);
          }
        }

        std::atomic_bool decode_ahead_cancel{false};
        if (decode_ahead) {
          // This frame's request has been read: only seeks arriving while decoding ahead may cancel it.
          display_->clear_seek_request();
        }
        auto seek_worker = std::async(std::launch::async, [&]() {
          SeekWorkerResult worker_result;
          PerfScopedTimer seek_worker_timer("seek.worker_us");
          PerfMetrics::instance().set_gauge("seek.sides", static_cast<double>(seek_sides.size()), "sides");
          const int64_t requested_static_right_time_shift = static_right_time_shift;

        // Regular seek: drain the pipeline, seek the demuxers to a keyframe and restart the queues.
        auto reposition_pipeline = [&]() -> bool {
        auto empty_frame_queues = [&]() {
          for (const auto& side : seek_sides) {
            decoded_frame_queues_[side]->empty();
            filtered_frame_queues_[side]->empty();
            converted_frame_queues_[side]->empty();
          }
        };

        {
          PerfScopedTimer seek_drain_timer("seek.drain_us");

          ready_to_seek_.reset_for(seek_sides);
          set_sides_seeking(seek_sides, true);
          seeking_ = true;

          // drain packet and frame queues
          for (const auto& side : seek_sides) {
            packet_queues_[side]->stop();
            packet_queues_[side]->empty();
          }

          while (!ready_to_seek_.all_are_idle_for(seek_sides)) {
            empty_frame_queues();
            if (!keep_running()) {
              break;
            }
            wait_for_pipeline_state_change("seek_drain", SLEEP_PERIOD_MS);
#ifdef _DEBUG
            dump_debug_info(frame_number, right_ptr->effective_time_shift_, refresh_time_deque.average());
#endif
          }

          if (!keep_running()) {
            set_sides_seeking(seek_sides, false);
            seeking_ = false;
            return false;
          }

          // empty the frame queues one last time
          empty_frame_queues();
        }

        // update decoder mode
        update_decoder_mode(static_right_time_shift, right_time_multiplier);

        // consume filter changes
        const std::vector<Side> changed_filter_sides = consume_filter_changes();

        // reinit filter graphs
        std::vector<Side> filter_reinit_sides = responsive_seek ? seek_sides : [&]() {
          std::vector<Side> sides;
          for (const auto& pair : video_filterers_) {
            sides.push_back(pair.first);
          }
          return sides;
        }();
        for (const auto& side : changed_filter_sides) {
          if (std::find(filter_reinit_sides.begin(), filter_reinit_sides.end(), side) == filter_reinit_sides.end()) {
            filter_reinit_sides.push_back(side);
          }
        }
        for (const auto& side : filter_reinit_sides) {
          video_filterers_[side]->reinit();
        }

        // Recalculate canvas from the conversion-size policy. Explicit WxH stays fixed;
        // max follows current filterer destinations, as before.
        const auto dims = calculate_canvas_dimensions(config_, video_filterers_);
        const bool dims_changed = (dims.first != canvas_width_) || (dims.second != canvas_height_);
        canvas_width_ = dims.first;
        canvas_height_ = dims.second;

        // If dimensions or output bit depth changed, recreate format converters before decoding fresh frames.
        if (dims_changed || bit_depth_change_pending || dither_change_pending) {
          recreate_format_converters(format_conversion_sws_flags);
          worker_result.dims_changed = worker_result.dims_changed || dims_changed;
        }

        // determine if the seek is backward or forward
        const auto all_media_are_multi_frame = [&]() -> bool {
          return std::all_of(media_frame_detection_states_.cbegin(), media_frame_detection_states_.cend(), [](const auto& kv) { return kv.second.cardinality.load(std::memory_order_relaxed) == MediaFrameCardinality::MultiFrame; });
        };
        const bool backward = (next_left_position < left_position) || (seek_relative < 0.0F) || (shift_right_frames != 0) || (force_seek_current_position && all_media_are_multi_frame());
        const bool keyframe_preview_seek = responsive_seek && seek_accuracy_ == SeekAccuracy::Keyframe;
        // A relative seek (arrow keys, transport +-1/+-10 s) must move the picture in the pressed direction: a keyframe
        // preview then searches keyframes on that side of the target (forward: at or after it, backward: at or before it).
        const int relative_seek_direction = (keyframe_preview_seek && !seek_from_start && !keyframe_seek && shift_right_frames == 0 && !force_seek_current_position && seek_relative != 0.0F) ? (seek_relative > 0.0F ? 1 : -1) : 0;
        const bool demux_seek_backward = keyframe_preview_seek ? (relative_seek_direction < 0) : (fast_preview_seek ? true : (responsive_seek ? all_media_are_multi_frame() : backward));

        std::map<Side, float> demux_seek_positions;
        std::map<Side, bool> demux_seek_backward_by_side;
        std::set<Side> indexed_preview_sides;  // sides whose seek position is an indexed keyframe timestamp
        demux_seek_positions[LEFT] = next_left_position;
        demux_seek_backward_by_side[LEFT] = demux_seek_backward;
        for (const auto& side : seek_sides) {
          if (side.is_right()) {
            demux_seek_positions[side] = next_right_positions.at(side);
            demux_seek_backward_by_side[side] = demux_seek_backward;
          }
        }

        struct IndexedKeyframeCandidate {
          bool valid{false};
          float position{0.0F};
          int64_t sync_pts{0};
          bool backward{false};
        };

        auto make_indexed_keyframe_candidate = [&](const SideState& side_state, const float requested_position, const bool candidate_backward) {
          IndexedKeyframeCandidate candidate;
          float keyframe_position = 0.0F;
          if (!demuxers_[side_state.side_]->indexed_keyframe_position(requested_position, candidate_backward, &keyframe_position)) {
            return candidate;
          }

          // Pair choice and direction check work on presentation times; the seek itself uses the raw index position.
          const float presentation_position = keyframe_position + demuxers_[side_state.side_]->index_presentation_offset_seconds();
          const int64_t local_pts = static_cast<int64_t>((presentation_position - side_state.start_time_) / AV_TIME_TO_SEC);
          int64_t time_shift = -side_state.source_start_pts_;
          if (side_state.side_.is_right()) {
            time_shift = static_right_time_shift + calculate_dynamic_time_shift(right_time_multiplier, local_pts, true) - side_state.source_start_pts_;
          }

          candidate.valid = true;
          candidate.position = keyframe_position;
          candidate.sync_pts = local_pts - time_shift;
          candidate.backward = candidate_backward;
          return candidate;
        };

        auto choose_nearest_indexed_candidate = [&](const IndexedKeyframeCandidate& previous, const IndexedKeyframeCandidate& next) {
          if (!previous.valid) {
            return next;
          }
          if (!next.valid) {
            return previous;
          }
          return std::llabs(previous.sync_pts - target_source_pts) <= std::llabs(next.sync_pts - target_source_pts) ? previous : next;
        };

        if (keyframe_preview_seek) {
          SideState& active_right_state = side_states.at(active_right);

          const IndexedKeyframeCandidate left_previous = make_indexed_keyframe_candidate(left, next_left_position, true);
          const IndexedKeyframeCandidate left_next = make_indexed_keyframe_candidate(left, next_left_position, false);
          const IndexedKeyframeCandidate right_previous = make_indexed_keyframe_candidate(active_right_state, next_right_positions.at(active_right), true);
          const IndexedKeyframeCandidate right_next = make_indexed_keyframe_candidate(active_right_state, next_right_positions.at(active_right), false);

          IndexedKeyframeCandidate best_left;
          IndexedKeyframeCandidate best_right;
          int64_t best_score = std::numeric_limits<int64_t>::max();

          // After a keyframe preview the side that lands earlier decodes forward to the other one, so a pair is shown at
          // the later of its two keyframes. A relative seek only accepts pairs shown past the current position.
          const int64_t current_source_pts = static_cast<int64_t>((relative_seek_base_position - left.start_time_) / AV_TIME_TO_SEC) + left.source_start_pts_;
          const int64_t movement_tolerance = std::max<int64_t>(left.delta_pts_ > 0 ? left.delta_pts_ / 2 : 0, time_ms_to_av_time(4.0));
          auto pair_moves_in_seek_direction = [&](const IndexedKeyframeCandidate& left_candidate, const IndexedKeyframeCandidate& right_candidate) {
            if (relative_seek_direction == 0) {
              return true;
            }
            const int64_t shown_pts = std::max(left_candidate.sync_pts, right_candidate.sync_pts);
            return relative_seek_direction > 0 ? shown_pts > current_source_pts + movement_tolerance : shown_pts < current_source_pts - movement_tolerance;
          };

          const IndexedKeyframeCandidate left_candidates[] = {left_previous, left_next};
          const IndexedKeyframeCandidate right_candidates[] = {right_previous, right_next};
          for (const auto& left_candidate : left_candidates) {
            if (!left_candidate.valid) {
              continue;
            }
            for (const auto& right_candidate : right_candidates) {
              if (!right_candidate.valid) {
                continue;
              }

              if (!pair_moves_in_seek_direction(left_candidate, right_candidate)) {
                continue;
              }

              const int64_t sync_distance = std::llabs(left_candidate.sync_pts - right_candidate.sync_pts);
              const int64_t target_distance = std::max(std::llabs(left_candidate.sync_pts - target_source_pts), std::llabs(right_candidate.sync_pts - target_source_pts));
              const int64_t score = sync_distance * 8 + target_distance;
              if (score < best_score) {
                best_score = score;
                best_left = left_candidate;
                best_right = right_candidate;
              }
            }
          }

          if (best_left.valid && best_right.valid) {
            demux_seek_positions[LEFT] = best_left.position;
            demux_seek_backward_by_side[LEFT] = best_left.backward;
            demux_seek_positions[active_right] = best_right.position;
            demux_seek_backward_by_side[active_right] = best_right.backward;
            indexed_preview_sides.insert(LEFT);
            indexed_preview_sides.insert(active_right);
          } else if (relative_seek_direction != 0) {
            // No indexed pair moves in the pressed direction (index not loaded yet, unusable, or no keyframe left on that
            // side): keep the directional search around the target chosen above.
          } else {
            const IndexedKeyframeCandidate left_candidate = choose_nearest_indexed_candidate(left_previous, left_next);
            const IndexedKeyframeCandidate right_candidate = choose_nearest_indexed_candidate(right_previous, right_next);
            if (left_candidate.valid) {
              demux_seek_positions[LEFT] = left_candidate.position;
              demux_seek_backward_by_side[LEFT] = left_candidate.backward;
              indexed_preview_sides.insert(LEFT);
            }
            if (right_candidate.valid) {
              demux_seek_positions[active_right] = right_candidate.position;
              demux_seek_backward_by_side[active_right] = right_candidate.backward;
              indexed_preview_sides.insert(active_right);
            }
          }

          if (config_.verbose && best_left.valid && best_right.valid) {
            std::cout << string_sprintf("Seek keyframe: indexed preview pair left %.3fs, right %.3fs, sync delta %.3fs", demux_seek_positions[LEFT] - left.start_time_, demux_seek_positions[active_right] - active_right_state.start_time_,
                                        std::llabs(best_left.sync_pts - best_right.sync_pts) * AV_TIME_TO_SEC)
                      << std::endl;
          }
        }

        // Keyframe navigation: the side owning the resolved keyframe seeks exactly onto it, the other compared side
        // seeks to the preroll keyframe of its matching position (upstream #156/#186 demuxer helpers).
        const bool keyframe_owner_left = keyframe_seek && keyframe_resolve.candidate_owner == SideType::Left;
        constexpr float kKeyframeSnapBias = 1e-3F;
        const bool keyframe_backward_snap = keyframe_seek && seek_relative > 0.0F;

        auto seek_demuxer_for_preview = [&](const Side& side) {
          const float position = demux_seek_positions.at(side);
          const bool seek_backward = demux_seek_backward_by_side.at(side);
          if (keyframe_seek && (side == LEFT || side == active_right)) {
            const bool is_owner = (keyframe_owner_left && side == LEFT) || (!keyframe_owner_left && side == active_right);
            return is_owner ? demuxers_[side]->seek_keyframe_owner(keyframe_resolve.target_demuxer_position)
                            : demuxers_[side]->seek_keyframe_preroll(keyframe_backward_snap ? position + kKeyframeSnapBias : position);
          }
          if (keyframe_preview_seek && indexed_preview_sides.count(side) != 0) {
            // position is the timestamp of an index entry, i.e. of the chosen keyframe itself. Index timestamps are DTS in
            // MP4/MOV while seeking compares presentation times (pts >= dts), so a backward search from it can land on the
            // previous keyframe; a forward search from just before it finds exactly that keyframe in every container.
            constexpr float kIndexedKeyframeBias = 1e-3F;
            if (demuxers_[side]->seek(position - kIndexedKeyframeBias, false)) {
              return true;
            }
          }
          bool result = demuxers_[side]->seek(position, seek_backward);
          if (!result && keyframe_preview_seek && !seek_backward) {
            result = demuxers_[side]->seek(position, true);
          }
          return result;
        };

        // Seek all right videos and track failures
        bool seek_failed = false;

        {
          PerfScopedTimer seek_demux_timer("seek.demux_us");

          for (const auto& side : seek_sides) {
            if (side.is_right()) {
#ifdef _DEBUG
              std::cout << "SEEK: next_right_position=" << (int)(demux_seek_positions.at(side) * 1000) << " (side=" << side.to_string() << "), backward=" << demux_seek_backward_by_side.at(side) << std::endl;
#endif
              const bool right_seek_result = seek_demuxer_for_preview(side);
              if (!right_seek_result && (!demux_seek_backward_by_side.at(side) || keyframe_preview_seek || keyframe_seek)) {
                seek_failed = true;
              }
#ifdef _DEBUG
              std::cout << "Right seek result: " << right_seek_result << " - side: " << side.to_string() << std::endl;
#endif
            }
          }

#ifdef _DEBUG
          std::cout << "SEEK: next_left_position=" << (int)(demux_seek_positions.at(LEFT) * 1000) << ", backward=" << demux_seek_backward_by_side.at(LEFT) << std::endl;
#endif
          const bool left_seek_result = seek_demuxer_for_preview(LEFT);
          if (!left_seek_result && (!demux_seek_backward_by_side.at(LEFT) || keyframe_preview_seek || keyframe_seek)) {
            seek_failed = true;
          }
#ifdef _DEBUG
          std::cout << "Left seek result: " << left_seek_result << " - side: " << LEFT.to_string() << std::endl;
#endif
        }

        // Restore all positions if any seek failed
        if (seek_failed) {
          worker_result.seek_failed = true;

          demuxers_[LEFT]->seek(left_position, true);

          for (const auto& side : seek_sides) {
            if (side.is_right()) {
              SideState& right_state = side_states.at(side);
              demuxers_[side]->seek(compute_right_position(right_state), true);
            }
          }
        }

        set_sides_seeking(seek_sides, false);
        seeking_ = false;

        // allow packet and frame queues to receive data again
        for (const auto& side : seek_sides) {
          packet_queues_[side]->restart();
          decoded_frame_queues_[side]->restart();
          filtered_frame_queues_[side]->restart();
          converted_frame_queues_[side]->restart();
        }
        notify_pipeline_state_changed();
          return true;
        };

        auto round_static_right_time_shift = [&]() {
          static_right_time_shift = requested_static_right_time_shift;
          // round away from zero to nearest 2 ms
          if (static_right_time_shift > 0) {
            static_right_time_shift = ((static_right_time_shift / 1000) + 2) * 1000;
          } else if (static_right_time_shift < 0) {
            static_right_time_shift = ((static_right_time_shift / 1000) - 2) * 1000;
          }
        };

        struct PendingSeekReset {
          SideState* side_state;
          int64_t target_pts;
          bool wait_for_target;
          int64_t base_time_shift;
          bool apply_dynamic_time_shift;
          int discarded_frames{0};
          bool reached_target{false};
          bool decode_stopped{false};
          AVFrameUniquePtr candidate{nullptr, avframe_deleter};
          // newest discarded frame, kept by a cancellable decode-ahead wait
          AVFrameUniquePtr last_discarded{nullptr, avframe_deleter};

          PendingSeekReset(SideState& side_state, const int64_t target_pts, const bool wait_for_target, const int64_t base_time_shift, const bool apply_dynamic_time_shift)
              : side_state(&side_state), target_pts(target_pts), wait_for_target(wait_for_target), base_time_shift(base_time_shift), apply_dynamic_time_shift(apply_dynamic_time_shift) {}
        };

        std::vector<PendingSeekReset> pending_resets;
        auto build_pending_resets = [&](const bool wait_for_target) {
          pending_resets.clear();
          pending_resets.emplace_back(left, target_left_pts, wait_for_target, -left.source_start_pts_, false);

          for (const auto& side : seek_sides) {
            if (side.is_right()) {
              SideState& right_state = side_states.at(side);

              const int64_t base_time_shift = static_right_time_shift - right_state.source_start_pts_;
              right_state.effective_time_shift_ = base_time_shift;
              pending_resets.emplace_back(right_state, target_right_pts_by_side.at(side), wait_for_target, base_time_shift, true);
            }
          }
        };

        // Pops converted frames until every side reaches its target (or decoding stops). A cancellable wait (decode-ahead)
        // returns true as soon as a newer seek cancels it.
        auto wait_for_pending_resets = [&](const bool cancellable) -> bool {
          PerfScopedTimer preview_wait_timer("seek.preview_wait_us");
          size_t pending_reset_count = pending_resets.size();
          while (pending_reset_count > 0 && keep_running()) {
            if (cancellable && decode_ahead_cancel.load(std::memory_order_relaxed)) {
              return true;
            }

            for (auto& reset : pending_resets) {
              if (reset.reached_target || reset.decode_stopped) {
                continue;
              }

              AVFrameUniquePtr candidate{nullptr, avframe_deleter};
              if (!converted_frame_queues_[reset.side_state->side_]->pop_for(candidate, SLEEP_PERIOD_MS)) {
                if (converted_frame_queues_[reset.side_state->side_]->is_stopped()) {
                  reset.decode_stopped = true;
                  pending_reset_count--;
                }
                continue;
              }

              const int64_t target_tolerance = std::max<int64_t>(reset.side_state->delta_pts_ > 0 ? reset.side_state->delta_pts_ / 2 : 0, time_ms_to_av_time(4.0));
              if (candidate == nullptr || !reset.wait_for_target || candidate->pts >= (reset.target_pts - target_tolerance)) {
                reset.candidate = std::move(candidate);
                reset.reached_target = reset.candidate != nullptr;
                reset.decode_stopped = reset.candidate == nullptr;
                pending_reset_count--;
                continue;
              }

              reset.discarded_frames++;
              if (cancellable) {
                reset.last_discarded = std::move(candidate);
              }
            }
          }
          return false;
        };

        bool use_decode_ahead = decode_ahead;
        if (!use_decode_ahead && !reposition_pipeline()) {
          return worker_result;
        }
        round_static_right_time_shift();
        build_pending_resets(use_decode_ahead || !fast_preview_seek);
        const bool decode_ahead_canceled = wait_for_pending_resets(use_decode_ahead);

        if (use_decode_ahead && decode_ahead_canceled) {
          // Show the newest frame reached so far: the displayed position then matches where the pipeline continues.
          for (auto& reset : pending_resets) {
            if (!reset.reached_target && reset.last_discarded != nullptr) {
              reset.candidate = std::move(reset.last_discarded);
              reset.reached_target = true;
            }
          }
        } else if (use_decode_ahead && keep_running() && !std::all_of(pending_resets.begin(), pending_resets.end(), [](const PendingSeekReset& reset) { return reset.reached_target; })) {
          // Decoding stopped before the target (end of stream): fall back to the regular seek.
          if (config_.verbose) {
            std::cout << "Seek decode-ahead: decoding stopped before the target, falling back to a regular seek" << std::endl;
          }
          use_decode_ahead = false;
          static_right_time_shift = requested_static_right_time_shift;
          if (!reposition_pipeline()) {
            return worker_result;
          }
          round_static_right_time_shift();
          build_pending_resets(!fast_preview_seek);
          wait_for_pending_resets(false);
        }
        worker_result.decode_ahead_used = use_decode_ahead;
        worker_result.decode_ahead_canceled = use_decode_ahead && decode_ahead_canceled;

        auto resolved_sync_pts = [&](const PendingSeekReset& reset, const AVFrame* frame) -> int64_t {
          if (frame == nullptr) {
            return std::numeric_limits<int64_t>::min();
          }

          int64_t time_shift = reset.base_time_shift;
          if (reset.apply_dynamic_time_shift) {
            time_shift += calculate_dynamic_time_shift(right_time_multiplier, frame->pts, true);
          }

          return frame->pts - time_shift;
        };

        auto fast_preview_sync_tolerance = [&]() -> int64_t {
          int64_t min_duration = std::numeric_limits<int64_t>::max();

          for (const auto& reset : pending_resets) {
            if (!reset.reached_target || reset.candidate == nullptr) {
              continue;
            }

            const int64_t duration = reset.side_state->delta_pts_ > 0 ? reset.side_state->delta_pts_ : ffmpeg::frame_duration(reset.candidate.get());
            if (duration > 0) {
              min_duration = std::min(min_duration, duration);
            }
          }

          const int64_t frame_tolerance = min_duration != std::numeric_limits<int64_t>::max() ? (min_duration * 8 / 10) : 0;
          return std::max<int64_t>(frame_tolerance, time_ms_to_av_time(4.0));
        };

        if (fast_preview_seek && seek_accuracy_ == SeekAccuracy::Hybrid && !use_decode_ahead) {
          PerfScopedTimer preview_sync_timer("seek.preview_sync_us");
          while (keep_running()) {
            PendingSeekReset* earliest_reset = nullptr;
            int64_t earliest_sync_pts = std::numeric_limits<int64_t>::max();
            int64_t latest_sync_pts = std::numeric_limits<int64_t>::min();
            int ready_preview_count = 0;

            for (auto& reset : pending_resets) {
              if (!reset.reached_target || reset.candidate == nullptr) {
                continue;
              }

              const int64_t sync_pts = resolved_sync_pts(reset, reset.candidate.get());
              latest_sync_pts = std::max(latest_sync_pts, sync_pts);
              if (sync_pts < earliest_sync_pts) {
                earliest_sync_pts = sync_pts;
                earliest_reset = &reset;
              }
              ready_preview_count++;
            }

            if (ready_preview_count < 2 || earliest_reset == nullptr || latest_sync_pts - earliest_sync_pts <= fast_preview_sync_tolerance()) {
              break;
            }

            AVFrameUniquePtr candidate{nullptr, avframe_deleter};
            if (!converted_frame_queues_[earliest_reset->side_state->side_]->pop_for(candidate, SLEEP_PERIOD_MS)) {
              if (converted_frame_queues_[earliest_reset->side_state->side_]->is_stopped()) {
                earliest_reset->decode_stopped = true;
                break;
              }
              continue;
            }
            if (candidate == nullptr) {
              earliest_reset->decode_stopped = true;
              break;
            }

            earliest_reset->candidate = std::move(candidate);
            earliest_reset->discarded_frames++;
          }
        }

        for (auto& reset : pending_resets) {
          SideState& side_state = *reset.side_state;

          if (reset.reached_target && reset.candidate != nullptr) {
            const double decode_ahead_from_seconds = (!side_state.frames_.empty() && side_state.frames_.front() != nullptr) ? side_state.frames_.front()->pts * AV_TIME_TO_SEC : -1.0;
            side_state.frame_ = std::move(reset.candidate);
            side_state.pts_ = side_state.frame_->pts;

            side_state.effective_time_shift_ = reset.base_time_shift;
            if (reset.apply_dynamic_time_shift) {
              side_state.effective_time_shift_ += calculate_dynamic_time_shift(right_time_multiplier, side_state.frame_->pts, true);
            }
            side_state.pts_ -= side_state.effective_time_shift_;
            set_sync_pts_metadata(side_state.frame_.get(), side_state.pts_);

            side_state.previous_decoded_picture_number_ = -1;
            side_state.decoded_picture_number_ = 1;

            side_state.frames_.clear();
            if (config_.verbose && use_decode_ahead) {
              std::cout << string_sprintf("Seek decode-ahead: %s from %.3fs to %.3fs, requested %.3fs, discarded %d frame(s)%s", side_state.side_.to_string().c_str(), decode_ahead_from_seconds, side_state.frame_->pts * AV_TIME_TO_SEC,
                                          reset.target_pts * AV_TIME_TO_SEC, reset.discarded_frames, decode_ahead_canceled ? " (canceled by a newer seek)" : "")
                        << std::endl;
            } else if (config_.verbose) {
              std::cout << string_sprintf("Seek responsive: %s first displayed pts %.3fs, requested %.3fs, discarded %d frame(s)", side_state.side_.to_string().c_str(), side_state.frame_->pts * AV_TIME_TO_SEC,
                                          reset.target_pts * AV_TIME_TO_SEC, reset.discarded_frames)
                        << std::endl;
            }
          } else {
            if (config_.verbose) {
              std::cout << string_sprintf("Seek responsive: %s did not reach requested pts %.3fs before decode stopped; keeping previous displayed frame", side_state.side_.to_string().c_str(), reset.target_pts * AV_TIME_TO_SEC)
                        << std::endl;
            }
          }
        }

        if (fast_preview_seek && seek_accuracy_ == SeekAccuracy::Hybrid && !worker_result.seek_failed && !use_decode_ahead) {
          worker_result.refinement_requested = true;
          worker_result.target_left_pts = target_left_pts;
          worker_result.target_right_pts = target_right_pts;
        }

        if (config_.verbose) {
          std::cout << string_sprintf("Seek %s: completed in %.1f ms", responsive_seek ? "responsive" : "legacy", -seek_timer.us_until_target() / 1000.0) << std::endl;
        }

          return worker_result;
        });

        while (seek_worker.wait_for(std::chrono::milliseconds(SLEEP_PERIOD_MS)) != std::future_status::ready) {
          pump_pending_events();
          if (decode_ahead && display_->has_pending_seek_request()) {
            // A newer seek cancels the decode-ahead and runs on the next iteration (instead of being dropped).
            display_->defer_seek_request();
            decode_ahead_cancel.store(true, std::memory_order_relaxed);
          }
          if (!keep_running()) {
            quit_all_queues();
          }
        }

        const SeekWorkerResult seek_worker_result = seek_worker.get();
        if (seek_worker_result.decode_ahead_canceled) {
          seek_base_override.valid = true;
          seek_base_override.frame_number = frame_number + 1;
          seek_base_override.left_position = next_left_position;
        }
        PerfMetrics::instance().increment_counter(seek_worker_result.seek_failed ? "seek.result.failed" : "seek.result.succeeded");
        if (seek_worker_result.refinement_requested) {
          PerfMetrics::instance().increment_counter("seek.refinement_requested");
        }
        display_->clear_transport_seek_preview();
        if (seek_worker_result.seek_failed) {
          if (keyframe_seek) {
            keyframe_navigation_.reset_session();
          }
          display_->set_pending_message(keyframe_seek ? "Keyframe navigation seek failed" : "Unable to seek past end of file");
        }
        if (seek_worker_result.refinement_requested && !display_->get_play()) {
          seek_refinement.request_after_preview(active_right, seek_worker_result.target_left_pts, seek_worker_result.target_right_pts);
        } else if (fast_preview_seek && seek_accuracy_ == SeekAccuracy::Keyframe && !seek_worker_result.seek_failed) {
          display_->set_pending_message("Snapped to keyframe");
        }
        if (seek_worker_result.dims_changed) {
          display_->reinitialize_video_dimensions(static_cast<unsigned>(canvas_width_), static_cast<unsigned>(canvas_height_));
        }
        if (bit_depth_change_pending) {
          display_->set_use_10_bpc(use_10_bpc_);
          scope_manager_->set_use_10_bpc(use_10_bpc_);
          scope_update_state_.reset();
          pending_bit_depth_change_ = false;
        }
        if (dither_change_pending) {
          pending_dither_change_ = false;
        }
        if (!mode_change_notification.empty()) {
          display_->notify_user(mode_change_notification);
        }

        frame_offset = 0;

        if (history_rebuild_seek) {
          if (history_rebuild.phase == HistoryRebuildState::Phase::Seeking) {
            history_rebuild.phase = HistoryRebuildState::Phase::Decoding;
            forward_navigate_frames = 1;
            display_->set_pending_message(HISTORY_REBUILD_MESSAGE);
          }
        } else if (frame_buffer_on_demand_) {
          history_ready = false;
        }

        if (keyframe_seek && !seek_worker_result.seek_failed) {
          // Verify the owner side landed on the resolved keyframe (commits the navigation cursor) and report it.
          const playback_keyframe::KeyframeNavigationStatus landing_status = keyframe_navigation_.verify_landing_from_frames(keyframe_resolve, active_right_index_, left.frame_.get(), left_demuxer, right_ptr->frame_.get(), active_demuxer);
          if (const char* nav_message = playback_keyframe::keyframe_navigation_message(landing_status)) {
            display_->set_pending_message(nav_message);
          }
          if (keyframe_landing_observer_) {
            playback_keyframe::KeyframeNavigationLandingObservation observation;
            observation.candidate_owner = keyframe_resolve.candidate_owner;
            observation.active_right_index = active_right_index_;
            observation.requested_owner_demuxer_seconds = keyframe_resolve.target_demuxer_position;
            observation.requested_comparison_timeline_seconds = keyframe_resolve.comparison_timeline_position;
            observation.verification_status = landing_status;

            const bool landed_on_left = keyframe_resolve.candidate_owner == SideType::Left;
            if (landed_on_left) {
              if (left.frame_ != nullptr && left.frame_->pts != AV_NOPTS_VALUE) {
                observation.actual_owner_demuxer_seconds = playback_keyframe::avframe_pts_to_demuxer_seconds(left.frame_->pts, left_demuxer.video_start_time_seconds());
                observation.actual_owner_demuxer_valid = true;
                observation.actual_comparison_timeline_seconds = observation.actual_owner_demuxer_seconds;
                observation.actual_comparison_timeline_valid = true;
              }
            } else if (right_ptr->frame_ != nullptr && right_ptr->frame_->pts != AV_NOPTS_VALUE) {
              observation.actual_owner_demuxer_seconds = playback_keyframe::avframe_pts_to_demuxer_seconds(right_ptr->frame_->pts, active_demuxer.video_start_time_seconds());
              observation.actual_owner_demuxer_valid = true;
              const playback_keyframe::MappedPosition mapped =
                  playback_keyframe::comparison_timeline_for_right_demuxer_position(keyframe_request, active_right_index_, observation.actual_owner_demuxer_seconds, static_cast<float>(shortest_duration_));
              if (mapped.ok) {
                observation.actual_comparison_timeline_seconds = mapped.seconds;
                observation.actual_comparison_timeline_valid = true;
              }
            }

            keyframe_landing_observer_(observation);
          }
        }

        // don't sync until the next iteration to prevent freezing when comparing a single image
        skip_update = true;
      }

      bool store_frames = false;
      bool adjusting = false;
      const auto should_process_side = [&](const Side& side) { return side.is_left() || seek_mode_ == SeekMode::Legacy || side == active_right; };
      if (seek_refinement.active && seek_refinement.right_side != active_right) {
        seek_refinement.cancel();
      }
      if (seek_refinement.pending_after_preview && seek_refinement.right_side != active_right) {
        seek_refinement.cancel();
      }
      const bool refining_seek = seek_refinement.active && seek_refinement.right_side == active_right;

      // keep showing currently displayed frame for another iteration?
      const bool paused_forward_step = !display_->get_play() && forward_navigate_frames > 0;
      skip_update = skip_update || ((timer_->us_until_target() - refresh_time_deque.average()) > 0 && !paused_forward_step && !refining_seek);
      const bool fetch_next_frame = display_->get_play() || (forward_navigate_frames > 0) || refining_seek;

      // use the delta between current and previous PTS as the tolerance which determines whether we have to adjust
      const int64_t min_delta = playback_timing::compute_min_delta(left.delta_pts_, right_ptr->delta_pts_);

#ifdef _DEBUG
      const std::string current_state =
          string_sprintf("left_pts=%5d, left_is_behind=%d, right_pts=%5d, right_is_behind=%d, min_delta=%5d, effective_right_time_shift=%5d", left.pts_ / 1000, playback_timing::is_behind(left.pts_, right_ptr->pts_, min_delta),
                         (right_ptr->pts_ + static_right_time_shift) / 1000, playback_timing::is_behind(right_ptr->pts_, left.pts_, min_delta), min_delta / 1000, right_ptr->effective_time_shift_ / 1000);

      if (current_state != previous_state) {
        std::cout << current_state << std::endl;
      }

      previous_state = current_state;
#endif
      auto pop_frame = [&](SideState& side_state) {
        const bool result = refining_seek ? converted_frame_queues_[side_state.side_]->pop_for(side_state.frame_, SLEEP_PERIOD_MS) : converted_frame_queues_[side_state.side_]->pop(side_state.frame_);

        if (result) {
          side_state.decoded_picture_number_++;
        }

        return result;
      };
      auto sync_frame_queue = [&](SideState& side_state, const SideState& other_side) {
        if (playback_timing::is_behind(side_state.pts_, other_side.pts_, min_delta)) {
          adjusting = true;

          pop_frame(side_state);
        }
      };

      sync_frame_queue(left, *right_ptr);
      sync_frame_queue(*right_ptr, left);

      // handle regular playback only
      if (!skip_update && display_->get_buffer_play_loop_mode() == Display::Loop::Off) {
        if (!adjusting && fetch_next_frame) {
          // pop for all videos
          bool all_popped = true;

          for (auto& side_state : side_states.states()) {
            if (!should_process_side(side_state.side_)) {
              continue;
            }
            all_popped = all_popped && pop_frame(side_state);
          }

          // if any of the videos are not popped, set the frame to nullptr and update the timer
          if (!all_popped) {
            for (auto& side_state : side_states.states()) {
              if (!should_process_side(side_state.side_)) {
                continue;
              }
              side_state.frame_ = nullptr;
            }

            timer_->update();
          } else {
            store_frames = true;

            for (auto& side_state : side_states.states()) {
              if (side_state.side_.is_right()) {
                if (!should_process_side(side_state.side_)) {
                  continue;
                }
                side_state.effective_time_shift_ = static_right_time_shift + calculate_dynamic_time_shift(right_time_multiplier, side_state.frame_->pts, true) - side_state.source_start_pts_;
              }
            }

            // update timer for regular playback
            if (refining_seek && !display_->get_play()) {
              timer_->reset();
            } else if (frame_number > 0) {
              const int64_t play_frame_delay = compute_frame_delay(left.frame_->pts - left.pts_ - left.effective_time_shift_, right_ptr->frame_->pts - right_ptr->pts_ - right_ptr->effective_time_shift_);

              const float pace_divisor = display_->get_play() ? display_->get_playback_speed_factor() : 1.0f;
              timer_->shift_target(static_cast<int64_t>(play_frame_delay / pace_divisor));
            } else {
              timer_->update();
            }

            // update first PTS for all videos
            for (auto& side_state : side_states.states()) {
              if (!should_process_side(side_state.side_)) {
                continue;
              }
              if (side_state.first_pts_ == INT64_MIN) {
                side_state.first_pts_ = side_state.frame_->pts;
              }
            }
          }
        } else {
          timer_->reset();
        }
      }

      // for frame-accurate forward navigation, decrement counter when frame is stored in buffer
      if (store_frames && (forward_navigate_frames > 0)) {
        forward_navigate_frames--;
      }

      auto update_frame_timing = [](SideState& side_state, const int64_t& time_shift) {
        if (side_state.frame_ != nullptr) {
          side_state.effective_time_shift_ = time_shift;
          // determine time-shifted PTS (note: new_pts only differs from frame->pts on the right side)
          const int64_t new_pts = side_state.frame_->pts - side_state.effective_time_shift_;

          if ((side_state.decoded_picture_number_ - side_state.previous_decoded_picture_number_) == 1) {
            // compute the average PTS delta in a rolling-window fashion
            const int64_t last_duration = new_pts - side_state.pts_;
            side_state.frame_duration_deque_.push_back(last_duration);
            side_state.delta_pts_ = side_state.frame_duration_deque_.average();
          }

          if (side_state.delta_pts_ > 0) {
            // use the average PTS delta for frame duration
            ffmpeg::frame_duration(side_state.frame_.get()) = side_state.delta_pts_;

            if (!side_state.frames_.empty() && side_state.frames_.back()->pts == side_state.first_pts_) {
              // update the duration of the first stored frame once the second frame has been decoded
              ffmpeg::frame_duration(side_state.frames_.back().get()) = side_state.delta_pts_;
            }
          } else {
            side_state.delta_pts_ = ffmpeg::frame_duration(side_state.frame_.get());
          }

          side_state.pts_ = new_pts;
          set_sync_pts_metadata(side_state.frame_.get(), side_state.pts_);
          side_state.previous_decoded_picture_number_ = side_state.decoded_picture_number_;
        }
      };

      update_frame_timing(left, -left.source_start_pts_);

      for (auto& right_state : side_states.states()) {
        const Side& side = right_state.side_;
        if (side.is_right()) {
          if (!should_process_side(side)) {
            continue;
          }
          int64_t right_time_shift = right_state.effective_time_shift_;
          if (right_state.frame_ != nullptr) {
            right_time_shift = static_right_time_shift + calculate_dynamic_time_shift(right_time_multiplier, right_state.frame_->pts, true) - right_state.source_start_pts_;
          }
          update_frame_timing(right_state, right_time_shift);
        }
      }

      auto manage_frame_buffer = [&](SideState& side_state) {
        auto& frame = side_state.frame_;
        auto& frames = side_state.frames_;

        if (store_frames) {
          const size_t capacity = (frame_buffer_on_demand_ && !history_ready && !history_rebuild.active()) ? 1 : frame_buffer_size_;
          while (!frames.empty() && frames.size() >= capacity) {
            frames.pop_back();
          }
          frames.push_front(std::move(frame));
        } else if (frame != nullptr) {
          if (!frames.empty()) {
            frames.front() = std::move(frame);
          } else {
            frames.push_front(std::move(frame));
          }
        }
      };

      manage_frame_buffer(left);

      for (auto& right_state : side_states.states()) {
        const Side& side = right_state.side_;
        if (side.is_right()) {
          if (!should_process_side(side)) {
            continue;
          }
          manage_frame_buffer(right_state);
        }
      }

      bool all_stopped = true;
      for (auto& pair : converted_frame_queues_) {
        if (should_process_side(pair.first)) {
          all_stopped = all_stopped && pair.second->is_stopped();
        }
      }

      if (refining_seek) {
        const int64_t left_target_tolerance = std::max<int64_t>(left.delta_pts_ > 0 ? left.delta_pts_ / 2 : 0, time_ms_to_av_time(4.0));
        const int64_t right_target_tolerance = std::max<int64_t>(right_ptr->delta_pts_ > 0 ? right_ptr->delta_pts_ / 2 : 0, time_ms_to_av_time(4.0));
        const bool left_reached_target = !left.frames_.empty() && left.frames_.front() != nullptr && left.frames_.front()->pts >= (seek_refinement.target_left_pts - left_target_tolerance);
        const bool right_reached_target = !right_ptr->frames_.empty() && right_ptr->frames_.front() != nullptr && right_ptr->frames_.front()->pts >= (seek_refinement.target_right_pts - right_target_tolerance);
        const bool refinement_decode_stopped = converted_frame_queues_[LEFT]->is_stopped() || converted_frame_queues_[active_right]->is_stopped();

        if ((left_reached_target && right_reached_target) || refinement_decode_stopped) {
          if (config_.verbose) {
            auto front_pts_in_seconds = [](const SideState& side_state) -> double {
              return (!side_state.frames_.empty() && side_state.frames_.front() != nullptr) ? side_state.frames_.front()->pts * AV_TIME_TO_SEC : 0.0;
            };
            std::cout << string_sprintf("Seek hybrid: refinement %s (left %.3fs / %.3fs, right %.3fs / %.3fs)", left_reached_target && right_reached_target ? "completed" : "stopped",
                                        front_pts_in_seconds(left), seek_refinement.target_left_pts * AV_TIME_TO_SEC, front_pts_in_seconds(*right_ptr), seek_refinement.target_right_pts * AV_TIME_TO_SEC)
                      << std::endl;
          }
          seek_refinement.cancel();
          display_->clear_pending_message();
          timer_->reset();
        }
      }

      const bool no_activity = !skip_update && !adjusting && !store_frames;
      const bool end_of_file = no_activity && all_stopped;
      const bool buffer_is_full = left.frames_.size() == frame_buffer_size_ && right_ptr->frames_.size() == frame_buffer_size_;

      // If we're frame-stepping and hit EOF, stop trying to fetch more frames.
      if (end_of_file && (forward_navigate_frames > 0) && !display_->get_play()) {
        forward_navigate_frames = 0;
      }

      const int last_common_frame_index = static_cast<int>(std::min(left.frames_.size(), right_ptr->frames_.size()) - 1);

      frame_offset = playback_navigation::adjusted_frame_offset(frame_offset, buffer_offset_delta_consumed ? 0 : (display_->get_frame_buffer_offset_delta() + step_forward_buffer_delta), last_common_frame_index);

      bool ui_refresh_performed = false;

      if (frame_offset >= 0 && !left.frames_.empty() && !right_ptr->frames_.empty()) {
        const bool is_playback_in_sync = playback_timing::is_in_sync(left.pts_, right_ptr->pts_, left.delta_pts_, right_ptr->delta_pts_);

        // reduce refresh rate to 10 Hz for faster re-syncing
        const bool skip_refresh = !is_playback_in_sync && display_refresh_timer.us_until_target() > -RESYNC_UPDATE_RATE_US;

        if (!skip_refresh) {
          const auto& left_frames_ref = !display_->get_swap_left_right() ? left.frames_ : right_ptr->frames_;
          const auto& right_frames_ref = !display_->get_swap_left_right() ? right_ptr->frames_ : left.frames_;

          const auto left_display_frame = left_frames_ref[frame_offset].get();
          const auto right_display_frame = right_frames_ref[frame_offset].get();
          const auto left_state_frame = left.frames_[frame_offset].get();
          const auto right_state_frame = right_ptr->frames_[frame_offset].get();

          auto refresh_from_frame_if_changed = [&](SideState& side_state, const AVFrame* frame) {
            const int frame_filter_generation = FrameMetadata::get_filter_generation(frame);

            // Use filter generation as a cheap dirty bit and skip string work for unchanged frames.
            if (frame_filter_generation < 0 || frame_filter_generation == side_state.last_filter_generation_) {
              return false;
            }

            const std::string frame_filters = FrameMetadata::get_resolved_filters(frame);
            if (frame_filters.empty()) {
              return false;
            }

            refresh_side_filter_metadata(side_state.side_, frame_filters);

            side_state.last_filter_generation_ = frame_filter_generation;
            side_state.last_filter_description_ = frame_filters;

            return true;
          };

          bool metadata_changed = false;
          metadata_changed = refresh_from_frame_if_changed(left, left_state_frame) || metadata_changed;
          metadata_changed = refresh_from_frame_if_changed(*right_ptr, right_state_frame) || metadata_changed;

          // An "auto" hardware decoder that found out it cannot decode the stream reopens in software while decoding: the overlay was built before that.
          auto refresh_hardware_if_changed = [&](SideState& side_state) {
            const unsigned generation = video_decoders_[side_state.side_]->hw_fallback_generation();
            if (generation == side_state.last_hw_fallback_generation_) {
              return false;
            }
            side_state.last_hw_fallback_generation_ = generation;
            refresh_side_hardware_metadata(side_state.side_);
            return true;
          };
          metadata_changed = refresh_hardware_if_changed(left) || metadata_changed;
          metadata_changed = refresh_hardware_if_changed(*right_ptr) || metadata_changed;

          // Rebuild metadata overlay only when at least one side's filter metadata actually changed.
          if (metadata_changed) {
            display_->update_metadata(left_video_metadata_, right_video_info_[active_right].metadata);
          }

          // count the number of unique in-sync video frame combinations processed
          if (is_playback_in_sync) {
            const std::string frame_combo_tag = FrameMetadata::require_key(left_display_frame) + "|" + FrameMetadata::require_key(right_display_frame);

            if (frame_combo_tag != previous_frame_combo_tag) {
              unique_frame_combo_tags_processed++;
              previous_frame_combo_tag = frame_combo_tag;
            }
          }

          // conditionally refresh display in an attempt to keep up with the target playback speed
          const uint64_t next_refresh_frame_number = lrintf(next_refresh_at);

          if (frame_number >= next_refresh_frame_number) {
            // conditionally update the display; otherwise, sleep to conserve resources
            display_refresh_timer.update();

            update_display_transport_status();
            if (restore_verify_refreshes >= 0 && left_state_frame != nullptr && !seeking_.load()) {
              if (left_state_frame->pts == config_.restart.left_frame_pts || ++restore_verify_refreshes > 200) {
                if (config_.verbose) {
                  std::cout << string_sprintf("Restored left frame pts %lld (%s), right %zu", static_cast<long long>(left_state_frame->pts), left_state_frame->pts == config_.restart.left_frame_pts ? "same frame" : "NOT the same frame",
                                              active_right_index_ + 1)
                            << std::endl;
                }
                restore_verify_refreshes = -1;
              }
            }
            if (display_->possibly_refresh(left_display_frame, right_display_frame)) {
              // Energy-saving gating for scope windows
              const auto scope_sample = ScopeUpdateState::capture(left_display_frame, right_display_frame, scope_window_roi, display_->get_swap_left_right());
              const bool scope_state_changed = scope_update_state_.has_changed(scope_sample);

              if (scope_state_changed) {
                scope_manager_->submit_jobs(left_display_frame, right_display_frame);
                scope_manager_->wait_all();

                scope_update_state_.update(scope_sample);

                if (scope_manager_->has_fatal_error()) {
                  throw std::runtime_error(scope_manager_->fatal_error_message());
                }
                scope_manager_->render_all();
              }

              refresh_time_deque.push_back(-display_refresh_timer.us_until_target());
            } else {
              sleep_for_ms(refresh_time_deque.average() / 1000);
            }

            ui_refresh_performed = true;

            // calculate next refresh time dynamically based on target playback speed and current refresh timing
            const double target_time_us = std::max(1000.0, static_cast<double>(std::max(ffmpeg::frame_duration(left_display_frame), ffmpeg::frame_duration(right_display_frame))) / display_->get_playback_speed_factor());
            const double refresh_time_us = static_cast<double>(refresh_time_deque.average());

            next_refresh_at += std::max(1.0 + (frame_number - next_refresh_frame_number), refresh_time_us / target_time_us);
          }

          // check if sleeping is the best option for accurate playback by taking the average refresh time into account
          const int64_t time_until_final_refresh = timer_->us_until_target();

          if (!refining_seek && !adjusting && time_until_final_refresh > 0 && time_until_final_refresh < refresh_time_deque.average()) {
            timer_->wait(time_until_final_refresh);
          } else if (time_until_final_refresh <= 0 && display_->get_buffer_play_loop_mode() != Display::Loop::Off) {
            // auto-adjust current frame during in-buffer playback
            switch (display_->get_buffer_play_loop_mode()) {
              case Display::Loop::ForwardOnly:
                frame_offset = playback_navigation::next_forward_only_offset(frame_offset, last_common_frame_index);
                break;
              case Display::Loop::ReverseOnly:
                if (frame_offset == last_common_frame_index) {
                  frame_offset = 0;
                } else {
                  frame_offset = playback_navigation::adjusted_frame_offset(frame_offset, 1, last_common_frame_index);
                }
                break;
              case Display::Loop::PingPong: {
                const bool buffer_play_forward = display_->get_buffer_play_forward();
                const playback_navigation::PingPongStep step = playback_navigation::next_ping_pong_step(frame_offset, last_common_frame_index, buffer_play_forward);
                if (step.forward != buffer_play_forward) {
                  display_->toggle_buffer_play_direction();
                }
                frame_offset = step.offset;
                break;
              }
              default:
                break;
            }

            // update timer for accurate in-buffer playback
            const int64_t in_buffer_frame_delay = playback_timing::compute_frame_delay(ffmpeg::frame_duration(left.frames_[frame_offset].get()), ffmpeg::frame_duration(right_ptr->frames_[frame_offset].get()));

            timer_->shift_target(in_buffer_frame_delay / display_->get_playback_speed_factor());
          }

          // enter in-buffer playback once if buffer is full or EOF reached
          if (auto_loop_mode_ != Display::Loop::Off && !auto_loop_triggered && (buffer_is_full || end_of_file)) {
            display_->set_buffer_play_loop_mode(auto_loop_mode_);

            auto_loop_triggered = true;
          }
        }
      }

      if (ui_refresh_performed) {
        if (seek_refinement.pending_after_preview && seek_refinement.right_side == active_right) {
          seek_refinement.start_pending();
          display_->set_pending_message("Syncing...");
          timer_->reset();
        }

        full_cycle_time_deque.push_back(-full_cycle_timer.us_until_target());

        // update video/UI frame rate string every second (or if deque gets full)
        if ((full_cycle_time_deque.sum() > NOMINAL_FPS_UPDATE_RATE_US) || full_cycle_time_deque.full()) {
          auto calculate_fps = [](const uint32_t num, const uint32_t denom) { return static_cast<float>(num) / static_cast<float>(denom); };

          const float video_fps = calculate_fps(ONE_SECOND_US * unique_frame_combo_tags_processed, full_cycle_time_deque.sum());
          const float ui_fps = calculate_fps(ONE_SECOND_US, full_cycle_time_deque.average());

          fps_message = string_sprintf("Video/UI FPS: %.1f/%.1f", video_fps, ui_fps);

          full_cycle_time_deque.clear();
          unique_frame_combo_tags_processed = 0;
        }
      }
    }
  } catch (...) {
    exception_holder_.store_current_exception();
  }

  // Quit queues for all videos (left and all right videos)
  quit_all_queues();
}
