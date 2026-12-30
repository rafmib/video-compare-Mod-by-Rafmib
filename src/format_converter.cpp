#include "format_converter.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}
#include "dither.h"
#include "ffmpeg.h"
#include "frame_metadata.h"
#include "row_workers.h"
#include "yuv_rows.h"

static constexpr int FIXED_1_0 = (1 << 16);

static void copy_frame_metadata_key(const AVFrame* src, AVFrame* dst, const char* key) {
  const AVDictionaryEntry* entry = av_dict_get(src->metadata, key, nullptr, 0);
  if (entry != nullptr && entry->value != nullptr && entry->value[0] != '\0') {
    av_dict_set(&dst->metadata, key, entry->value, 0);
  }
}

// Untagged matrix default: SD (height <= 576) -> BT.601, otherwise BT.709. Same rule as the setparams default in VideoFilterer.
inline int get_sws_colorspace(const AVColorSpace color_space, const size_t height) {
  switch (color_space) {
    case AVCOL_SPC_BT709:
      return SWS_CS_ITU709;
    case AVCOL_SPC_FCC:
      return SWS_CS_FCC;
    case AVCOL_SPC_SMPTE170M:
      return SWS_CS_SMPTE170M;
    case AVCOL_SPC_SMPTE240M:
      return SWS_CS_SMPTE240M;
    case AVCOL_SPC_BT2020_CL:
    case AVCOL_SPC_BT2020_NCL:
      return SWS_CS_BT2020;
    default:
      break;
  }

  if (color_space == AVCOL_SPC_UNSPECIFIED) {
    return height <= 576 ? SWS_CS_SMPTE170M : SWS_CS_ITU709;
  }

  return SWS_CS_ITU601;
}

inline int get_sws_range(const AVColorRange color_range) {
  return color_range == AVCOL_RANGE_JPEG ? 1 : 0;
}

// Size swscale writes: the canvas when stretching, the source itself with native 1:1 placement (placed into the canvas afterwards).
static int sws_output_extent(const ConversionFit conversion_fit, const size_t src_extent, const size_t dest_extent) {
  return static_cast<int>(conversion_fit == ConversionFit::Native ? src_extent : dest_extent);
}

FormatConverter::FormatConverter(const size_t src_width,
                                 const size_t src_height,
                                 const size_t dest_width,
                                 const size_t dest_height,
                                 const AVPixelFormat src_pixel_format,
                                 const AVPixelFormat dest_pixel_format,
                                 const AVColorSpace src_color_space,
                                 const AVColorRange src_color_range,
                                 const ConversionFit conversion_fit,
                                 const Side& side,
                                 const int flags,
                                 const bool dither_enabled,
                                 std::shared_ptr<const ToneMapState> tone_state,
                                 const int threads)
    : SideAware(side),
      src_width_{src_width},
      src_height_{src_height},
      src_pixel_format_{src_pixel_format},
      dest_width_{dest_width},
      dest_height_{dest_height},
      dest_pixel_format_{dest_pixel_format},
      conversion_fit_{conversion_fit},
      src_color_space_{src_color_space},
      src_color_range_{src_color_range},
      active_flags_(flags),
      pending_flags_(flags),
      dither_enabled_{dither_enabled},
      tone_state_{std::move(tone_state)},
      threads_requested_{threads} {
  ScopedLogSide scoped_log_side(side);

  ensure_source_fits_canvas();
  init();
}

FormatConverter::~FormatConverter() {
  free();
  av_freep(&native_scratch_);

  native_scratch_linesize_ = 0;
  native_scratch_bytes_ = 0;
}

void FormatConverter::ensure_source_fits_canvas() const {
  if (conversion_fit_ != ConversionFit::Native) {
    return;
  }
  if (src_width_ > dest_width_ || src_height_ > dest_height_) {
    throw std::runtime_error("Filtered frame " + std::to_string(src_width_) + "x" + std::to_string(src_height_) + " does not fit conversion canvas " + std::to_string(dest_width_) + "x" + std::to_string(dest_height_));
  }
}

