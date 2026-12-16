#include "demuxer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include "ffmpeg.h"
#include "keyframe_index_probe.h"
#include "playback_keyframe.h"
#include "string_utils.h"

Demuxer::Demuxer(const Side& side, const std::string& demuxer_name, const std::string& file_name, AVDictionary* demuxer_options, const AVDictionary* decoder_options) : SideAware(side), demuxer_name_(demuxer_name), file_name_(file_name) {
  ScopedLogSide scoped_log_side(side);

  if (demuxer_options != nullptr) {
    av_dict_copy(&demuxer_options_copy_, demuxer_options, 0);
  }

  const AVInputFormat* input_format = nullptr;

  if (!demuxer_name.empty()) {
    input_format = av_find_input_format(demuxer_name.c_str());

    if (input_format == nullptr) {
      throw std::runtime_error(file_name + ": Demuxer '" + demuxer_name + "' not found");
    }
  }

  ffmpeg::check(file_name, avformat_open_input(&format_context_, file_name.c_str(), const_cast<AVInputFormat*>(input_format), &demuxer_options));
  ffmpeg::check_dict_is_empty(demuxer_options, string_sprintf("Demuxer %s", format_name().c_str()));

  // Try to find best stream first
  video_stream_index_ = av_find_best_stream(format_context_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);

  const unsigned int nb_streams_before = format_context_->nb_streams;

  AVDictionary** opts_for_streams = (AVDictionary**)av_calloc(nb_streams_before, sizeof(AVDictionary*));

  // User-specified options are only used if we have a valid video stream index
  if (video_stream_index_ >= 0) {
    av_dict_copy(&opts_for_streams[video_stream_index_], decoder_options, 0);
  }

  // Achtung: avformat_find_stream_info() may modify the copied options
  ffmpeg::check(file_name, avformat_find_stream_info(format_context_, opts_for_streams));

  if (format_context_->nb_streams == 0) {
    throw std::runtime_error(file_name + ": No streams found in container");
  }

  if (video_stream_index_ < 0) {
    // Try manual search for video stream
    for (unsigned int i = 0; i < format_context_->nb_streams; i++) {
      const AVStream* stream = format_context_->streams[i];

      if (stream != nullptr && stream->codecpar != nullptr && stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
        video_stream_index_ = i;
        break;
      }
    }

    if (video_stream_index_ < 0) {
      throw std::runtime_error(file_name + ": No video stream found");
    }
  }

  for (unsigned int i = 0; i < nb_streams_before; i++) {
    av_dict_free(&opts_for_streams[i]);
  }

  av_freep(&opts_for_streams);

  // Snapshot duration before the demux thread starts reading packets.
  const int64_t stream_duration = format_context_->streams[video_stream_index_]->duration;
  duration_ = stream_duration != AV_NOPTS_VALUE ? av_rescale_q(stream_duration, time_base(), AV_R_MICROSECONDS) : (format_context_->duration != AV_NOPTS_VALUE ? format_context_->duration : 0);

  keyframe_navigation_seekable_ = format_context_ != nullptr && format_context_->pb != nullptr && (format_context_->pb->seekable & AVIO_SEEKABLE_NORMAL) != 0;
}

Demuxer::~Demuxer() {
  av_packet_unref(&seek_packet_);
  close_probe_format_context();
  avformat_close_input(&format_context_);
  av_dict_free(&demuxer_options_copy_);
}

float Demuxer::video_start_time_seconds() const {
  return static_cast<float>(video_start_time()) * AV_TIME_TO_SEC;
}

AVCodecParameters* Demuxer::video_codec_parameters() {
  return format_context_->streams[video_stream_index_]->codecpar;
}

int Demuxer::video_stream_index() const {
  return video_stream_index_;
}

bool Demuxer::has_video_stream_packet_side_data(AVPacketSideDataType type) const {
  AVStream* stream = format_context_->streams[video_stream_index_];

  if (stream == nullptr) {
    return false;
  }

#if LIBAVFORMAT_VERSION_MAJOR >= 62
  return av_packet_side_data_get(stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data, type) != nullptr;
#else
  return av_stream_get_side_data(stream, type, nullptr) != nullptr;
#endif
}

