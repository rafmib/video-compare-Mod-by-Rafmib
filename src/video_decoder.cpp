#include "video_decoder.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include "decoded_pts.h"
#include "ffmpeg.h"
#include "hw_accel_auto.h"
#include "string_utils.h"

constexpr int DEFAULT_MAX_DECODER_THREADS = 8;

// While an "auto" hardware decoder waits for its first pixel format decision, the packets sent are kept so that they can be replayed into a software decoder.
// The decision normally comes with the first packet that has picture data; the caps only guard a stream that never gets there.
constexpr size_t MAX_PENDING_PACKETS = 256;
constexpr size_t MAX_PENDING_PACKET_BYTES = 256U * 1024U * 1024U;

constexpr unsigned DEFAULT_SDR_NITS = 100;
constexpr unsigned DEFAULT_HDR_NITS = 500;

bool is_one_or_true(const char* str) {
  return strcmp(str, "1") == 0 || strcmp(str, "true") == 0 || strcmp(str, "t") == 0;
}

bool get_and_remove_bool_avdict_option(AVDictionary*& options, const char* key) {
  auto entry = av_dict_get(options, key, nullptr, 0);

  if (entry != nullptr) {
    auto value = is_one_or_true(entry->value);
    av_dict_set(&options, key, nullptr, 0);

    return value;
  }

  return false;
}

DynamicRange dynamic_range_from_trc_name(const std::string& trc_name) {
  if (trc_name == "smpte2084") {
    return DynamicRange::PQ_HDR;
  } else if (trc_name == "arib-std-b67") {
    return DynamicRange::HLG_HDR;
  }
  return DynamicRange::SDR;
}

DynamicRange dynamic_range_from_av_enum(const AVColorTransferCharacteristic color_trc) {
  switch (color_trc) {
    case AVCOL_TRC_SMPTE2084:
      return DynamicRange::PQ_HDR;
    case AVCOL_TRC_ARIB_STD_B67:
      return DynamicRange::HLG_HDR;
    default:
      return DynamicRange::SDR;
  }
}

namespace {

// Creates the device of one hwaccel type for this codec. Returns null and sets reason when the type is not compiled in, the codec has no device-context
// configuration for it, or the device cannot be created.
AVBufferRef* try_create_hw_device(const AVCodec* codec, const char* type_name, const char* device, AVDictionary* hwaccel_options, AVPixelFormat& hw_pixel_format, std::string& reason) {
  const AVHWDeviceType type = av_hwdevice_find_type_by_name(type_name);

  if (type == AV_HWDEVICE_TYPE_NONE) {
    reason = "not available in this FFmpeg build";
    return nullptr;
  }

  AVPixelFormat pixel_format = AV_PIX_FMT_NONE;
  for (int i = 0;; i++) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);

    if (!config) {
      reason = string_sprintf("decoder %s does not support it", codec->name);
      return nullptr;
    }

    if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == type) {
      pixel_format = config->pix_fmt;
      break;
    }
  }

  AVBufferRef* hw_device_ctx = nullptr;
  if (av_hwdevice_ctx_create(&hw_device_ctx, type, device, hwaccel_options, 0) < 0) {
    reason = "could not create the device";
    return nullptr;
  }

  hw_pixel_format = pixel_format;
  return hw_device_ctx;
}

// libavcodec decodes on one thread unless asked otherwise (the ffmpeg CLI asks for "auto", an API user gets 1): a 4K 10-bit HEVC stream then tops out at
// 10-15 fps and caps the whole pipeline. Default for software decoders: frame + slice threads, at most half of the logical cores per decoder (two decoders run
// next to each other) and 8 (more only adds frame latency). An explicit "threads" option or VIDEO_COMPARE_DECODER_THREADS wins.
void apply_default_decoder_threads(AVDictionary*& decoder_options) {
  if (av_dict_get(decoder_options, "threads", nullptr, 0) == nullptr) {
    const int hardware = static_cast<int>(std::thread::hardware_concurrency());
    av_dict_set_int(&decoder_options, "threads", std::max(2, std::min(DEFAULT_MAX_DECODER_THREADS, hardware / 2)), 0);
  }
}

}  // namespace