void FormatConverter::ensure_native_scratch(const int width, const int height) {
  int linesize[4] = {0, 0, 0, 0};

  if (av_image_fill_linesizes(linesize, dest_pixel_format_, width) < 0) {
    throw ffmpeg::Error{"Could not compute native conversion scratch linesize"};
  }

  const int aligned_linesize = (linesize[0] + 63) & ~63;
  const size_t bytes = static_cast<size_t>(aligned_linesize) * static_cast<size_t>(height);

  if (bytes > native_scratch_bytes_) {
    uint8_t* scratch = static_cast<uint8_t*>(av_malloc(bytes));

    if (scratch == nullptr) {
      throw ffmpeg::Error{"Could not allocate native conversion scratch"};
    }

    av_freep(&native_scratch_);

    native_scratch_ = scratch;
    native_scratch_bytes_ = bytes;
  }

  native_scratch_linesize_ = aligned_linesize;
}

int FormatConverter::packed_dest_bytes_per_pixel() const {
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(dest_pixel_format_);
  if (desc == nullptr) {
    throw ffmpeg::Error{"Unknown destination pixel format"};
  }

  const bool packed_rgb = ((desc->flags & AV_PIX_FMT_FLAG_RGB) != 0) && ((desc->flags & AV_PIX_FMT_FLAG_PLANAR) == 0) && ((desc->flags & AV_PIX_FMT_FLAG_BITSTREAM) == 0);
  if (!packed_rgb || av_pix_fmt_count_planes(dest_pixel_format_) != 1) {
    throw ffmpeg::Error{"Destination pixel format is not packed byte RGB"};
  }

  const int bits = av_get_padded_bits_per_pixel(desc);
  if (bits <= 0 || (bits % 8) != 0) {
    throw ffmpeg::Error{"Destination pixel format is not packed byte RGB"};
  }

  return bits / 8;
}

// Threads per converter (swscale slice threads and quantiser / tone row workers). Two converters (left and right) run concurrently next to the decoder
// threads, so each gets half of the logical cores by default; VIDEO_COMPARE_SWS_THREADS overrides it (1 = fully single-threaded, the original path).
// None of this changes the output: every thread count produces the same bytes (tests/run_threading_tests.sh).
static constexpr int MAX_CONVERTER_THREADS = 64;
static constexpr int MIN_ROWS_PER_THREAD = 64;

static int resolve_converter_threads(const int requested) {
  if (requested > 0) {
    return std::min(requested, MAX_CONVERTER_THREADS);
  }
  if (const char* env = std::getenv("VIDEO_COMPARE_SWS_THREADS")) {
    const int value = std::atoi(env);
    if (value > 0) {
      return std::min(value, MAX_CONVERTER_THREADS);
    }
  }
  const int hardware = static_cast<int>(std::thread::hardware_concurrency());
  return std::min(MAX_CONVERTER_THREADS, std::max(2, hardware / 2));
}

static void no_free(void*, uint8_t*) {}

static int max_component_depth(const AVPixelFormat pixel_format) {
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pixel_format);
  if (desc == nullptr) {
    return 0;
  }

  int depth = 0;
  for (int i = 0; i < desc->nb_components; i++) {
    depth = std::max(depth, desc->comp[i].depth);
  }
  return depth;
}

// swscale's YUV -> RGB48 keeps 8-bit-style scaling internally (samples widened to 15 bits by a shift, 8-bit white = 255 << 8 at 16 bits), so its white lands
// below 65535: 65283 for limited range at any depth (255/256), (2^n - 1) << (16 - n) for full range (1023 -> 65472 at 10 bit, 0.1 8-bit code dark; 0.4% for limited).
// Luma and chroma are both scaled by the "contrast" argument of sws_setColorspaceDetails, so a pure gain restores 65535 (checked against a float64
// reference by tests/run_rgb_accuracy_tests.sh: max error 3 codes at 16 bits instead of 255). Only for YUV sources going to RGB48 (8-bit ones too, so that an
// 8-bit and a 10-bit source agree in the 10-bit display mode); an 8-bit source going to RGB24 keeps the unmodified direct swscale path.
static int yuv_to_rgb48_contrast(const AVPixelFormat src_pixel_format, const AVColorRange src_color_range, const int flags) {
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(src_pixel_format);
  if (desc == nullptr || (desc->flags & AV_PIX_FMT_FLAG_RGB) != 0 || desc->nb_components < 3) {
    return FIXED_1_0;
  }

  const int depth = max_component_depth(src_pixel_format);
  // 8-bit input only with the accurate flags: swscale's bilinear fast mode runs a different 8-bit RGB48 path (white 65021 for limited range, exact for full
  // range, so a gain would break it); the 8-bit -> RGB24 conversion never gets here and stays on the plain direct path.
  if (depth < 8 || depth > 16 || (depth == 8 && (flags & SWS_FULL_CHR_H_INT) == 0)) {
    return FIXED_1_0;
  }

  // limited: 65535 / 65280 = 257 / 256; full: 65535 / ((2^n - 1) << (16 - n))
  const double gain = src_color_range == AVCOL_RANGE_JPEG ? 65535.0 / static_cast<double>(65536 - (1 << (16 - depth))) : 257.0 / 256.0;
  return static_cast<int>(std::lround(gain * FIXED_1_0));
}