bool Demuxer::get_content_light_metadata(unsigned* max_cll, unsigned* max_fall) const {
  if (max_cll != nullptr) {
    *max_cll = 0;
  }
  if (max_fall != nullptr) {
    *max_fall = 0;
  }

  AVStream* stream = format_context_->streams[video_stream_index_];

  if (stream == nullptr) {
    return false;
  }

#if LIBAVFORMAT_VERSION_MAJOR >= 62
  const AVPacketSideData* side_data = av_packet_side_data_get(stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data, AV_PKT_DATA_CONTENT_LIGHT_LEVEL);

  if (side_data == nullptr || side_data->data == nullptr || side_data->size < int(sizeof(AVContentLightMetadata))) {
    return false;
  }

  const auto* cll_metadata = reinterpret_cast<const AVContentLightMetadata*>(side_data->data);
#else
  size_t side_data_size = 0;
  const uint8_t* side_data = av_stream_get_side_data(stream, AV_PKT_DATA_CONTENT_LIGHT_LEVEL, &side_data_size);

  if (side_data == nullptr || side_data_size < sizeof(AVContentLightMetadata)) {
    return false;
  }

  const auto* cll_metadata = reinterpret_cast<const AVContentLightMetadata*>(side_data);
#endif

  if (max_cll != nullptr) {
    *max_cll = cll_metadata->MaxCLL;
  }
  if (max_fall != nullptr) {
    *max_fall = cll_metadata->MaxFALL;
  }

  return cll_metadata->MaxCLL > 0 || cll_metadata->MaxFALL > 0;
}

bool Demuxer::has_dolby_vision_enhancement_layer() const {
  AVStream* stream = format_context_->streams[video_stream_index_];

  if (stream == nullptr) {
    return false;
  }

#if LIBAVFORMAT_VERSION_MAJOR >= 62
  const AVPacketSideData* side_data = av_packet_side_data_get(stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);

  if (side_data == nullptr || side_data->data == nullptr || side_data->size < int(sizeof(AVDOVIDecoderConfigurationRecord))) {
    return false;
  }

  const auto* dovi_config = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(side_data->data);
#else
  size_t side_data_size = 0;
  const uint8_t* side_data = av_stream_get_side_data(stream, AV_PKT_DATA_DOVI_CONF, &side_data_size);

  if (side_data == nullptr || side_data_size < sizeof(AVDOVIDecoderConfigurationRecord)) {
    return false;
  }

  const auto* dovi_config = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(side_data);
#endif

  return dovi_config->el_present_flag != 0;
}

int Demuxer::dolby_vision_profile() const {
  AVStream* stream = format_context_->streams[video_stream_index_];

  if (stream == nullptr) {
    return -1;
  }

#if LIBAVFORMAT_VERSION_MAJOR >= 62
  const AVPacketSideData* side_data = av_packet_side_data_get(stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);

  if (side_data == nullptr || side_data->data == nullptr || side_data->size < int(sizeof(AVDOVIDecoderConfigurationRecord))) {
    return -1;
  }

  const auto* dovi_config = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(side_data->data);
#else
  size_t side_data_size = 0;
  const uint8_t* side_data = av_stream_get_side_data(stream, AV_PKT_DATA_DOVI_CONF, &side_data_size);

  if (side_data == nullptr || side_data_size < sizeof(AVDOVIDecoderConfigurationRecord)) {
    return -1;
  }

  const auto* dovi_config = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(side_data);
#endif

  return dovi_config->dv_profile;
}

AVRational Demuxer::time_base() const {
  return format_context_->streams[video_stream_index_]->time_base;
}

int64_t Demuxer::duration() const {
  return duration_;
}

int64_t Demuxer::container_start_time() const {
  return format_context_->start_time != AV_NOPTS_VALUE ? format_context_->start_time : 0;
}

int64_t Demuxer::video_start_time() const {
  const AVStream* video_stream = format_context_->streams[video_stream_index_];

  if (video_stream->start_time != AV_NOPTS_VALUE) {
    return av_rescale_q(video_stream->start_time, video_stream->time_base, AV_R_MICROSECONDS);
  }

  return container_start_time();
}

