#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include "core_types.h"
#include "demuxer.h"
#include "duration_deriver.h"
#include "side_aware.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/mastering_display_metadata.h>
}

class VideoDecoder : public SideAware {
 public:
  explicit VideoDecoder(const Side& side,
                        const std::string& decoder_name,
                        const std::string& hw_accel_spec,
                        const AVCodecParameters* codec_parameters,
                        const unsigned peak_luminance_nits,
                        AVDictionary* hwaccel_options,
                        AVDictionary* decoder_options);
  ~VideoDecoder();

  const AVCodec* codec() const;
  AVCodecContext* codec_context() const;

  // False once an "auto" decoder has reopened in software, and for hardware decoders FFmpeg silently runs in software (see hw_fallback_generation()).
  bool is_hw_accelerated() const;
  std::string hw_accel_name() const;
  // Incremented each time the decoder gave up its hardware device; lets another thread notice that the hardware description it showed is out of date.
  unsigned hw_fallback_generation() const;

  bool send(AVPacket* packet);
  bool receive(AVFrame* frame, Demuxer* demuxer);

  void flush();
  bool swap_dimensions() const;
  unsigned width() const;
  unsigned height() const;
  AVPixelFormat pixel_format() const;
  AVPixelFormat hw_pixel_format() const;
  AVColorRange color_range() const;
  AVColorSpace color_space() const;
  AVColorPrimaries color_primaries() const;
  AVColorTransferCharacteristic color_trc() const;
  AVRational time_base() const;

  AVRational sample_aspect_ratio(const Demuxer* demuxer, const bool reduce = false) const;
  AVRational display_aspect_ratio(const Demuxer* demuxer) const;
  bool is_anamorphic(const Demuxer* demuxer) const;

  int64_t next_pts() const;

  DynamicRange infer_dynamic_range(const std::string& trc_name) const;
  bool has_peak_luminance_override() const;
  unsigned safe_peak_luminance_nits(const DynamicRange dynamic_range) const;

 private:
  int64_t metadata_duration(Demuxer* demuxer, AVFrame* frame);

  static AVPixelFormat get_format_callback(AVCodecContext* context, const AVPixelFormat* offered);
  void buffer_packet_for_reopen(const AVPacket* packet);
  void clear_buffered_packets();
  bool handle_hw_fallback();
  void reopen_in_software();
  int receive_raw(AVFrame* frame);

  const AVCodec* codec_{};
  AVCodecContext* codec_context_{};

  std::string hw_accel_name_;
  AVPixelFormat hw_pixel_format_;

  int64_t first_pts_;
  int64_t previous_pts_;
  int64_t next_pts_;

  bool trust_decoded_pts_;
  bool rewrite_duration_;

  int64_t metadata_duration_;
  DurationDeriver duration_deriver_;

  unsigned peak_luminance_nits_;

  // Hardware decoding fallback. The get_format callback runs on the decoding thread (or a frame thread) and only touches the atomics.
  bool auto_hw_{false};                           // "--hwaccel auto": reopen in software when the hardware cannot decode the stream
  std::atomic<bool> hw_fallback_detected_{false};  // get_format found no usable hardware format for the stream
  std::atomic<bool> hw_format_picked_{false};      // get_format returned the hardware format
  std::atomic<bool> hw_active_{false};
  std::atomic<unsigned> hw_fallback_generation_{0};
  mutable std::mutex hw_accel_name_mutex_;
  bool hw_decision_pending_{false};  // no get_format decision yet: sent packets are kept so that a reopen can replay them
  bool hw_overflowed_{false};        // pending packets exceeded the cap: no reopen possible
  bool hw_fallback_warned_{false};
  bool frame_returned_{false};
  size_t pending_packet_bytes_{0};
  std::vector<AVPacket*> pending_packets_;
  std::deque<AVFrame*> held_frames_;  // frames the replay produced before the caller asked for them

  AVCodecParameters* codec_parameters_{};  // kept to rebuild the context
  AVDictionary* base_decoder_options_{};   // decoder options without the video-compare ones and without the software thread default
};