void FormatConverter::init() {
  // HDR (PQ/HLG) frames with a tone mode other than off: swscale to RGB48 non-linear BT.2020 R'G'B' (matrix + range only),
  // then the shared display transform per pixel, then the blue-noise quantiser (or rounding / 10-bit rounding).
  const HdrTransfer hdr_transfer = hdr_transfer_from_trc(src_color_trc_);
  tone_active_ = false;
  tone_mapper_.reset();
  if (tone_state_ != nullptr && hdr_transfer != HdrTransfer::None && (dest_pixel_format() == AV_PIX_FMT_RGB24 || dest_pixel_format() == AV_PIX_FMT_RGB48LE)) {
    tone_generation_ = tone_state_->generation();
    const ToneSettings settings = tone_state_->get();
    if (settings.mode != ToneMode::Off) {
      tone_mapper_ = std::make_unique<ToneMapper>(settings, hdr_transfer);
      tone_active_ = true;
    }
  }

  // High-bit-depth input going to 8-bit RGB (and any HDR tone-mapped frame): convert to RGB48 first, then quantise ourselves with the blue-noise
  // dither, or with plain rounding when the dither is off (swscale's own RGB48 -> RGB24 truncates, up to 1 code low).
  use_quantiser_ = dest_pixel_format() == AV_PIX_FMT_RGB24 && (tone_active_ || max_component_depth(src_pixel_format()) > 8);
  use_dither_ = dither_enabled_ && use_quantiser_;
  sws_dest_pixel_format_ = (use_quantiser_ || tone_active_) ? AV_PIX_FMT_RGB48LE : dest_pixel_format();

  // Small images are not worth splitting (each thread keeps at least MIN_ROWS_PER_THREAD output rows).
  threads_ = std::max(1, std::min(resolve_converter_threads(threads_requested_), sws_output_extent(conversion_fit_, src_height_, dest_height_) / MIN_ROWS_PER_THREAD));

  if (use_quantiser_) {
    dither_linesize_ = static_cast<int>((dest_width() * 6 + 31) & ~static_cast<size_t>(31));
    dither_buffer_ = static_cast<uint8_t*>(av_malloc(static_cast<size_t>(dither_linesize_) * dest_height() + 64));
    if (dither_buffer_ == nullptr) {
      throw ffmpeg::Error{"Format converter could not allocate the dither buffer"};
    }
  }

  create_sws_context();

  // set colorspace details; an untagged HDR matrix is BT.2020 non-constant luminance (same default as VideoFilterer)
  const AVColorSpace color_space = (hdr_transfer != HdrTransfer::None && src_color_space_ == AVCOL_SPC_UNSPECIFIED) ? AVCOL_SPC_BT2020_NCL : src_color_space_;
  const int sws_color_space = get_sws_colorspace(color_space, src_height());
  const int sws_color_range = get_sws_range(src_color_range_);
  const int* yuv2rgb_coeffs = sws_getCoefficients(sws_color_space);

  const int contrast = sws_dest_pixel_format_ == AV_PIX_FMT_RGB48LE ? yuv_to_rgb48_contrast(src_pixel_format(), src_color_range_, active_flags_) : FIXED_1_0;

  if (worker_contexts_.empty()) {
    sws_setColorspaceDetails(conversion_context_, yuv2rgb_coeffs, sws_color_range, yuv2rgb_coeffs, sws_color_range, 0, contrast, FIXED_1_0);
  }
  for (SwsContext* context : worker_contexts_) {
    sws_setColorspaceDetails(context, yuv2rgb_coeffs, sws_color_range, yuv2rgb_coeffs, sws_color_range, 0, contrast, FIXED_1_0);
  }
}

