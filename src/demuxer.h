#pragma once
#include <mutex>
#include <string>
#include "keyframe_index.h"
#include "side_aware.h"
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/mastering_display_metadata.h>
}

class Demuxer : public SideAware {
 public:
  explicit Demuxer(const Side& side, const std::string& demuxer_name, const std::string& file_name, AVDictionary* demuxer_options, const AVDictionary* decoder_options);
  ~Demuxer();

  AVCodecParameters* video_codec_parameters();

  int video_stream_index() const;
  bool has_video_stream_packet_side_data(AVPacketSideDataType type) const;
  bool get_content_light_metadata(unsigned* max_cll, unsigned* max_fall) const;
  bool has_dolby_vision_enhancement_layer() const;
  // Dolby Vision profile from the stream's DOVI configuration record, or -1 when there is none.
  int dolby_vision_profile() const;

  AVRational time_base() const;
  int64_t duration() const;
  int64_t video_start_time() const;
  float video_start_time_seconds() const;

  int rotation() const;

  AVRational guess_frame_rate(AVFrame* frame = nullptr) const;
  AVRational sample_aspect_ratio(AVFrame* frame = nullptr) const;

  bool operator()(AVPacket& packet);
  bool seek(float position, bool backward);
  int keyframe_index_count() const;
  int prime_keyframe_index();
  bool indexed_keyframe_position(float position, bool backward, float* keyframe_position) const;
  // Seconds from an index timestamp to the presentation time of that keyframe: MP4/MOV index entries carry decode
  // timestamps, a keyframe being shown video_delay frames later. 0 for containers indexing presentation times.
  float index_presentation_offset_seconds() const;
  // True when the container index is expected to list every keyframe once primed (matroska cues or cluster scan,
  // mov/mp4 sample tables, avi idx1). Other formats only index what was read or bisected so far.
  bool has_complete_keyframe_index() const;
  bool seek_keyframe_owner(const float key_demuxer_seconds);
  bool seek_keyframe_preroll(const float target_presentation_seconds);

  playback_keyframe::AdjacentKeyframe adjacent_keyframe(const int direction, const float reference_demuxer_seconds);
  bool index_navigation_supported();
  bool keyframe_navigation_seekable() const { return keyframe_navigation_seekable_; }

  std::string format_name();
  int64_t file_size();
  int64_t bit_rate();

 private:
  bool ensure_keyframe_index_initialized();
  bool ensure_probe_format_context();
  void close_probe_format_context();
  bool probe_context_matches_live() const;

  int64_t container_start_time() const;
  bool verified_keyframe_seek(float position, bool backward);

  std::string demuxer_name_;
  std::string file_name_;

  AVFormatContext* format_context_{};
  AVPacket seek_packet_{};
  AVFormatContext* probe_format_context_{};
  AVDictionary* demuxer_options_copy_{nullptr};
  int video_stream_index_{};
  // Serializes packet reads and seeks (which may grow or reallocate the stream index) with index queries made
  // from other threads while the demultiplexer keeps running.
  mutable std::mutex index_mutex_;
  bool keyframe_index_primed_{false};
  int64_t duration_{};
  int probe_video_stream_index_{-1};
  bool probe_context_open_{false};
  bool keyframe_navigation_seekable_{false};
  bool keyframe_index_init_attempted_{false};
  playback_keyframe::KeyframeIndexSnapshot keyframe_index_snapshot_{};
};