VideoDecoder::VideoDecoder(const Side& side,
                           const std::string& decoder_name,
                           const std::string& hw_accel_spec,
                           const AVCodecParameters* codec_parameters,
                           const unsigned peak_luminance_nits,
                           AVDictionary* hwaccel_options,
                           AVDictionary* decoder_options)
    : SideAware(side),
      hw_pixel_format_(AV_PIX_FMT_NONE),
      first_pts_(AV_NOPTS_VALUE),
      previous_pts_(AV_NOPTS_VALUE),
      next_pts_(AV_NOPTS_VALUE),
      trust_decoded_pts_(false),
      rewrite_duration_(false),
      metadata_duration_(0),
      duration_deriver_(),
      peak_luminance_nits_(peak_luminance_nits) {
  ScopedLogSide scoped_log_side(side);

  if (decoder_name.empty()) {
    codec_ = avcodec_find_decoder(codec_parameters->codec_id);
  } else {
    codec_ = avcodec_find_decoder_by_name(decoder_name.c_str());
  }

  if (codec_ == nullptr) {
    throw ffmpeg::Error{"Unsupported video codec"};
  }
  codec_context_ = avcodec_alloc_context3(codec_);
  if (codec_context_ == nullptr) {
    throw ffmpeg::Error{"Couldn't allocate video codec context"};
  }
  ffmpeg::check(avcodec_parameters_to_context(codec_context_, codec_parameters));

  // kept for rebuilding the context when "auto" hardware decoding turns out not to work for this stream
  codec_parameters_ = avcodec_parameters_alloc();
  if (codec_parameters_ == nullptr) {
    throw ffmpeg::Error{"Couldn't allocate video codec parameters"};
  }
  ffmpeg::check(avcodec_parameters_copy(codec_parameters_, codec_parameters));

  // optionally set up hardware acceleration
  if (!hw_accel_spec.empty()) {
    const char* device = nullptr;
    std::string device_name;

    const size_t colon_pos = hw_accel_spec.find(":");

    if (colon_pos == std::string::npos) {
      hw_accel_name_ = hw_accel_spec;
    } else {
      hw_accel_name_ = hw_accel_spec.substr(0, colon_pos);
      device_name = hw_accel_spec.substr(colon_pos + 1);

      if (!device_name.empty()) {
        device = device_name.c_str();
      }
    }

    auto_hw_ = is_auto_hw_accel_name(hw_accel_name_);
    if (auto_hw_) {
      // "auto": the first candidate of the platform that works for this codec wins; none working means plain software decoding. A device part
      // ("auto:<device>") is ignored: a device name only makes sense for one decoder type.
      hw_accel_name_.clear();
      std::string last_failure = "no hardware decoder is available on this platform";

      for (const char* candidate : auto_hw_accel_candidates()) {
        std::string reason;
        AVBufferRef* hw_device_ctx = try_create_hw_device(codec_, candidate, nullptr, hwaccel_options, hw_pixel_format_, reason);

        if (hw_device_ctx != nullptr) {
          hw_accel_name_ = candidate;
          codec_context_->hw_device_ctx = hw_device_ctx;
          break;
        }

        hw_pixel_format_ = AV_PIX_FMT_NONE;
        last_failure = string_sprintf("%s: %s", candidate, reason.c_str());
      }

      if (codec_context_->hw_device_ctx != nullptr) {
        log_info(string_sprintf("Hardware decoding (auto): using %s for %s", hw_accel_name_.c_str(), codec_->name));
        ffmpeg::check_dict_is_empty(hwaccel_options, string_sprintf("HW acceleration %s", hw_accel_name_.c_str()));
      } else {
        log_info(string_sprintf("Hardware decoding (auto): no usable hardware decoder for %s, decoding in software (%s)", codec_->name, last_failure.c_str()));
      }
    } else {
      const AVHWDeviceType hw_accel_type = av_hwdevice_find_type_by_name(hw_accel_name_.c_str());

      if (hw_accel_type == AV_HWDEVICE_TYPE_NONE) {
        throw ffmpeg::Error{"Could not find HW acceleration: " + hw_accel_name_};
      }

      for (int i = 0;; i++) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(codec_, i);

        if (!config) {
          throw ffmpeg::Error{string_sprintf("Decoder %s does not support HW device %s", codec_->name, hw_accel_name_.c_str())};
        }

        if (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX && config->device_type == hw_accel_type) {
          hw_pixel_format_ = config->pix_fmt;
          break;
        }
      }

      AVBufferRef* hw_device_ctx;

      if (av_hwdevice_ctx_create(&hw_device_ctx, hw_accel_type, device, hwaccel_options, 0) < 0) {
        throw ffmpeg::Error{"Failed to create a HW device context for " + hw_accel_name_};
      }

      ffmpeg::check_dict_is_empty(hwaccel_options, string_sprintf("HW acceleration %s", hw_accel_name_.c_str()));

      codec_context_->hw_device_ctx = hw_device_ctx;
    }
  }

  if (codec_context_->hw_device_ctx != nullptr) {
    // FFmpeg falls back to a software pixel format, silently and on one thread, when the hardware cannot decode the stream (profile, bit depth or chroma
    // format it does not support). Choosing the format ourselves tells us when that happens.
    hw_active_.store(true);
    codec_context_->opaque = this;
    codec_context_->get_format = &VideoDecoder::get_format_callback;
    hw_decision_pending_ = auto_hw_;
  }

  // parse and remove any video-compare specific decoder options
  trust_decoded_pts_ = get_and_remove_bool_avdict_option(decoder_options, "trust_dec_pts");
  rewrite_duration_ = get_and_remove_bool_avdict_option(decoder_options, "rewrite_duration");

  if (trust_decoded_pts_) {
    log_info("Trusting decoded PTS; extrapolation logic disabled.");
  }
  if (rewrite_duration_) {
    log_info("Rewriting frame duration from inferred timing layers (history -> PTS delta -> metadata).");
  }

  if (const char* threads_env = std::getenv("VIDEO_COMPARE_DECODER_THREADS")) {
    if (av_dict_get(decoder_options, "threads", nullptr, 0) == nullptr) {
      av_dict_set(&decoder_options, "threads", threads_env, 0);
    }
  }
  if (const char* thread_type_env = std::getenv("VIDEO_COMPARE_DECODER_THREAD_TYPE")) {
    if (av_dict_get(decoder_options, "thread_type", nullptr, 0) == nullptr) {
      av_dict_set(&decoder_options, "thread_type", thread_type_env, 0);
    }
  }

  // what a software reopen starts from (the video-compare options are already parsed; trust_decoded_pts_ and rewrite_duration_ stay)
  ffmpeg::check(av_dict_copy(&base_decoder_options_, decoder_options, 0));

  // hardware decoders are left alone: the hardware does the work, and libavcodec's frame threading does not apply to them
  if (codec_context_->hw_device_ctx == nullptr) {
    apply_default_decoder_threads(decoder_options);
  }

  // open codec and check all options were consumed
  ffmpeg::check(avcodec_open2(codec_context_, codec_, &decoder_options));
  ffmpeg::check_dict_is_empty(decoder_options, string_sprintf("Decoder %s", codec_->name));
}