// With more than one thread, every worker gets its own single-threaded context and converts blocks of rows with the slice API (sws_frame_start,
// sws_receive_slice), as libswscale's own threads do, except that the blocks are handed out one by one: libswscale splits the picture in equal parts, and the
// slowest core then sets the pace. The contexts are made with sws_alloc_context + options + sws_init_context; frame properties stay fixed at init, and
// sws_setColorspaceDetails (matrix, range, contrast gain) applies to them as to a legacy context. Single-threaded, or when that setup is refused, it is the
// plain sws_getContext.
void FormatConverter::create_sws_context() {
  conversion_context_ = nullptr;

  const int sws_dest_w = sws_output_extent(conversion_fit_, src_width_, dest_width_);
  const int sws_dest_h = sws_output_extent(conversion_fit_, src_height_, dest_height_);

  if (threads_ > 1 && av_pix_fmt_count_planes(sws_dest_pixel_format_) == 1) {
    for (int i = 0; i < threads_; i++) {
      SwsContext* context = sws_alloc_context();
      if (context == nullptr) {
        break;
      }
      av_opt_set_int(context, "srcw", static_cast<int64_t>(src_width()), 0);
      av_opt_set_int(context, "srch", static_cast<int64_t>(src_height()), 0);
      av_opt_set_int(context, "src_format", src_pixel_format(), 0);
      av_opt_set_int(context, "dstw", sws_dest_w, 0);
      av_opt_set_int(context, "dsth", sws_dest_h, 0);
      av_opt_set_int(context, "dst_format", sws_dest_pixel_format_, 0);
      av_opt_set_int(context, "sws_flags", active_flags_, 0);
      if (sws_init_context(context, nullptr, nullptr) < 0) {
        sws_freeContext(context);
        break;
      }
      worker_contexts_.push_back(context);
    }
    if (static_cast<int>(worker_contexts_.size()) == threads_) {
      sws_dst_frame_ = av_frame_alloc();
    }
    if (sws_dst_frame_ != nullptr) {
      conversion_context_ = worker_contexts_[0];
    } else {
      free_worker_contexts();
    }
  }

  if (conversion_context_ == nullptr) {
    threads_ = 1;
    conversion_context_ = sws_getContext(
        // Source
        src_width(), src_height(), src_pixel_format(),
        // Destination
        sws_dest_w, sws_dest_h, sws_dest_pixel_format_,
        // Filters
        active_flags_, nullptr, nullptr, nullptr);
  } else {
    sws_dst_frame_->format = sws_dest_pixel_format_;
    sws_dst_frame_->width = sws_dest_w;
    sws_dst_frame_->height = sws_dest_h;
  }

  if (threads_ > 1) {
    if (row_workers_ == nullptr || row_workers_->size() != threads_) {
      row_workers_ = std::make_unique<RowWorkers>(threads_);
    }
  } else {
    row_workers_.reset();
  }
}

void FormatConverter::free_worker_contexts() {
  for (SwsContext* context : worker_contexts_) {
    sws_freeContext(context);
  }
  worker_contexts_.clear();
}

void FormatConverter::free() {
  if (worker_contexts_.empty()) {
    sws_freeContext(conversion_context_);
  }
  free_worker_contexts();
  conversion_context_ = nullptr;
  av_frame_free(&sws_dst_frame_);
  av_freep(&dither_buffer_);
}

int FormatConverter::threads() const {
  return threads_;
}

// Blocks of rows converted by the workers into sws_dst_frame_. False when libswscale refused; the caller then converts the whole picture itself.
bool FormatConverter::scale_blocks(const AVFrame* src, const std::function<void(int, int)>& then) {
  std::atomic<bool> ok{true};
  for (SwsContext* context : worker_contexts_) {
    // takes references to both frames: no copy
    if (sws_frame_start(context, sws_dst_frame_, src) < 0 || sws_send_slice(context, 0, static_cast<unsigned int>(src_height_)) < 0) {
      ok = false;
    }
  }
  if (ok) {
    const int rows = sws_dst_frame_->height;
    row_workers_->run_dynamic_indexed(
        rows,
        [&](const int start_row, const int end_row, const int worker) {
          if (sws_receive_slice(worker_contexts_[worker], static_cast<unsigned int>(start_row), static_cast<unsigned int>(end_row - start_row)) < 0) {
            ok = false;
          } else if (then) {
            then(start_row, end_row);
          }
        },
        (dynamic_block_rows(rows, threads_) + 15) & ~15);
  }
  for (SwsContext* context : worker_contexts_) {
    sws_frame_end(context);
  }
  return ok;
}