int Demuxer::rotation() const {
  double theta = 0;
  AVStream* stream = format_context_->streams[video_stream_index_];

#if LIBAVFORMAT_VERSION_MAJOR >= 62
  const AVPacketSideData* side_data = av_packet_side_data_get(stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);

  // require 9 integers (3x3 matrix) + allow hypothetical padding
  if (side_data != nullptr && side_data->data != nullptr && side_data->size >= int(9 * sizeof(int32_t))) {
    theta = -av_display_rotation_get(reinterpret_cast<const int32_t*>(side_data->data));
  }
#else
  uint8_t* displaymatrix = av_stream_get_side_data(stream, AV_PKT_DATA_DISPLAYMATRIX, nullptr);

  if (displaymatrix != nullptr) {
    theta = -av_display_rotation_get(reinterpret_cast<int32_t*>(displaymatrix));
  }
#endif

  theta -= 360 * floor(theta / 360 + 0.9 / 360);

  return theta;
}

AVRational Demuxer::guess_frame_rate(AVFrame* frame) const {
  return av_guess_frame_rate(format_context_, format_context_->streams[video_stream_index_], frame);
}

AVRational Demuxer::sample_aspect_ratio(AVFrame* frame) const {
  AVStream* stream = format_context_->streams[video_stream_index_];

  if (stream == nullptr) {
    return AVRational{0, 1};
  }

  return av_guess_sample_aspect_ratio(format_context_, stream, frame);
}

bool Demuxer::operator()(AVPacket& packet) {
  std::lock_guard<std::mutex> lock(index_mutex_);
  if (seek_packet_.data != nullptr) {
    // first video packet read by seek() to verify the landing (upstream #184); handed out instead of being read twice
    av_packet_move_ref(&packet, &seek_packet_);
    return true;
  }
  return av_read_frame(format_context_, &packet) >= 0;
}

bool Demuxer::seek(const float position, const bool backward) {
  ScopedLogSide scoped_log_side(get_side());
  std::lock_guard<std::mutex> lock(index_mutex_);

  av_packet_unref(&seek_packet_);

  AVStream* stream = format_context_->streams[video_stream_index_];
  const int64_t seek_target = av_rescale_q(static_cast<int64_t>(static_cast<double>(position) * AV_TIME_BASE), AV_TIME_BASE_Q, stream->time_base);
  const int flags = backward ? AVSEEK_FLAG_BACKWARD : 0;

  const int64_t min_ts = backward ? std::numeric_limits<int64_t>::min() : seek_target;
  const int64_t max_ts = backward ? seek_target : std::numeric_limits<int64_t>::max();

  // Fork fast path: one stream-level seek bounded on the requested side.
  bool sought = avformat_seek_file(format_context_, video_stream_index_, min_ts, seek_target, max_ts, flags) >= 0;
  if (!sought) {
    sought = av_seek_frame(format_context_, video_stream_index_, seek_target, flags) >= 0;
  }
  if (!keyframe_navigation_seekable_) {
    return sought;
  }

  // Upstream #184: some demuxers (MPEG-TS in particular) land on a dependent packet. Read the first video packet; when it
  // is a keyframe keep it for operator() (no extra I/O on the normal path), otherwise fall back to the verified search.
  if (sought) {
    while (av_read_frame(format_context_, &seek_packet_) >= 0) {
      if (seek_packet_.stream_index != video_stream_index_) {
        av_packet_unref(&seek_packet_);
        continue;
      }
      if ((seek_packet_.flags & AV_PKT_FLAG_KEY) != 0) {
        return true;
      }
      av_packet_unref(&seek_packet_);
      break;
    }
  }
  return verified_keyframe_seek(position, backward);
}