VideoDecoder::~VideoDecoder() {
  clear_buffered_packets();
  for (AVFrame* held : held_frames_) {
    av_frame_free(&held);
  }
  avcodec_free_context(&codec_context_);
  avcodec_parameters_free(&codec_parameters_);
  av_dict_free(&base_decoder_options_);
}

AVPixelFormat VideoDecoder::get_format_callback(AVCodecContext* context, const AVPixelFormat* offered) {
  auto* decoder = static_cast<VideoDecoder*>(context->opaque);
  const DecoderPixelFormatChoice choice = choose_decoder_pixel_format(offered, decoder->hw_pixel_format_);

  // libavcodec calls this again with the hardware format removed when initialising the hwaccel for it fails, so both "not offered" and "init failed" end here
  if (choice.hw_offered) {
    decoder->hw_format_picked_.store(true);
  } else {
    decoder->hw_fallback_detected_.store(true);
  }

  return choice.format;
}

void VideoDecoder::buffer_packet_for_reopen(const AVPacket* packet) {
  if (hw_overflowed_) {
    return;
  }

  if (pending_packets_.size() >= MAX_PENDING_PACKETS || pending_packet_bytes_ + static_cast<size_t>(packet->size) > MAX_PENDING_PACKET_BYTES) {
    hw_overflowed_ = true;
    clear_buffered_packets();
    return;
  }

  AVPacket* copy = av_packet_alloc();
  if (copy == nullptr || av_packet_ref(copy, packet) < 0) {
    av_packet_free(&copy);
    hw_overflowed_ = true;
    clear_buffered_packets();
    return;
  }

  pending_packet_bytes_ += static_cast<size_t>(copy->size);
  pending_packets_.push_back(copy);
}

void VideoDecoder::clear_buffered_packets() {
  for (AVPacket* pending : pending_packets_) {
    av_packet_free(&pending);
  }
  pending_packets_.clear();
  pending_packet_bytes_ = 0;
}