void FormatConverter::scale_to_packed(const AVFrame* src, uint8_t* dst_data, const int dst_linesize, const std::function<void(int, int)>& then) {
  if (sws_dst_frame_ != nullptr) {
    // The wrapper carries a non-owning buffer reference (swscale needs one to write into the given planes rather than allocate its own).
    sws_dst_frame_->extended_data = sws_dst_frame_->data;
    sws_dst_frame_->data[0] = dst_data;
    sws_dst_frame_->linesize[0] = dst_linesize;
    sws_dst_frame_->buf[0] = av_buffer_create(dst_data, static_cast<size_t>(dst_linesize) * static_cast<size_t>(sws_dst_frame_->height), no_free, nullptr, 0);
    const bool converted = sws_dst_frame_->buf[0] != nullptr && scale_blocks(src, then);
    av_buffer_unref(&sws_dst_frame_->buf[0]);
    sws_dst_frame_->data[0] = nullptr;
    sws_dst_frame_->linesize[0] = 0;
    if (converted) {
      return;
    }
    // Not expected (same contexts, same properties); a context also works through the legacy call, on one thread.
  }

  uint8_t* data[4] = {dst_data, nullptr, nullptr, nullptr};
  int linesize[4] = {dst_linesize, 0, 0, 0};
  sws_scale(conversion_context_,
            // Source
            src->data, src->linesize, 0, src_height_,
            // Destination
            data, linesize);
  if (then) {
    run_rows(sws_output_extent(conversion_fit_, src_height_, dest_height_), then);
  }
}

void FormatConverter::run_rows(const int rows, const std::function<void(int, int)>& fn) {
  if (row_workers_ != nullptr) {
    row_workers_->run_dynamic(rows, fn, dynamic_block_rows(rows, threads_));
  } else {
    fn(0, rows);
  }
}

void FormatConverter::reinit() {
  free();
  init();
}

size_t FormatConverter::src_width() const {
  return src_width_;
}

size_t FormatConverter::src_height() const {
  return src_height_;
}

AVPixelFormat FormatConverter::src_pixel_format() const {
  return src_pixel_format_;
}

size_t FormatConverter::dest_width() const {
  return dest_width_;
}

size_t FormatConverter::dest_height() const {
  return dest_height_;
}

AVPixelFormat FormatConverter::dest_pixel_format() const {
  return dest_pixel_format_;
}

bool FormatConverter::dither_active() const {
  return use_dither_;
}

bool FormatConverter::tone_map_active() const {
  return tone_active_;
}

void FormatConverter::set_pending_flags(const int flags) {
  pending_flags_.store(flags, std::memory_order_relaxed);
}

// HDR picture that needs no scaling: read, matrix, tone map and quantise it in one pass, about twice as fast as through swscale and a RGB48 picture.
// The chroma is interpolated as swscale does (same bicubic, same sample positions), so a side that does need scaling still looks the same.
bool FormatConverter::can_map_yuv_directly(const AVFrame* src, const int out_width, const int out_height) const {
  static constexpr int ACCURATE_FLAGS = SWS_BICUBIC | SWS_FULL_CHR_H_INT;
  const bool bt2020 = src->colorspace == AVCOL_SPC_BT2020_NCL || src->colorspace == AVCOL_SPC_UNSPECIFIED;  // the matrix init() picks for an untagged HDR side
  return tone_active_ && bt2020 && (active_flags_ & ACCURATE_FLAGS) == ACCURATE_FLAGS && src->width == out_width && src->height == out_height && YuvRowReader::supports(src_pixel_format_);
}

