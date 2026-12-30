#pragma once
#include <functional>
#include <memory>
#include <vector>
#include <atomic>
#include "conversion_geometry.h"
#include "side_aware.h"
#include "tone_map.h"
extern "C" {
#include "libavformat/avformat.h"
#include "libswscale/swscale.h"
}

class RowWorkers;

class FormatConverter : public SideAware {
 public:
  FormatConverter(const size_t src_width,
                  const size_t src_height,
                  const size_t dest_width,
                  const size_t dest_height,
                  const AVPixelFormat src_pixel_format,
                  const AVPixelFormat dest_pixel_format,
                  const AVColorSpace src_color_space,
                  const AVColorRange src_color_range,
                  const ConversionFit conversion_fit = ConversionFit::Stretch,
                  const Side& side = NONE,
                  const int flags = SWS_FAST_BILINEAR,
                  const bool dither_enabled = true,
                  std::shared_ptr<const ToneMapState> tone_state = nullptr,
                  const int threads = 0);
  ~FormatConverter();

  void init();
  void free();
  void reinit();

  size_t src_width() const;
  size_t src_height() const;
  AVPixelFormat src_pixel_format() const;
  size_t dest_width() const;
  size_t dest_height() const;
  AVPixelFormat dest_pixel_format() const;

  void set_pending_flags(const int flags);

  // True when high-bit-depth input is quantised to RGB24 through the static blue-noise dither (false with --no-dither: plain rounding).
  bool dither_active() const;

  // True when the last frame went through the shared HDR -> SDR display transform (PQ/HLG source, tone mode not off).
  bool tone_map_active() const;

  // Worker threads used by this converter (swscale slice threads and the quantiser / tone row pool); 1 = the original single-threaded path.
  int threads() const;

  void operator()(AVFrame* src, AVFrame* dst);

 private:
  // Converts src into one packed plane (dst_data / dst_linesize, dest_height() rows) and calls then(start_row, end_row), when given, on every block of rows
  // once it is converted. With more than one thread the workers take blocks in turn, each with its own swscale context, and run both steps on the same
  // block while it is still in their cache.
  void scale_to_packed(const AVFrame* src, uint8_t* dst_data, int dst_linesize, const std::function<void(int, int)>& then = nullptr);
  // Runs fn(start_row, end_row) over [0, rows) on this converter's own row pool (inline when single-threaded).
  void run_rows(int rows, const std::function<void(int, int)>& fn);
  void create_sws_context();
  void free_worker_contexts();
  bool can_map_yuv_directly(const AVFrame* src, int out_width, int out_height) const;
  bool scale_blocks(const AVFrame* src, const std::function<void(int, int)>& then);
  void ensure_source_fits_canvas() const;
  int packed_dest_bytes_per_pixel() const;
  void ensure_native_scratch(const int width, const int height);

  size_t src_width_;
  size_t src_height_;
  AVPixelFormat src_pixel_format_;

  const size_t dest_width_;
  const size_t dest_height_;
  const AVPixelFormat dest_pixel_format_;
  const ConversionFit conversion_fit_;

  AVColorSpace src_color_space_;
  AVColorRange src_color_range_;
  AVColorTransferCharacteristic src_color_trc_{AVCOL_TRC_UNSPECIFIED};

  int active_flags_;
  std::atomic<int> pending_flags_;

  const bool dither_enabled_;
  bool use_quantiser_{false};  // RGB48 -> RGB24 through our own quantiser (dither when enabled, rounding otherwise)
  bool use_dither_{false};
  AVPixelFormat sws_dest_pixel_format_{AV_PIX_FMT_NONE};
  uint8_t* dither_buffer_{};
  int dither_linesize_{0};

  // Shared tone state (same instance on every side) and the tables built from its last generation.
  std::shared_ptr<const ToneMapState> tone_state_;
  uint64_t tone_generation_{0};
  std::unique_ptr<ToneMapper> tone_mapper_;
  bool tone_active_{false};

  SwsContext* conversion_context_{};
  std::vector<SwsContext*> worker_contexts_;  // one single-threaded context per worker; empty when single-threaded (conversion_context_ is the first one)

  // Threading: requested count (0 = automatic / VIDEO_COMPARE_SWS_THREADS), the resolved one, and the objects that only exist when it is above 1.
  int threads_requested_{0};
  int threads_{1};
  AVFrame* sws_dst_frame_{};  // reusable wrapper handed to sws_frame_start so the caller's destination frame is never touched
  std::unique_ptr<RowWorkers> row_workers_;
  uint8_t* native_scratch_{};
  int native_scratch_linesize_{};
  size_t native_scratch_bytes_{};
};