// Called when get_format found that the hardware cannot decode the stream. Returns true when the decoder was reopened in software.
bool VideoDecoder::handle_hw_fallback() {
  if (!hw_fallback_detected_.exchange(false)) {
    return false;
  }

  if (auto_hw_ && hw_decision_pending_ && !hw_overflowed_ && !frame_returned_) {
    reopen_in_software();
    return true;
  }

  if (!hw_fallback_warned_) {
    ScopedLogSide scoped_log_side(get_side());
    hw_fallback_warned_ = true;
    const char* pixel_format_name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(codec_parameters_->format));
    log_warning(string_sprintf("%s%s cannot decode this %s stream (%s); FFmpeg decodes it in software on one thread", auto_hw_ ? "Hardware decoding (auto): " : "", hw_accel_name().c_str(), codec_->name,
                               pixel_format_name != nullptr ? pixel_format_name : "unknown pixel format"));
  }
  return false;
}

// "auto" hardware decoding picked a device, but the hardware cannot decode this stream: rebuild the decoder as a plain software one (with its thread default)
// and replay the packets sent so far. Nothing was returned to the caller yet, so no frame is lost or duplicated.
void VideoDecoder::reopen_in_software() {
  ScopedLogSide scoped_log_side(get_side());

  AVCodecContext* fresh = avcodec_alloc_context3(codec_);
  if (fresh == nullptr) {
    throw ffmpeg::Error{"Couldn't allocate video codec context"};
  }
  ffmpeg::check(avcodec_parameters_to_context(fresh, codec_parameters_));
  fresh->skip_frame = codec_context_->skip_frame;  // callers adjust this after construction (auto-sync pre-roll)

  AVDictionary* options = nullptr;
  ffmpeg::check(av_dict_copy(&options, base_decoder_options_, 0));
  apply_default_decoder_threads(options);
  ffmpeg::check(avcodec_open2(fresh, codec_, &options));
  ffmpeg::check_dict_is_empty(options, string_sprintf("Decoder %s", codec_->name));

  const std::string hw_name = hw_accel_name();
  AVCodecContext* old_context = codec_context_;
  codec_context_ = fresh;
  avcodec_free_context(&old_context);

  hw_pixel_format_ = AV_PIX_FMT_NONE;
  hw_active_.store(false);
  {
    std::lock_guard<std::mutex> lock(hw_accel_name_mutex_);
    hw_accel_name_.clear();
  }
  hw_decision_pending_ = false;
  hw_fallback_generation_.fetch_add(1);

  const char* pixel_format_name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(codec_parameters_->format));
  log_info(string_sprintf("Hardware decoding (auto): %s cannot decode this %s stream (%s), reopened in software", hw_name.c_str(), codec_->name, pixel_format_name != nullptr ? pixel_format_name : "unknown pixel format"));

  // replay; a threaded software decoder may refuse a packet until a frame is taken out, those frames wait in held_frames_
  std::vector<AVPacket*> replay;
  replay.swap(pending_packets_);
  pending_packet_bytes_ = 0;
  for (AVPacket* pending : replay) {
    while (true) {
      const int ret = avcodec_send_packet(codec_context_, pending);
      if (ret != AVERROR(EAGAIN)) {
        if (ret != 0) {
          for (AVPacket*& rest : replay) {
            av_packet_free(&rest);
          }
        }
        ffmpeg::check(ret);
        break;
      }

      AVFrame* held = av_frame_alloc();
      const int received = held != nullptr ? avcodec_receive_frame(codec_context_, held) : AVERROR(ENOMEM);
      if (received < 0) {
        av_frame_free(&held);
        for (AVPacket*& rest : replay) {
          av_packet_free(&rest);
        }
        ffmpeg::check(received != AVERROR(EAGAIN) ? received : AVERROR_BUG);
      }
      held_frames_.push_back(held);
    }
    av_packet_free(&pending);
  }
}

int VideoDecoder::receive_raw(AVFrame* frame) {
  if (!held_frames_.empty()) {
    AVFrame* held = held_frames_.front();
    held_frames_.pop_front();
    av_frame_move_ref(frame, held);
    av_frame_free(&held);
    return 0;
  }

  return avcodec_receive_frame(codec_context_, frame);
}