void FormatConverter::operator()(AVFrame* src, AVFrame* dst) {
  bool must_reinit = false;

  if (src_width_ != static_cast<size_t>(src->width)) {
    src_width_ = src->width;
    must_reinit = true;
  }
  if (src_height_ != static_cast<size_t>(src->height)) {
    src_height_ = src->height;
    must_reinit = true;
  }
  if (src_pixel_format_ != src->format) {
    if (src->format == AV_PIX_FMT_NONE) {
      throw ffmpeg::Error{"Format converter got a source frame with invalid pixel format"};
    }

    src_pixel_format_ = static_cast<AVPixelFormat>(src->format);
    must_reinit = true;
  }
  if (src_color_space_ != src->colorspace) {
    src_color_space_ = src->colorspace;
    must_reinit = true;
  }
  if (src_color_range_ != src->color_range) {
    src_color_range_ = src->color_range;
    must_reinit = true;
  }
  if (src_color_trc_ != src->color_trc) {
    src_color_trc_ = src->color_trc;
    must_reinit = true;
  }
  if (tone_state_ != nullptr && hdr_transfer_from_trc(src_color_trc_) != HdrTransfer::None && tone_generation_ != tone_state_->generation()) {
    must_reinit = true;
  }
  const int pending_flags = pending_flags_.load(std::memory_order_relaxed);
  if (pending_flags != active_flags_) {
    active_flags_ = pending_flags;
    must_reinit = true;
  }

  if (must_reinit) {
    ensure_source_fits_canvas();
    reinit();
  }

  FrameMetadata::set_original_dimensions(dst, src->width, src->height);
  copy_frame_metadata_key(src, dst, "content_light_max_cll");
  copy_frame_metadata_key(src, dst, "content_light_max_fall");
  FrameMetadata::set_key(dst, FrameMetadata::make_frame_key(src));

  // Converted image size, and where it goes: the whole canvas when stretching; with native 1:1 placement the source size, centred in the canvas with
  // black padding. out_x_offset: the content does not start on a row boundary, so swscale never writes there directly (interior, possibly unaligned
  // packed-RGB pointer): it goes through the aligned native scratch. Our own row code (tone map, quantiser) writes any position.
  const int out_width = sws_output_extent(conversion_fit_, src_width_, dest_width_);
  const int out_height = sws_output_extent(conversion_fit_, src_height_, dest_height_);
  uint8_t* out = dst->data[0];
  const int out_linesize = dst->linesize[0];
  bool out_x_offset = false;
  bool out_offset = false;

  if (conversion_fit_ == ConversionFit::Native) {
    const ContentRect content = content_rect_in_canvas(conversion_fit_, static_cast<int>(dest_width_), static_cast<int>(dest_height_), out_width, out_height);
    const bool has_padding = (content.x != 0) || (content.y != 0) || (content.width != static_cast<int>(dest_width_)) || (content.height != static_cast<int>(dest_height_));

    if (has_padding && dst->data[0] != nullptr && dst->linesize[0] > 0) {
      const int bpp = packed_dest_bytes_per_pixel();
      const size_t row_bytes = static_cast<size_t>(dest_width_) * bpp;
      const size_t left_bytes = static_cast<size_t>(content.x) * bpp;
      const size_t right_offset = static_cast<size_t>(content.x + content.width) * bpp;

      // clear only the padding (the content rectangle is fully overwritten below)
      for (int y = 0; y < static_cast<int>(dest_height_); ++y) {
        uint8_t* row = dst->data[0] + static_cast<ptrdiff_t>(y) * out_linesize;
        if (y < content.y || y >= content.y + content.height) {
          std::memset(row, 0, row_bytes);
        } else {
          if (left_bytes > 0) {
            std::memset(row, 0, left_bytes);
          }
          if (right_offset < row_bytes) {
            std::memset(row + right_offset, 0, row_bytes - right_offset);
          }
        }
      }

      out = dst->data[0] + static_cast<ptrdiff_t>(content.y) * out_linesize + static_cast<ptrdiff_t>(content.x) * bpp;
      out_x_offset = content.x != 0;
      out_offset = true;
    }
  }

  // swscale straight into the output (packed plane), through the scratch when the content starts mid-row
  const auto scale_to_output = [&]() {
    if (out_x_offset) {
      ensure_native_scratch(out_width, out_height);
      scale_to_packed(src, native_scratch_, native_scratch_linesize_);

      const size_t row_bytes = static_cast<size_t>(out_width) * packed_dest_bytes_per_pixel();
      for (int y = 0; y < out_height; ++y) {
        std::memcpy(out + static_cast<ptrdiff_t>(y) * out_linesize, native_scratch_ + static_cast<ptrdiff_t>(y) * native_scratch_linesize_, row_bytes);
      }
    } else {
      scale_to_packed(src, out, out_linesize);
    }
  };

  if (can_map_yuv_directly(src, out_width, out_height)) {
    const ToneMapper* mapper = tone_mapper_.get();
    const ToneOutput output = dest_pixel_format() != AV_PIX_FMT_RGB24 ? ToneOutput::Rgb48Ten : (use_dither_ ? ToneOutput::Rgb24Dither : ToneOutput::Rgb24Round);
    const ToneMapper::YuvScale scale = ToneMapper::yuv_scale(max_component_depth(src_pixel_format_), src->color_range == AVCOL_RANGE_JPEG);

    run_rows(out_height, [=](const int start_row, const int end_row) {
      YuvRowReader reader(src, true, true);
      std::vector<float> luma(out_width);
      std::vector<float> cb(out_width);
      std::vector<float> cr(out_width);
      for (int y = start_row; y < end_row; y++) {
        reader.read(y, luma.data(), cb.data(), cr.data());
        mapper->map_yuv_row(luma.data(), cb.data(), cr.data(), scale, out + static_cast<ptrdiff_t>(y) * out_linesize, out_width, y, output);
      }
    });
  } else if (tone_active_) {
    // RGB24: swscale into the RGB48 work buffer, then map + quantise into dst. RGB48 (10-bit mode): swscale into dst, map in place.
    // (native placement mid-row in RGB48: swscale into the aligned scratch, then map from it into the canvas)
    const bool to_rgb24 = dest_pixel_format() == AV_PIX_FMT_RGB24;
    if (!to_rgb24 && out_x_offset) {
      ensure_native_scratch(out_width, out_height);
    }
    uint8_t* rgb48 = to_rgb24 ? dither_buffer_ : (out_x_offset ? native_scratch_ : out);
    const int rgb48_stride = to_rgb24 ? dither_linesize_ : (out_x_offset ? native_scratch_linesize_ : out_linesize);

    const ToneMapper* mapper = tone_mapper_.get();
    const ToneOutput output = !to_rgb24 ? ToneOutput::Rgb48Ten : (use_dither_ ? ToneOutput::Rgb24Dither : ToneOutput::Rgb24Round);
    const size_t out_stride = static_cast<size_t>(out_linesize);
    const size_t in_stride = static_cast<size_t>(rgb48_stride);
    const int width = out_width;

    scale_to_packed(src, rgb48, rgb48_stride, [=](const int start_row, const int end_row) { mapper->map_rows(rgb48, in_stride, out, out_stride, width, start_row, end_row, output); });
  } else if (use_quantiser_) {
    // RGB48 source of the same size (the SDR normalisation output): quantise straight from the frame, no swscale copy.
    const bool direct = src_pixel_format_ == AV_PIX_FMT_RGB48LE && static_cast<int>(src_width_) == out_width && static_cast<int>(src_height_) == out_height;
    const uint8_t* rgb48 = direct ? src->data[0] : dither_buffer_;
    const size_t rgb48_stride = static_cast<size_t>(direct ? src->linesize[0] : dither_linesize_);

    uint8_t* rgb24 = out;
    const size_t rgb24_stride = static_cast<size_t>(out_linesize);
    const int width = out_width;
    const bool dither = use_dither_;

    const auto quantise = [=](const int start_row, const int end_row) {
      if (dither) {
        dither::quantize_rgb48_to_rgb24_rows(rgb48, rgb48_stride, rgb24, rgb24_stride, width, start_row, end_row);
      } else {
        dither::round_rgb48_to_rgb24_rows(rgb48, rgb48_stride, rgb24, rgb24_stride, width, start_row, end_row);
      }
    };
    if (direct) {
      run_rows(out_height, quantise);
    } else {
      scale_to_packed(src, dither_buffer_, dither_linesize_, quantise);
    }
  } else if (sws_dst_frame_ != nullptr || out_offset) {
    scale_to_output();
  } else {
    sws_scale(conversion_context_,
              // Source
              src->data, src->linesize, 0, src_height_,
              // Destination
              dst->data, dst->linesize);
  }

  dst->format = dest_pixel_format();
  dst->width = dest_width();
  dst->height = dest_height();
}
