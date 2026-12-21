#pragma once
#include <map>
#include <string>
#include <vector>
#include <cstdint>
#include <memory>
#include "app_icon.h"
#include "core_types.h"
#include "display.h"
#include "display_scale.h"
#include "restart_state.h"
#include "conversion_geometry.h"
#include "scope_color.h"
#include "settings_store.h"
#include "window_position_setting.h"
#include "tone_map.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/rational.h>
}

struct TimeShiftConfig {
  AVRational multiplier{1, 1};
  int64_t offset_ms{0};
};

enum class ConversionSizeMode { Max, Explicit };

struct ConversionSize {
  ConversionSizeMode mode{ConversionSizeMode::Max};
  int width{0};
  int height{0};
};

struct ScopesConfig {
  bool histogram{false};
  bool vectorscope{false};
  bool waveform{false};
  std::string histogram_options;
  std::string vectorscope_options;
  std::string waveform_options;
  ScopeColorModes color_modes{};
  int width{1024};  // total scope window width (two panes side-by-side)
  int height{256};  // scope window height
  bool always_on_top{true};
};

enum class SeekMode { Responsive, Legacy };
enum class SeekAccuracy { Exact, Hybrid, Keyframe };
enum class AutoCropMode { Off, Dimension, Auto };

struct InputVideo {
  Side side;
  std::string side_description;

  std::string file_name;
  int64_t source_start_frame{-1};

  std::string video_filters;
  std::string demuxer;
  std::string decoder;
  std::string hw_accel_spec;

  std::string color_space;
  std::string color_range;
  std::string color_primaries;
  std::string color_trc;

  AVDictionary* demuxer_options{nullptr};   // mutated by Demuxer
  AVDictionary* decoder_options{nullptr};   // mutated by VideoDecoder
  AVDictionary* hw_accel_options{nullptr};  // mutated by VideoDecoder
};

struct VideoCompareConfig {
  bool verbose{false};
  bool fit_window_to_usable_bounds{false};
  bool high_dpi_allowed{display_scale::kHighDpiByDefault};  // on by default on Windows (-d keeps working, --no-high-dpi turns it off)
  display_scale::UiScaleSetting ui_scale{};  // automatic by default: the DPI scale of the display the window is on
  AppIcon app_icon{AppIcon::Split};
  FontSelection font_selection{};
  bool use_10_bpc{false};
  bool dither{true};
  bool fast_input_alignment{false};
  bool bilinear_texture_filtering{false};
  bool show_rates{false};  // keep the frame and UI rates message shown (--show-rates)
  bool disable_auto_filters{false};
  AutoCropMode auto_crop_mode{AutoCropMode::Auto};
  bool start_in_subtraction_mode{false};
  bool start_in_fullscreen{false};
  Display::AspectLockMode aspect_lock_mode{Display::AspectLockMode::Content};
  Display::AspectViewMode aspect_view_mode{Display::AspectViewMode::Stretch};
  ConversionSize conversion_size;
  ConversionFit conversion_fit{ConversionFit::Stretch};

  int display_number{-1};  // -1: the display under the mouse cursor (the primary display when unknown); -n gives an explicit number
  std::tuple<int, int> window_size{-1, -1};

  Display::Mode display_mode{Display::Mode::Split};
  Display::Loop auto_loop_mode{Display::Loop::Off};
  SeekMode seek_mode{SeekMode::Responsive};
  SeekAccuracy seek_accuracy{SeekAccuracy::Keyframe};

  size_t frame_buffer_size{50};
  bool frame_buffer_on_demand{false};

  TimeShiftConfig time_shift;
  bool auto_sync_on_open{false};  // run Auto video sync once at start when the frame rates differ (main.cpp: on unless --time-shift is given)

  float wheel_sensitivity{1};

  ToneSettings tone;  // one shared HDR -> SDR display transform for every input

  InputVideo left{LEFT, "Left"};
  std::vector<InputVideo> right_videos;

  ScopesConfig scopes;

  // The saved settings (settings.ini), kept alive for the settings dialog to save to. Null only in code that builds a config by hand.
  std::shared_ptr<SettingsStore> settings_store;
  bool settings_file_applied{false};  // false with --no-settings-file: the store is loaded but its values were not used for this run
  bool window_size_from_settings{false};  // window_size comes from the saved "last window size": a size larger than the display is shrunk to fit it
  bool remember_window_size{false};       // save the window size and position when the program quits (the "last" window size choice; never with --no-settings-file or an explicit size option)
  window_position_setting::SavedPlacement saved_window_placement;  // the saved position to reopen at; position_known is false when it must not be used (no -n, no explicit size, no --no-settings-file)
  bool remember_preferences{false};       // save the preferences changed with the keys, chips and transport bar (never with --no-settings-file)

  // "Restart now": the value of each Restart setting in this session (settings key -> value, see Display::set_session_setting_values),
  // and the state of the previous session when this one is a restart.
  std::map<std::string, std::string> session_setting_values;
  RestartState restart;
};