// Upstream's (#184) keyframe-verified seek, used only when the fast path did not land on a video keyframe.
// Caller holds index_mutex_.
bool Demuxer::verified_keyframe_seek(const float position, const bool backward) {
  av_packet_unref(&seek_packet_);

  const int64_t seek_target = static_cast<int64_t>(static_cast<double>(position) * AV_TIME_BASE);
  const int flags = backward ? AVSEEK_FLAG_BACKWARD : 0;

  const int64_t earliest = std::min(video_start_time(), container_start_time()) - AV_TIME_BASE;
  const int64_t tolerance = std::max<int64_t>(1000, static_cast<int64_t>((std::nextafter(position, std::numeric_limits<float>::max()) - position) * AV_TIME_BASE));

  int64_t step = AV_TIME_BASE / 8;

  if (!backward) {
    const AVRational fps = guess_frame_rate();

    if (fps.num > 0 && fps.den > 0) {
      const int64_t delay = std::max(0, video_codec_parameters()->video_delay);
      step = std::max(step, av_rescale_q(delay + 1, av_inv_q(fps), AV_R_MICROSECONDS));
    }
  }

  int64_t candidate = seek_target;
  bool retry = false;

  for (;;) {
    int result = av_seek_frame(format_context_, -1, candidate, flags);
    if (result < 0 && candidate == earliest) {
      result = av_seek_frame(format_context_, -1, 0, AVSEEK_FLAG_BYTE);
    }
    if (result >= 0) {
      while (av_read_frame(format_context_, &seek_packet_) >= 0) {
        if (seek_packet_.stream_index == video_stream_index_) {
          const bool keyframe = (seek_packet_.flags & AV_PKT_FLAG_KEY) != 0;
          if (keyframe) {
            const int64_t pts = seek_packet_.pts != AV_NOPTS_VALUE ? seek_packet_.pts : seek_packet_.dts;
            const int64_t pts_us = pts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : av_rescale_q(pts, time_base(), AV_R_MICROSECONDS);
            if (pts_us == AV_NOPTS_VALUE || (backward ? (candidate == earliest || pts_us <= seek_target + tolerance) : pts_us >= seek_target - tolerance)) {
              return true;
            }
          }
          av_packet_unref(&seek_packet_);
          if ((backward && keyframe) || (!backward && !retry)) {
            break;
          }
        } else {
          av_packet_unref(&seek_packet_);
        }
      }
    }
    if (candidate == earliest || (!backward && retry)) {
      return false;
    }

    retry = true;
    candidate = std::max(earliest, seek_target - step);
    step *= 2;
  }
}

int Demuxer::keyframe_index_count() const {
  std::lock_guard<std::mutex> lock(index_mutex_);
  AVStream* stream = format_context_->streams[video_stream_index_];
  if (stream == nullptr) {
    return 0;
  }

  const int entry_count = avformat_index_get_entries_count(stream);
  int keyframe_count = 0;
  for (int i = 0; i < entry_count; ++i) {
    const AVIndexEntry* entry = avformat_index_get_entry(stream, i);
    if (entry != nullptr && (entry->flags & AVINDEX_KEYFRAME) != 0) {
      keyframe_count++;
    }
  }

  return keyframe_count;
}

int Demuxer::prime_keyframe_index() {
  const int64_t stream_duration = duration();
  if (stream_duration <= AV_TIME_BASE) {
    return keyframe_index_count();
  }

  const int64_t start_time_us = container_start_time();
  const int64_t end_position_us = std::max<int64_t>(0, start_time_us + stream_duration - AV_TIME_BASE);
  const float end_position = static_cast<float>(end_position_us * AV_TIME_TO_SEC);
  const float start_position = static_cast<float>(std::max<int64_t>(0, start_time_us) * AV_TIME_TO_SEC);

  seek(end_position, true);
  seek(start_position, true);
  keyframe_index_primed_ = true;

  return keyframe_index_count();
}

bool Demuxer::has_complete_keyframe_index() const {
  std::lock_guard<std::mutex> lock(index_mutex_);
  AVStream* stream = format_context_->streams[video_stream_index_];
  if (!keyframe_index_primed_ || stream == nullptr || avformat_index_get_entries_count(stream) <= 0) {
    return false;
  }

  const std::string name = format_context_->iformat->name;
  return name.find("matroska") != std::string::npos || name.find("mov") != std::string::npos || name == "avi";
}