int64_t VideoDecoder::metadata_duration(Demuxer* demuxer, AVFrame* frame) {
  if (metadata_duration_ > 0) {
    return metadata_duration_;
  }

  const AVRational guessed_frame_rate = demuxer->guess_frame_rate(frame);
  if (guessed_frame_rate.num > 0 && guessed_frame_rate.den > 0) {
    const int64_t guessed_duration = av_rescale_q(1, av_inv_q(guessed_frame_rate), demuxer->time_base());
    if (guessed_duration > 0) {
      metadata_duration_ = guessed_duration;
    }
  }

  return metadata_duration_;
}

const AVCodec* VideoDecoder::codec() const {
  return codec_;
}

AVCodecContext* VideoDecoder::codec_context() const {
  return codec_context_;
}

bool VideoDecoder::is_hw_accelerated() const {
  return hw_active_.load();
}

std::string VideoDecoder::hw_accel_name() const {
  std::lock_guard<std::mutex> lock(hw_accel_name_mutex_);
  return hw_accel_name_;
}

unsigned VideoDecoder::hw_fallback_generation() const {
  return hw_fallback_generation_.load();
}

bool VideoDecoder::send(AVPacket* packet) {
  auto ret = avcodec_send_packet(codec_context_, packet);

  // until get_format has chosen, keep what was sent: the hardware may turn out unable to decode this stream
  if (hw_decision_pending_ && ret == 0 && packet != nullptr) {
    buffer_packet_for_reopen(packet);
  }

  if (hw_fallback_detected_.load() && handle_hw_fallback()) {
    // the new decoder has the buffered packets, this one included when it was accepted; one that failed gets another try
    if (ret != 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
      ret = avcodec_send_packet(codec_context_, packet);
    }
  } else if (hw_decision_pending_ && hw_format_picked_.load()) {
    // the hardware format was chosen and its init did not fail: no reopen will be needed
    hw_decision_pending_ = false;
    clear_buffered_packets();
  }

  if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
    return false;
  }
  ffmpeg::check(ret);
  return true;
}

bool VideoDecoder::receive(AVFrame* frame, Demuxer* demuxer) {
  auto ret = receive_raw(frame);
  if (hw_fallback_detected_.load() && handle_hw_fallback()) {
    ret = receive_raw(frame);
  }
  if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
    return false;
  }
  ffmpeg::check(ret);
  frame_returned_ = true;

#if defined(AV_FRAME_FLAG_KEY)
  const bool is_key = (frame->flags & AV_FRAME_FLAG_KEY) != 0;
#else
  const bool is_key = frame->key_frame != 0;
#endif

  const bool use_avframe_state = trust_decoded_pts_ || next_pts_ == AV_NOPTS_VALUE || is_key || frame->pts == first_pts_;
  const int64_t avframe_pts = frame->pts != AV_NOPTS_VALUE ? frame->pts : (frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : 0);

  // use an increasing timestamp via pkt_duration between keyframes unless the decoded one only differs by rounding; otherwise, fall back to the best effort timestamp when PTS is not available
  frame->pts = decoded_pts::resolve(use_avframe_state, avframe_pts, next_pts_, ffmpeg::frame_duration(frame));

  if (rewrite_duration_) {
    const auto derive_input = DurationDeriver::Input{ffmpeg::frame_duration(frame), metadata_duration(demuxer, frame), avframe_pts, previous_pts_, previous_pts_ != AV_NOPTS_VALUE};
    const auto derive_result = duration_deriver_.derive(derive_input);
    ffmpeg::frame_duration(frame) = derive_result.resolved_duration;

    if (!derive_result.has_previous_source) {
      log_info(string_sprintf("rewrite_duration source=%s resolved=%lld pts_delta=%lld predicted=%lld metadata=%lld", DurationDeriver::source_name(derive_result.source), static_cast<long long>(derive_result.resolved_duration),
                              static_cast<long long>(derive_result.pts_delta), static_cast<long long>(derive_result.predicted_duration), static_cast<long long>(derive_result.metadata_duration)));
    }

    // Keep logging focused on degraded transitions and suppress noisy
    // prediction<->pts_delta flips, which can happen even when duration is stable.
    const bool fallback_source = derive_result.source == DurationDeriver::Source::Metadata || derive_result.source == DurationDeriver::Source::Fallback;
    if (derive_result.source_changed && derive_result.has_previous_source && fallback_source) {
      log_info(string_sprintf("rewrite_duration source transition: %s -> %s (resolved=%lld)", DurationDeriver::source_name(derive_result.previous_source), DurationDeriver::source_name(derive_result.source),
                              static_cast<long long>(derive_result.resolved_duration)));
    }
  } else if (ffmpeg::frame_duration(frame) == 0) {
    // ensure pkt_duration is always some sensible value
    ffmpeg::frame_duration(frame) = av_rescale_q(1, av_inv_q(demuxer->guess_frame_rate(frame)), demuxer->time_base());

    if (!use_avframe_state && previous_pts_ != AV_NOPTS_VALUE) {
      const int64_t avframe_delta_pts = avframe_pts - previous_pts_;

      // can avframe_delta_pts be relied on?
      if (std::abs(ffmpeg::frame_duration(frame) - avframe_delta_pts) <= (ffmpeg::frame_duration(frame) * 20 / 100)) {
        // use the delta between the current and previous PTS instead to reduce accumulated error
        ffmpeg::frame_duration(frame) = avframe_delta_pts;
      }
    }
  }

  first_pts_ = first_pts_ == AV_NOPTS_VALUE ? avframe_pts : first_pts_;
  previous_pts_ = avframe_pts;
  next_pts_ = frame->pts + ffmpeg::frame_duration(frame);

  return true;
}

void VideoDecoder::flush() {
  avcodec_flush_buffers(codec_context_);
  clear_buffered_packets();
  for (AVFrame* held : held_frames_) {
    av_frame_free(&held);
  }
  held_frames_.clear();
  duration_deriver_.reset();
  first_pts_ = AV_NOPTS_VALUE;
  previous_pts_ = AV_NOPTS_VALUE;
  next_pts_ = AV_NOPTS_VALUE;
}

unsigned VideoDecoder::width() const {
  return codec_context_->width;
}

unsigned VideoDecoder::height() const {
  return codec_context_->height;
}

AVPixelFormat VideoDecoder::pixel_format() const {
  return codec_context_->pix_fmt;
}

AVPixelFormat VideoDecoder::hw_pixel_format() const {
  return hw_pixel_format_;
}

AVColorRange VideoDecoder::color_range() const {
  return codec_context_->color_range;
}

AVColorSpace VideoDecoder::color_space() const {
  return codec_context_->colorspace;
}

AVColorPrimaries VideoDecoder::color_primaries() const {
  return codec_context_->color_primaries;
}

AVColorTransferCharacteristic VideoDecoder::color_trc() const {
  return codec_context_->color_trc;
}

AVRational VideoDecoder::time_base() const {
  return codec_context_->time_base;
}

AVRational VideoDecoder::sample_aspect_ratio(const Demuxer* demuxer, const bool reduce) const {
  AVRational sar = codec_context_->sample_aspect_ratio;

  if ((sar.num <= 0 || sar.den <= 0) && demuxer != nullptr) {
    sar = demuxer->sample_aspect_ratio();
  }

  if (reduce) {
    av_reduce(&sar.num, &sar.den, sar.num, sar.den, MAX_AVRATIONAL_REDUCE);
  }

  return sar;
}

AVRational VideoDecoder::display_aspect_ratio(const Demuxer* demuxer) const {
  const AVRational sar = sample_aspect_ratio(demuxer);

  AVRational dar;
  av_reduce(&dar.num, &dar.den, width() * static_cast<int64_t>(sar.num), height() * static_cast<int64_t>(sar.den), MAX_AVRATIONAL_REDUCE);

  return dar;
}

bool VideoDecoder::is_anamorphic(const Demuxer* demuxer) const {
  const AVRational sar = sample_aspect_ratio(demuxer);

  return sar.num && (sar.num != sar.den);
}

int64_t VideoDecoder::next_pts() const {
  return next_pts_;
}

DynamicRange VideoDecoder::infer_dynamic_range(const std::string& trc_name) const {
  if (!trc_name.empty()) {
    return dynamic_range_from_trc_name(trc_name);
  }
  return dynamic_range_from_av_enum(color_trc());
}

bool VideoDecoder::has_peak_luminance_override() const {
  return peak_luminance_nits_ != UNSET_PEAK_LUMINANCE;
}

unsigned VideoDecoder::safe_peak_luminance_nits(const DynamicRange dynamic_range) const {
  if (peak_luminance_nits_ != UNSET_PEAK_LUMINANCE) {
    return peak_luminance_nits_;
  } else {
    // resolve default peak luminance
    return (dynamic_range == DynamicRange::SDR) ? DEFAULT_SDR_NITS : DEFAULT_HDR_NITS;
  }
}