bool Demuxer::indexed_keyframe_position(const float position, const bool backward, float* keyframe_position) const {
  if (keyframe_position == nullptr) {
    return false;
  }

  // MPEG-TS/PS style demuxers (discontinuous timestamps, no index of their own) fill the index while seeking with
  // entries that are flagged as keyframes but are merely packets with a timestamp: they cannot place a keyframe.
  if (format_context_->iformat != nullptr && (format_context_->iformat->flags & AVFMT_TS_DISCONT) != 0) {
    return false;
  }

  std::lock_guard<std::mutex> lock(index_mutex_);
  AVStream* stream = format_context_->streams[video_stream_index_];
  if (stream == nullptr || avformat_index_get_entries_count(stream) <= 0) {
    return false;
  }

  const int64_t seek_target = av_rescale_q(static_cast<int64_t>(static_cast<double>(position) * AV_TIME_BASE), AV_TIME_BASE_Q, stream->time_base);
  const int flags = backward ? AVSEEK_FLAG_BACKWARD : 0;
  const AVIndexEntry* entry = avformat_index_get_entry_from_timestamp(stream, seek_target, flags);
  if (entry == nullptr || (entry->flags & AVINDEX_KEYFRAME) == 0 || entry->timestamp == AV_NOPTS_VALUE) {
    return false;
  }

  *keyframe_position = static_cast<float>(av_rescale_q(entry->timestamp, stream->time_base, AV_TIME_BASE_Q) * AV_TIME_TO_SEC);
  return true;
}

float Demuxer::index_presentation_offset_seconds() const {
  if (format_context_ == nullptr || format_context_->iformat == nullptr || format_context_->iformat->name == nullptr || std::strncmp(format_context_->iformat->name, "mov", 3) != 0) {
    return 0.0F;
  }
  const AVStream* stream = format_context_->streams[video_stream_index_];
  const int delay = stream->codecpar != nullptr ? stream->codecpar->video_delay : 0;
  const AVRational fps = guess_frame_rate();
  if (delay <= 0 || fps.num <= 0 || fps.den <= 0) {
    return 0.0F;
  }
  return static_cast<float>(delay * av_q2d(av_inv_q(fps)));
}

bool Demuxer::seek_keyframe_owner(const float key_demuxer_seconds) {
  constexpr float kOwnerSeekBias = 1e-3F;
  return seek(key_demuxer_seconds + kOwnerSeekBias, true);
}

bool Demuxer::seek_keyframe_preroll(const float target_presentation_seconds) {
  if (!index_navigation_supported()) {
    return false;
  }

  constexpr float kReferenceEpsilon = 1e-4F;
  const playback_keyframe::AdjacentKeyframe prior = adjacent_keyframe(-1, target_presentation_seconds + kReferenceEpsilon);
  constexpr float kPrerollBias = 1e-3F;
  if (prior.status == playback_keyframe::AdjacentKeyframeStatus::AtBoundary) {
    // At the first keyframe there is no earlier index entry to preroll from.
    return seek(target_presentation_seconds + kPrerollBias, true);
  }
  if (prior.status != playback_keyframe::AdjacentKeyframeStatus::Ok) {
    return false;
  }

  return seek(prior.demuxer_position_seconds + kPrerollBias, true);
}

bool Demuxer::ensure_keyframe_index_initialized() {
#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(59, 0, 0)
  if (keyframe_index_init_attempted_) {
    return playback_keyframe::libavformat_index_api_available() && playback_keyframe::raw_index_has_keyframes(keyframe_index_snapshot_);
  }

  if (!playback_keyframe::libavformat_index_api_available()) {
    keyframe_index_init_attempted_ = true;
    keyframe_index_snapshot_ = {};
    return false;
  }

  if (!keyframe_navigation_seekable()) {
    keyframe_index_init_attempted_ = true;
    keyframe_index_snapshot_ = {};
    return false;
  }

  if (!ensure_probe_format_context()) {
    return false;
  }

  keyframe_index_init_attempted_ = true;
  // Some demuxers populate their keyframe index only after the first seek.
  const AVStream* stream = probe_format_context_->streams[probe_video_stream_index_];
  const int64_t start = stream->start_time != AV_NOPTS_VALUE ? stream->start_time : 0;
  (void)av_seek_frame(probe_format_context_, probe_video_stream_index_, start, AVSEEK_FLAG_BACKWARD);
  keyframe_index_snapshot_ = playback_keyframe::capture_keyframe_index_snapshot(probe_format_context_, probe_video_stream_index_);
  return playback_keyframe::raw_index_has_keyframes(keyframe_index_snapshot_);
#else
  keyframe_index_init_attempted_ = true;
  keyframe_index_snapshot_ = {};
  return false;
#endif
}

bool Demuxer::index_navigation_supported() {
  return ensure_keyframe_index_initialized();
}

bool Demuxer::probe_context_matches_live() const {
  if (probe_format_context_ == nullptr || format_context_ == nullptr || probe_video_stream_index_ < 0) {
    return false;
  }

  // the live context is read by the demultiplexer thread at the same time
  std::lock_guard<std::mutex> lock(index_mutex_);

  const AVStream* live = format_context_->streams[video_stream_index_];
  const AVStream* probe = probe_format_context_->streams[probe_video_stream_index_];
  if (live == nullptr || probe == nullptr || live->codecpar == nullptr || probe->codecpar == nullptr) {
    return false;
  }

  if (live->codecpar->codec_id != probe->codecpar->codec_id) {
    return false;
  }

  if (live->time_base.num != probe->time_base.num || live->time_base.den != probe->time_base.den) {
    return false;
  }

  const int64_t live_duration = live->duration;
  const int64_t probe_duration = probe->duration;
  if (live_duration != AV_NOPTS_VALUE && probe_duration != AV_NOPTS_VALUE && live_duration != probe_duration) {
    return false;
  }

  const int64_t live_start = live->start_time;
  const int64_t probe_start = probe->start_time;
  if (live_start != AV_NOPTS_VALUE && probe_start != AV_NOPTS_VALUE && live_start != probe_start) {
    return false;
  }

  return true;
}

bool Demuxer::ensure_probe_format_context() {
  if (probe_context_open_ && probe_format_context_ != nullptr && probe_context_matches_live()) {
    return true;
  }

  close_probe_format_context();

  const AVInputFormat* input_format = nullptr;
  if (!demuxer_name_.empty()) {
    input_format = av_find_input_format(demuxer_name_.c_str());
  }

  AVDictionary* probe_options = nullptr;
  if (demuxer_options_copy_ != nullptr) {
    av_dict_copy(&probe_options, demuxer_options_copy_, 0);
  }

  if (avformat_open_input(&probe_format_context_, file_name_.c_str(), const_cast<AVInputFormat*>(input_format), &probe_options) < 0) {
    av_dict_free(&probe_options);
    return false;
  }
  av_dict_free(&probe_options);

  if (avformat_find_stream_info(probe_format_context_, nullptr) < 0) {
    close_probe_format_context();
    return false;
  }

  if (static_cast<unsigned int>(video_stream_index_) >= probe_format_context_->nb_streams) {
    close_probe_format_context();
    return false;
  }
  probe_video_stream_index_ = video_stream_index_;

  probe_context_open_ = probe_context_matches_live();
  if (!probe_context_open_) {
    close_probe_format_context();
  }

  return probe_context_open_;
}

void Demuxer::close_probe_format_context() {
  if (probe_format_context_ != nullptr) {
    avformat_close_input(&probe_format_context_);
  }
  probe_video_stream_index_ = -1;
  probe_context_open_ = false;
}

playback_keyframe::AdjacentKeyframe Demuxer::adjacent_keyframe(const int direction, const float reference_demuxer_seconds) {
  playback_keyframe::AdjacentKeyframe result;

#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(59, 0, 0)
  if (!index_navigation_supported() || direction == 0) {
    return result;
  }

  if (!ensure_probe_format_context()) {
    return result;
  }

  if (!playback_keyframe::prepare_adjacent_keyframe_probe(probe_format_context_, probe_video_stream_index_, keyframe_index_snapshot_, direction, reference_demuxer_seconds)) {
    return result;
  }

  return playback_keyframe::find_adjacent_keyframe(keyframe_index_snapshot_, direction, reference_demuxer_seconds);
#else
  (void)direction;
  (void)reference_demuxer_seconds;
  return result;
#endif
}

std::string Demuxer::format_name() {
  return format_context_->iformat->name;
}

int64_t Demuxer::file_size() {
  return avio_size(format_context_->pb);
}

int64_t Demuxer::bit_rate() {
  // use stream bit rate if available, otherwise use container bit rate
  const int64_t stream_bit_rate = format_context_->streams[video_stream_index_]->codecpar->bit_rate;

  return stream_bit_rate > 0 ? stream_bit_rate : format_context_->bit_rate;
}
