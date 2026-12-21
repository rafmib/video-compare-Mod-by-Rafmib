#include "display.h"
#include <libgen.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <ctime>
#include "controls.h"
#include "display_pixel_scale.h"
#include "ffmpeg.h"
#include "format_converter.h"
#include "perf_metrics.h"
#include "frame_metadata.h"
#include "png_saver.h"
#include "progress_dots.h"
#include "scope_window.h"
#include "shell_actions.h"
#include "version.h"
#include "transport_button_art.h"
#include "vmaf_calculator.h"
#ifdef _WIN32
#include <SDL2/SDL_syswm.h>
#endif
#include "window_fit.h"
#include "window_size_setting.h"
#include "zoom_transform.h"
extern "C" {
#include <libavfilter/avfilter.h>
#include <libavutil/dict.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/rational.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

static const SDL_Color BACKGROUND_COLOR = {54, 69, 79, 0};
static const SDL_Color LOOP_PP_LABEL_COLOR = {191, 95, 60, 0};
static const SDL_Color TEXT_COLOR = {255, 255, 255, 0};
static const SDL_Color HELP_TEXT_PRIMARY_COLOR = {255, 255, 255, 0};
static const SDL_Color HELP_TEXT_ALTERNATE_COLOR = {255, 255, 192, 0};
static const SDL_Color POSITION_COLOR = {255, 255, 192, 0};
static const SDL_Color TARGET_COLOR = {200, 200, 140, 0};
static const SDL_Color ZOOM_COLOR = {255, 165, 0, 0};
static const SDL_Color PLAYBACK_SPEED_COLOR = {0, 192, 160, 0};
static const SDL_Color TRANSPORT_PANEL_COLOR = {18, 21, 24, 0};
static const SDL_Color TRANSPORT_PANEL_BORDER_COLOR = {78, 86, 94, 0};
static const SDL_Color TRANSPORT_TRACK_COLOR = {86, 92, 98, 0};
static const SDL_Color TRANSPORT_PROGRESS_COLOR = {107, 210, 132, 0};
static const SDL_Color TRANSPORT_PLAYHEAD_COLOR = {38, 196, 224, 0};
static const char* const LOOP_MODE_TOOLTIP =
    "Loop mode (click to cycle: OFF, FW, BW, PP)\n"
    "OFF: no loop.\n"
    "FW: loop forward through the buffered frames.\n"
    "BW: loop backward through the buffered frames (same as the Play backward button).\n"
    "PP: ping-pong, forward and backward.";
static const SDL_Color TRANSPORT_BUTTON_COLOR = {34, 39, 44, 0};
static const SDL_Color TRANSPORT_BUTTON_HOVER_COLOR = {49, 58, 64, 0};
static const SDL_Color TRANSPORT_MUTED_TEXT_COLOR = {166, 176, 184, 0};
static const int BACKGROUND_ALPHA = 100;

static const int MOUSE_WHEEL_SCROLL_STEPS_TO_DOUBLE = 12;
static const float ZOOM_STEP_SIZE = pow(2.0F, 1.0F / float(MOUSE_WHEEL_SCROLL_STEPS_TO_DOUBLE));
static const float ZOOM_SLOWDOWN_RATIO = 3.0F;

static const int PLAYBACK_SPEED_KEY_PRESSES_TO_DOUBLE = 6;
static const float PLAYBACK_SPEED_STEP_SIZE = pow(2.0F, 1.0F / float(PLAYBACK_SPEED_KEY_PRESSES_TO_DOUBLE));
static const float PLAYBACK_SPEED_SLOWDOWN_RATIO = 5.0F;

static const float RELATIVE_SEEK_SLOWDOWN_RATIO = 4.0F;

static const int HELP_TEXT_LINE_SPACING = 1;
static const int HELP_TEXT_HORIZONTAL_MARGIN = 26;

static const int MIN_WINDOW_WIDTH = 4;
static const int MIN_WINDOW_HEIGHT = 1;
static const int TRANSPORT_PANEL_BASE_HEIGHT = Display::TRANSPORT_PANEL_BASE_HEIGHT;
static const size_t TEXT_TEXTURE_CACHE_MAX_ENTRIES = 128;
static const size_t TEXT_TEXTURE_CACHE_MAX_BYTES = 4u * 1024u * 1024u;

auto frame_deleter = [](AVFrame* frame) {
  av_freep(&frame->data[0]);
  av_frame_free(&frame);
};
using AVFramePtr = std::unique_ptr<AVFrame, decltype(frame_deleter)>;

template <typename T>
inline T check_sdl(T value, const std::string& message) {
  if (!value) {
    throw std::runtime_error{"SDL " + message + " - " + SDL_GetError()};
  }
  return value;
}

static SDL_Texture* create_texture_from_surface_counted(SDL_Renderer* renderer, SDL_Surface* surface) {
  if (PerfMetrics::instance().enabled()) {
    PerfMetrics::instance().increment_counter("display.surface_texture_creates");
    if (surface != nullptr) {
      PerfMetrics::instance().record_value("display.surface_texture_create_pixels", static_cast<double>(surface->w) * static_cast<double>(surface->h), "pixels");
    }
  }

  return SDL_CreateTextureFromSurface(renderer, surface);
}

static std::string text_texture_cache_key(TTF_Font* font, const std::string& text, const SDL_Color& color, const bool wrapped, const Uint32 wrap_width) {
  std::ostringstream stream;
  stream << reinterpret_cast<uintptr_t>(font) << '|'
         << static_cast<int>(color.r) << ','
         << static_cast<int>(color.g) << ','
         << static_cast<int>(color.b) << ','
         << static_cast<int>(color.a) << '|'
         << (wrapped ? wrap_width : 0) << '|'
         << text;

  return stream.str();
}

static size_t approximate_surface_bytes(const SDL_Surface* surface) {
  if (surface == nullptr || surface->w <= 0 || surface->h <= 0) {
    return 0;
  }

  const int bytes_per_pixel = surface->format != nullptr ? std::max(1, static_cast<int>(surface->format->BytesPerPixel)) : 4;
  return static_cast<size_t>(surface->w) * static_cast<size_t>(surface->h) * static_cast<size_t>(bytes_per_pixel);
}

static bool display_env_flag_enabled(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return false;
  }

  return value[0] == '1' || value[0] == 'y' || value[0] == 'Y' || value[0] == 't' || value[0] == 'T';
}

static int display_env_int_or_default(const char* name, const int default_value, const int min_value, const int max_value) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return default_value;
  }

  char* end = nullptr;
  const long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0') {
    return default_value;
  }

  if (parsed < min_value) {
    return min_value;
  }
  if (parsed > max_value) {
    return max_value;
  }
  return static_cast<int>(parsed);
}
struct TTF_FontDeleter {
  void operator()(TTF_Font* font) const {
    if (font != nullptr) {
      TTF_CloseFont(font);
    }
  }
};
using TTF_FontPtr = std::unique_ptr<TTF_Font, TTF_FontDeleter>;

template <typename T>
inline T clamp_range(T v, T lo, T hi) {
  return (v < lo) ? lo : (v > hi) ? hi : v;
}

// The effective DPI of a display as SDL reports it; 0 when unknown.
static float display_dpi(const int display_number) {
  float ddpi = 0.0F;
  float hdpi = 0.0F;
  float vdpi = 0.0F;
  if (SDL_GetDisplayDPI(display_number, &ddpi, &hdpi, &vdpi) == 0) {
    return display_scale::effective_dpi(hdpi, vdpi, ddpi);
  }
  return 0.0F;
}

// True when the automatic UI scale must follow the display DPI itself. Not on Windows (see below) nor macOS (apps work in points).
static bool ui_scale_follows_display_dpi(const bool high_dpi_allowed) {
#if defined(_WIN32)
  // With high-DPI mode the UI density (font_scale_) already follows the monitor scaling; multiplying it again by the DPI scale made the
  // UI 2.25 times its base size at 150 %. Without high-DPI mode Windows stretches the window itself. Either way, auto stays 1.0.
  (void)high_dpi_allowed;
  return false;
#elif defined(__APPLE__)
  (void)high_dpi_allowed;
  return false;
#else
  (void)high_dpi_allowed;
  return true;
#endif
}

// The display the main window opens on: the number given with -n, or the display that holds the mouse cursor (the primary display when
// the cursor position is unknown). Needs SDL's video subsystem.
static int resolve_display_number(const int requested_display_number) {
  if (requested_display_number >= 0) {
    return requested_display_number;
  }
  std::vector<display_scale::DisplayRect> displays;
  const int display_count = SDL_GetNumVideoDisplays();
  for (int i = 0; i < display_count; ++i) {
    SDL_Rect bounds{0, 0, 0, 0};
    if (SDL_GetDisplayBounds(i, &bounds) != 0) {
      bounds = SDL_Rect{0, 0, 0, 0};
    }
    displays.push_back({bounds.x, bounds.y, bounds.w, bounds.h});
  }
  int cursor_x = 0;
  int cursor_y = 0;
  SDL_GetGlobalMouseState(&cursor_x, &cursor_y);
  return display_scale::choose_display_number(requested_display_number, displays, display_count > 0, cursor_x, cursor_y);
}

// Bounds and usable bounds (taskbar excluded) of every connected display, in SDL's display order. Needs SDL's video subsystem.
static void collect_display_rects(std::vector<window_position_setting::Rect>* full_bounds, std::vector<window_position_setting::Rect>* usable_bounds) {
  const int display_count = SDL_GetNumVideoDisplays();
  for (int i = 0; i < display_count; ++i) {
    SDL_Rect full{0, 0, 0, 0};
    SDL_Rect usable{0, 0, 0, 0};
    if (SDL_GetDisplayBounds(i, &full) != 0) {
      continue;  // a display that cannot be measured is not offered for a saved position
    }
    if (SDL_GetDisplayUsableBounds(i, &usable) != 0) {
      usable = full;
    }
    full_bounds->push_back({full.x, full.y, full.w, full.h});
    usable_bounds->push_back({usable.x, usable.y, usable.w, usable.h});
  }
}

static float estimate_high_dpi_drawable_scale(const int display_number) {
#ifdef _WIN32
  const float dpi = display_dpi(display_number);
  if (dpi > 0.0F) {
    return clamp_range(dpi / 96.0F, 1.0F, 4.0F);
  }
#else
  (void)display_number;
#endif

  return 2.0F;
}

static int window_size_for_drawable_size(const int drawable_size, const float drawable_to_window_scale, const int min_size) {
  const float safe_scale = std::max(0.001F, drawable_to_window_scale);
  return std::max(min_size, static_cast<int>(std::lround(static_cast<float>(drawable_size) / safe_scale)));
}

static int estimate_transport_panel_height_drawable(const float drawable_to_window_scale, const float ui_scale) {
  const float safe_drawable_scale = std::max(0.001F, drawable_to_window_scale);
  const float panel_scale = std::max(1.0F, safe_drawable_scale * ui_scale);
  return std::max(56, static_cast<int>(std::lround(static_cast<float>(TRANSPORT_PANEL_BASE_HEIGHT) * panel_scale)));
}

static int estimate_transport_panel_height_window(const float drawable_to_window_scale, const float ui_scale) {
  const float safe_drawable_scale = std::max(0.001F, drawable_to_window_scale);
  return std::max(1, static_cast<int>(std::lround(static_cast<float>(estimate_transport_panel_height_drawable(safe_drawable_scale, ui_scale)) / safe_drawable_scale)));
}

inline uint32_t clamp_u32(int v, uint32_t hi) {
  return (v < 0) ? 0u : (v > (int)hi ? hi : (uint32_t)v);
}

inline int clamp_int_to_byte_range(int value) {
  return clamp_range(value, 0, 255);
}

inline int clamp_int_to_10_bpc_range(int value) {
  return clamp_range(value, 0, 1023);
}

// RGB48 (16-bit) -> 10-bit with correct rounding: round(v * 1023 / 65535). A plain >> 6 truncates, a systematic -0.5 LSB bias.
inline uint32_t rgb48_to_10_bpc(const uint32_t value) {
  const uint32_t result = (value * 1023u + 32767u) / 65535u;
  return result > 1023u ? 1023u : result;
}

// 10-bit -> 16-bit expansion (1023 -> 65535); rgb48_to_10_bpc() round-trips it exactly.
inline uint32_t expand_10_bpc_to_16_bit(const uint32_t value) {
  return (value * 1025u) >> 4;
}

inline uint8_t clamp_int_to_byte(int value) {
  return static_cast<uint8_t>(clamp_int_to_byte_range(value));
}

inline uint16_t clamp_int_to_10_bpc(int value) {
  return static_cast<uint16_t>(clamp_int_to_10_bpc_range(value));
}

inline int luma709(int r, int g, int b) {
  return (217 * r + 733 * g + 74 * b) >> 10;
}

template <int Bpc>
struct BitDepthTraits;
template <>
struct BitDepthTraits<8> {
  using P = uint8_t;
  static constexpr uint32_t MaxCode = 255u;
  static constexpr int PackShift = 0;          // stored as 8b
  static inline int to10(int v) { return v; }  // already 8-bit working domain
  static inline int load(P v) { return (int)v; }  // plane sample -> working domain
  static inline P from10(uint32_t v) { return (P)clamp_u32((int)v, MaxCode); }
};

template <>
struct BitDepthTraits<10> {
  using P = uint16_t;
  static constexpr uint32_t MaxCode = 1023u;
  static constexpr int PackShift = 6;          // stored as 16b with <<6
  static inline int to10(int v) { return v; }  // values in working domain are 10b
  static inline int load(P v) { return (int)rgb48_to_10_bpc(v); }  // RGB48 plane sample -> 10b (rounded)
  static inline P from10(uint32_t v) { return (P)(clamp_u32((int)v, MaxCode) << PackShift); }
};

// Credits to Kemin Zhou for this approach which does not require Boost or C++17
// https://stackoverflow.com/questions/4430780/how-can-i-extract-the-file-name-and-extension-from-a-path-in-c
std::string get_file_name_and_extension(const std::string& file_path) {
  char* buff = new char[file_path.size() + 1];
  strcpy(buff, file_path.c_str());

  const std::string result = std::string(basename(buff));

  delete[] buff;

  return result;
}

std::string get_file_stem(const std::string& file_path) {
  std::string tmp = get_file_name_and_extension(file_path);

  const std::string::size_type i = tmp.rfind('.');

  if (i != std::string::npos) {
    tmp = tmp.substr(0, i);
  }

  return tmp;
}

static bool should_suffix_right_file_number_1(const std::string& left_file_name, const std::string& right_file_name) {
  return get_file_name_and_extension(left_file_name) == get_file_name_and_extension(right_file_name);
}

static std::string format_right_file_label(const std::string& left_file_name, const std::string& right_file_name, const size_t right_file_number) {
  const std::string right_label = get_file_name_and_extension(right_file_name);
  if (right_file_number >= 2 || (right_file_number == 1 && should_suffix_right_file_number_1(left_file_name, right_file_name))) {
    return right_label + string_sprintf(" <%zu>", right_file_number);
  }

  return right_label;
}

static std::pair<std::string, std::string> hud_filename_labels(const std::string& left_file_name, const std::string& right_file_name, const size_t active_right_index) {
  return {left_file_name, format_right_file_label(left_file_name, right_file_name, active_right_index + 1)};
}

std::string format_window_title(const std::string& left_file_name, const std::string& right_file_name) {
  return string_sprintf("%s  |  %s", get_file_name_and_extension(left_file_name).c_str(), get_file_name_and_extension(right_file_name).c_str());
}

std::string strip_ffmpeg_patterns(const std::string& input) {
  static const std::regex pattern_regex(R"(%\d*d|\*|\?)");

  return std::regex_replace(input, pattern_regex, "");
};

inline float round_3(float value) {
  return std::round(value * 1000.0F) / 1000.0F;
}

static std::string format_position_difference(const float position1, const float position2) {
  // round both for the sake of consistency with the displayed positions
  const float position1_rounded = round_3(position1);
  const float position2_rounded = round_3(position2);

  // absolute difference very close to 0.001 -> we are in sync!
  if (std::abs(position1_rounded - position2_rounded) < 9.99e-4) {
    return "";
  } else if (position1 < position2) {
    return " (-" + format_position(position2_rounded - position1_rounded, true) + ")";
  }

  return " (+" + format_position(position1_rounded - position2_rounded, true) + ")";
}

// HUD row "frame N": 0-based index derived from the pts and the stream frame rate (same convention as the ffmpeg "n" variable).
// Falls back to the frame duration when no reliable stream frame rate is known.
static std::string hud_frame_number_text(const AVFrame* frame, const double stream_frame_rate) {
  if (frame == nullptr || frame->pts == AV_NOPTS_VALUE) {
    return "";
  }

  double frame_rate = stream_frame_rate;
  if (!(frame_rate > 0.0)) {
    const double duration_secs = static_cast<double>(ffmpeg::frame_duration(frame)) * AV_TIME_TO_SEC;
    if (!(duration_secs > 0.0)) {
      return "";
    }
    frame_rate = 1.0 / duration_secs;
  }

  const double pts_secs = static_cast<double>(frame->pts) * AV_TIME_TO_SEC;
  return string_sprintf("frame %lld", static_cast<long long>(std::llround(pts_secs * frame_rate)));
}

static float sync_pts_in_secs(const AVFrame* frame) {
  static constexpr const char* VIDEO_COMPARE_SYNC_PTS_METADATA = "video_compare_sync_pts";

  if (frame != nullptr) {
    const AVDictionaryEntry* sync_pts_entry = av_dict_get(frame->metadata, VIDEO_COMPARE_SYNC_PTS_METADATA, nullptr, 0);
    if (sync_pts_entry != nullptr) {
      char* end = nullptr;
      const int64_t sync_pts = std::strtoll(sync_pts_entry->value, &end, 10);
      if ((end != sync_pts_entry->value) && (*end == '\0')) {
        return static_cast<float>(sync_pts * AV_TIME_TO_SEC);
      }
    }
  }

  return ffmpeg::pts_in_secs(frame);
}

static std::string to_hex(const uint32_t value, const int width) {
  std::stringstream sstream;
  sstream << std::setfill('0') << std::setw(width) << std::hex << value;

  return sstream.str();
}

static std::string format_libav_version(unsigned version) {
  int major = (version >> 16) & 0xff;
  int minor = (version >> 8) & 0xff;
  int micro = version & 0xff;
  return string_sprintf("%2u.%2u.%3u", major, minor, micro);
}

auto get_metadata_int_value = [](const AVFrame* frame, const std::string& key, const int default_value) -> int {
  const AVDictionaryEntry* entry = av_dict_get(frame->metadata, key.c_str(), nullptr, 0);

  return entry ? std::atoi(entry->value) : default_value;
};

SDL::SDL(const bool high_dpi_allowed) {
#ifdef _WIN32
  if (high_dpi_allowed) {
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
  }
#else
  (void)high_dpi_allowed;
#endif

  check_sdl(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) == 0, "SDL init");
  check_sdl(TTF_Init() == 0, "TTF init");
}

SDL::~SDL() {
  SDL_Quit();
}

Display::Display(const int requested_display_number,
                 const Mode mode,
                 const bool verbose,
                 const bool fit_window_to_usable_bounds,
                 const bool high_dpi_allowed,
                 const display_scale::UiScaleSetting& ui_scale,
                 const FontSelection& font_selection,
                 const AspectLockMode aspect_lock_mode,
                 const AspectViewMode aspect_view_mode,
                 const bool use_10_bpc,
                 const bool fast_input_alignment,
                 const bool bilinear_texture_filtering,
                 const ConversionFit conversion_fit,
                 const std::tuple<int, int> window_size,
                 const unsigned width,
                 const unsigned height,
                 const double timeline_start,
                 const double duration,
                 const float wheel_sensitivity,
                 const bool start_in_subtraction_mode,
                 const bool start_in_fullscreen,
                 const AppIcon app_icon,
                 const bool clamp_window_size_to_display,
                 const window_position_setting::SavedPlacement& saved_placement,
                 const std::string& left_file_name,
                 const std::string& right_file_name)
    : display_number_{requested_display_number},
      mode_{mode},
      fit_window_to_usable_bounds_{fit_window_to_usable_bounds},
      high_dpi_allowed_{high_dpi_allowed},
      ui_scale_{ui_scale.value},
      ui_scale_auto_{ui_scale.automatic},
      font_selection_{font_selection},
      aspect_lock_mode_{aspect_lock_mode},
      aspect_view_mode_{aspect_view_mode},
      use_10_bpc_{use_10_bpc},
      fast_input_alignment_{fast_input_alignment},
      bilinear_texture_filtering_{bilinear_texture_filtering},
      conversion_fit_{conversion_fit},
      video_width_{0},
      video_height_{0},
      timeline_start_{timeline_start},
      duration_{duration},
      start_in_fullscreen_{start_in_fullscreen},
      subtraction_mode_{start_in_subtraction_mode},
      pending_verbose_print_{verbose},
      disable_video_texture_upload_cache_{display_env_flag_enabled("VIDEO_COMPARE_DISABLE_VIDEO_UPLOAD_CACHE")},
      disable_text_texture_cache_{display_env_flag_enabled("VIDEO_COMPARE_DISABLE_TEXT_TEXTURE_CACHE")},
      perf_auto_right_switch_interval_ms_{display_env_int_or_default("VIDEO_COMPARE_PERF_AUTO_RIGHT_SWITCH_MS", 0, 0, 600000)},
      perf_auto_video_sync_after_ms_{display_env_int_or_default("VIDEO_COMPARE_PERF_AUTO_SYNC_AFTER_MS", 0, 0, 600000)},
      sdl_{high_dpi_allowed},
      wheel_sensitivity_{wheel_sensitivity} {
  if (PerfMetrics::instance().enabled()) {
    PerfMetrics::instance().add_metadata("display.video_texture_upload_cache", disable_video_texture_upload_cache_ ? "disabled" : "enabled");
    PerfMetrics::instance().add_metadata("display.text_texture_cache", disable_text_texture_cache_ ? "disabled" : "enabled");
    PerfMetrics::instance().add_metadata("display.perf_auto_right_switch_ms", std::to_string(perf_auto_right_switch_interval_ms_));
    PerfMetrics::instance().add_metadata("display.perf_auto_sync_after_ms", std::to_string(perf_auto_video_sync_after_ms_));
  }
  perf_restart_after_ms_ = display_env_int_or_default("VIDEO_COMPARE_PERF_RESTART_AFTER_MS", 0, 0, 600000);
  if (perf_restart_after_ms_ > 0) {
    perf_restart_count_ = display_env_int_or_default("VIDEO_COMPARE_PERF_RESTART_COUNT", 1, 0, 1000);
    const char* changes = std::getenv("VIDEO_COMPARE_PERF_RESTART_CHANGES");
    perf_restart_changes_ = changes != nullptr ? changes : "";
    const char* prep = std::getenv("VIDEO_COMPARE_PERF_RESTART_PREP");
    perf_restart_prep_ = prep != nullptr ? prep : "";
    perf_restart_quit_ = display_env_flag_enabled("VIDEO_COMPARE_PERF_RESTART_QUIT");
  }

  // SDL's video subsystem is up (sdl_): the display under the mouse cursor is known now.
  // The saved window position (the "last size and position" choice) is reused when the title bar is still visible on a connected display
  // (and that display has the bounds it had): the window opens there, on that display. Otherwise, and with -n, the display under the mouse
  // cursor is used and the window is centred as before.
  window_position_setting::Restore restore;
  if (requested_display_number < 0 && saved_placement.position_known) {
    std::vector<window_position_setting::Rect> full_bounds;
    std::vector<window_position_setting::Rect> usable_bounds;
    collect_display_rects(&full_bounds, &usable_bounds);
    // The display indices of the two lists are SDL's only when every display could be measured.
    if (static_cast<int>(full_bounds.size()) == SDL_GetNumVideoDisplays()) {
      restore = window_position_setting::decide_restore(saved_placement, std::get<0>(window_size) > 0 ? std::get<0>(window_size) : window_position_setting::kMinVisibleWidth, full_bounds, usable_bounds);
    }
    if (verbose) {
      if (restore.use) {
        std::cout << "Saved window position " << restore.x << "," << restore.y << " is on display " << restore.display_index << "; opening there" << std::endl;
      } else {
        std::cout << "Saved window position " << saved_placement.x << "," << saved_placement.y << " is not on a connected display; opening on the display under the mouse cursor" << std::endl;
      }
    }
  }
  const int display_number = restore.use ? restore.display_index : resolve_display_number(requested_display_number);
  display_number_ = display_number;
  display_chosen_by_cursor_ = requested_display_number < 0 && !restore.use;
  if (ui_scale_auto_) {
    ui_scale_ = display_scale::auto_ui_scale(ui_scale_follows_display_dpi(high_dpi_allowed_), display_dpi(display_number));
  }

  const int auto_width = mode == Mode::HStack ? width * 2 : width;
  const int auto_height = mode == Mode::VStack ? height * 2 : height;
  const bool has_explicit_window_size = std::get<0>(window_size) >= 0 || std::get<1>(window_size) >= 0;
  const bool auto_size_for_video_pixels = !fit_window_to_usable_bounds && !has_explicit_window_size;
  const float estimated_drawable_scale = high_dpi_allowed_ ? estimate_high_dpi_drawable_scale(display_number) : 1.0F;

  int window_x;
  int window_y;
  int window_width;
  int window_height;
  const bool target_startup_drawable_size = high_dpi_allowed_ && !fit_window_to_usable_bounds;
  int requested_drawable_width = 0;
  int requested_drawable_height = 0;

  // account for window frame and title bar (shared with the W fit-to-video shortcut)
  constexpr int border_width = window_fit::kFrameBorderWidth;
  constexpr int border_height = window_fit::kFrameBorderHeight;

  SDL_Rect bounds;
  check_sdl(SDL_GetDisplayUsableBounds(display_number, &bounds) == 0, "get display usable bounds");

  if (!fit_window_to_usable_bounds) {
    if (std::get<0>(window_size) < 0 && std::get<1>(window_size) < 0) {
      window_width = auto_width;
      window_height = auto_height;
    } else {
      if (std::get<0>(window_size) < 0) {
        window_height = std::get<1>(window_size);
        window_width = static_cast<float>(auto_width) / static_cast<float>(auto_height) * window_height;
      } else if (std::get<1>(window_size) < 0) {
        window_width = std::get<0>(window_size);
        window_height = static_cast<float>(auto_height) / static_cast<float>(auto_width) * window_width;
      } else {
        window_width = std::get<0>(window_size);
        window_height = std::get<1>(window_size);
      }
    }

    window_x = SDL_WINDOWPOS_UNDEFINED_DISPLAY(display_number);
    window_y = SDL_WINDOWPOS_UNDEFINED_DISPLAY(display_number);

    // A size taken from the saved "last size" may not fit this display (another monitor, another scaling): shrink it, keeping its ratio.
    bool window_size_clamped = false;
    if (clamp_window_size_to_display && std::get<0>(window_size) >= 0 && std::get<1>(window_size) >= 0) {
      // The window size is counted in drawable pixels with high-DPI mode; the display bounds are in window units. On Windows both are
      // physical pixels (SDL runs without SDL_WINDOWS_DPI_SCALING), so the bounds limit the size as they are; elsewhere (Retina) the
      // window units are points and the drawable is larger by the estimated scale.
#ifdef _WIN32
      const float unit_scale = 1.0F;
#else
      const float unit_scale = high_dpi_allowed_ ? estimated_drawable_scale : 1.0F;
#endif
      const int max_width = static_cast<int>(std::lround(static_cast<float>(std::max(bounds.w - border_width, MIN_WINDOW_WIDTH)) * unit_scale));
      const int max_height = static_cast<int>(std::lround(static_cast<float>(std::max(bounds.h - border_height, MIN_WINDOW_HEIGHT)) * unit_scale));
      window_size_clamped = window_size_setting::clamp_to_bounds(&window_width, &window_height, max_width, max_height, MIN_WINDOW_WIDTH, MIN_WINDOW_HEIGHT);
      if (window_size_clamped && verbose) {
        std::cout << "Saved window size does not fit this display; using " << window_width << "x" << window_height << std::endl;
      }
    }

    if (auto_size_for_video_pixels) {
      window_height += estimate_transport_panel_height_window(estimated_drawable_scale, ui_scale_);
    }

    requested_drawable_width = window_width;
    requested_drawable_height = window_height;
    if (auto_size_for_video_pixels) {
      requested_drawable_height = auto_height + estimate_transport_panel_height_drawable(estimated_drawable_scale, ui_scale_);
    }

    if (high_dpi_allowed_) {
      window_width = window_size_for_drawable_size(window_width, estimated_drawable_scale, MIN_WINDOW_WIDTH);
      window_height = window_size_for_drawable_size(requested_drawable_height, estimated_drawable_scale, MIN_WINDOW_HEIGHT);
    }

    if (restore.use) {
      window_x = restore.x;
      window_y = restore.y;
      if (window_size_clamped || !has_explicit_window_size) {
        // The size is not the one the user left (shrunk to this display, or the automatic size of this video): keep the window inside the display.
        window_position_setting::nudge_into_bounds(&window_x, &window_y, window_width, window_height, {bounds.x, bounds.y, bounds.w, bounds.h});
      }
    } else if (window_size_clamped) {
      const window_fit::WindowPosition origin = window_fit::centered_window_position({bounds.x, bounds.y, bounds.w, bounds.h}, window_width, window_height, MIN_WINDOW_WIDTH, MIN_WINDOW_HEIGHT);
      window_x = origin.x;
      window_y = origin.y;
    }
  } else {
    const int usable_width = std::max(bounds.w - border_width, MIN_WINDOW_WIDTH);
    const int usable_height = std::max(bounds.h - border_height, MIN_WINDOW_HEIGHT);
    const int estimated_panel_height = estimate_transport_panel_height_window(estimated_drawable_scale, ui_scale_);
    const int usable_content_height = std::max(MIN_WINDOW_HEIGHT, usable_height - estimated_panel_height);

    const float aspect_ratio = static_cast<float>(auto_width) / static_cast<float>(auto_height);
    const float usable_aspect_ratio = static_cast<float>(usable_width) / static_cast<float>(usable_content_height);

    if (usable_aspect_ratio > aspect_ratio) {
      const int content_height = usable_content_height;
      window_height = content_height + estimated_panel_height;
      window_width = static_cast<int>(content_height * aspect_ratio);
    } else {
      window_width = usable_width;
      const int content_height = static_cast<int>(window_width / aspect_ratio);
      window_height = content_height + estimated_panel_height;
    }

    const window_fit::WindowPosition origin = window_fit::centered_window_position({bounds.x, bounds.y, bounds.w, bounds.h}, window_width, window_height, MIN_WINDOW_WIDTH, MIN_WINDOW_HEIGHT);
    window_x = origin.x;
    window_y = origin.y;
  }

  if (window_width < MIN_WINDOW_WIDTH) {
    throw std::runtime_error{"Window width cannot be less than " + std::to_string(MIN_WINDOW_WIDTH)};
  }
  if (window_height < MIN_WINDOW_HEIGHT) {
    throw std::runtime_error{"Window height cannot be less than " + std::to_string(MIN_WINDOW_HEIGHT)};
  }

  // (fork) high-DPI startup: window_width / window_height already target drawable pixels (estimated scale, corrected after creation below)
  const int initial_width = window_width;
  const int initial_height = window_height;
  const int create_window_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
  window_ = check_sdl(
      SDL_CreateWindow(format_window_title(left_file_name, right_file_name).c_str(), window_x, window_y, initial_width, initial_height, high_dpi_allowed_ ? create_window_flags | SDL_WINDOW_ALLOW_HIGHDPI : create_window_flags), "window");

  set_app_icon(app_icon);

  if (ui_scale_auto_) {
    // The window now exists on its display: the monitor DPI it reports is the authority for the automatic UI scale.
    ui_scale_ = compute_auto_ui_scale();
  }

  renderer_ = check_sdl(SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC), "renderer");
  // Use native drawable pixels. Setting SDL's logical size would also remap
  // mouse events to drawable coordinates, while input expects window coordinates.
  batch_progress_dots_ = progress_dots::can_batch_for_renderer();

  SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
  SDL_RenderClear(renderer_);
  SDL_RenderPresent(renderer_);

  query_render_output_size(drawable_width_, drawable_height_);
  SDL_GetWindowSize(window_, &window_width_, &window_height_);

  if (target_startup_drawable_size && requested_drawable_width > 0 && requested_drawable_height > 0 && window_width_ > 0 && window_height_ > 0) {
    const float measured_width_scale = static_cast<float>(drawable_width_) / static_cast<float>(window_width_);
    const float measured_height_scale = static_cast<float>(drawable_height_) / static_cast<float>(window_height_);
    const int corrected_window_width = window_size_for_drawable_size(requested_drawable_width, measured_width_scale, MIN_WINDOW_WIDTH);
    const int measured_target_drawable_height =
        auto_size_for_video_pixels ? auto_height + estimate_transport_panel_height_drawable(measured_height_scale, ui_scale_) : requested_drawable_height;
    const int corrected_window_height = window_size_for_drawable_size(measured_target_drawable_height, measured_height_scale, MIN_WINDOW_HEIGHT);
    const bool drawable_size_mismatch = std::abs(drawable_width_ - requested_drawable_width) > 1 || std::abs(drawable_height_ - measured_target_drawable_height) > 1;

    if (drawable_size_mismatch && (corrected_window_width != window_width_ || corrected_window_height != window_height_)) {
      SDL_SetWindowSize(window_, corrected_window_width, corrected_window_height);
      query_render_output_size(drawable_width_, drawable_height_);
      SDL_GetWindowSize(window_, &window_width_, &window_height_);

      SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
      SDL_RenderClear(renderer_);
      SDL_RenderPresent(renderer_);
    }
  }

  window_aspect_ratio_ = static_cast<float>(window_width_) / static_cast<float>(std::max(1, window_height_));
  startup_window_size_ = {window_width_, window_height_};
  saved_window_size_ = startup_window_size_;

  // Check if window is larger than display and warn user
  const int usable_width = bounds.w - border_width;
  const int usable_height = bounds.h - border_height;

  if (window_width_ > usable_width || window_height_ > usable_height) {
    std::cout << "WARNING: Window size (" << window_width_ << "x" << window_height_ << ") exceeds display area (" << usable_width << "x" << usable_height
              << "). Consider reducing the window size (use -W flag to resize) or using a larger display." << std::endl;

    set_pending_message("Window exceeds display area (use -W flag to resize)");
  }

  drawable_to_window_width_factor_ = static_cast<float>(drawable_width_) / static_cast<float>(window_width_);
  drawable_to_window_height_factor_ = static_cast<float>(drawable_height_) / static_cast<float>(window_height_);
  content_window_ = SDL_Rect{0, 0, window_width_, window_height_};
  video_to_window_width_factor_ = 1.0F;
  video_to_window_height_factor_ = 1.0F;

  font_scale_ = compute_ui_density_scale();

  border_extension_ = 3 * font_scale_;
  double_border_extension_ = border_extension_ * 2;

  left_file_name_ = left_file_name;
  right_file_name_ = right_file_name;

  if (font_selection_.mode == FontMode::CustomFile) {
    if (font_selection_.custom_file_path.empty()) {
      throw std::logic_error{"CustomFile font mode requires a non-empty path"};
    }
  } else {
    warn_if_labels_not_drawable();
  }
  rebuild_fonts();
  update_hud_text_layout();

  normal_mode_cursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
  pan_mode_cursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEALL);
  selection_mode_cursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);

  last_window_title_.clear();

  reinitialize_video_dimensions(width, height);

  // Match startup behavior to manual aspect-mode switching by normalizing the
  // window size to the selected aspect mode before first interaction.
  if (aspect_view_mode_ != AspectViewMode::Stretch) {
    const auto target_size = compute_mode_switch_target_window_size();
    apply_window_size_and_relayout(target_size[0], target_size[1], true);
  }

  rebuild_side_ui_textures();

  refresh_display_side_mapping();

  if (start_in_fullscreen_) {
    set_fullscreen(true);
    if (!clamp_window_size_to_display) {
      // The window was not opened with the saved size and position (an explicit -u, -w or -W): what it looked like before the fullscreen
      // is not the user's choice and must not replace the saved one at quit. The size stays for leaving fullscreen.
      windowed_position_before_fullscreen_known_ = false;
    }
  }
}

void Display::set_app_icon(const AppIcon icon) {
  app_icon_ = icon;
  SDL_Surface* icon_surface = create_app_icon_surface(icon);
  if (icon_surface == nullptr) {
    return;  // keep the current icon: a missing icon must not stop the comparison
  }
  SDL_SetWindowIcon(window_, icon_surface);
  SDL_FreeSurface(icon_surface);

#ifdef _WIN32
  // SDL scales the single 64x64 surface down for the title bar and the taskbar, which turns the loupe's grid into noise.
  // The executable carries each icon at 16-256 px (with the simplified loupe at 48 px and below), so hand Windows the
  // right size for each slot. LR_SHARED icons are owned by the system and must not be destroyed.
  SDL_SysWMinfo wm_info;
  SDL_VERSION(&wm_info.version);
  if (SDL_GetWindowWMInfo(window_, &wm_info) == SDL_TRUE && wm_info.subsystem == SDL_SYSWM_WINDOWS && wm_info.info.win.window != nullptr) {
    HINSTANCE module = GetModuleHandleW(nullptr);
    LPCWSTR resource = MAKEINTRESOURCEW(app_icon_resource_id(icon));
    HANDLE small_icon = LoadImageW(module, resource, IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    HANDLE big_icon = LoadImageW(module, resource, IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED);
    if (small_icon != nullptr) {
      SendMessageW(wm_info.info.win.window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
    }
    if (big_icon != nullptr) {
      SendMessageW(wm_info.info.win.window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_icon));
    }
  }
#endif
}

Display::~Display() {
  flush_pending_preferences(true);
  settings_dialog_.reset();  // its textures belong to the renderer, which is destroyed after this body
  help_panel_.reset();
  clear_temporary_text_textures();
  clear_text_texture_cache();

  clear_hud_text_caches();
  SDL_DestroyTexture(video_texture_linear_);
  SDL_DestroyTexture(video_texture_nn_);
  SDL_DestroyTexture(side_ui_[LEFT.as_simple_index()].text_texture);
  SDL_DestroyTexture(side_ui_[RIGHT.as_simple_index()].text_texture);

  if (message_texture_ != nullptr) {
    SDL_DestroyTexture(message_texture_);
  }

  TTF_CloseFont(small_font_);
  TTF_CloseFont(big_font_);
  TTF_CloseFont(transport_font_);
  TTF_CloseFont(ui_transport_font_);
  TTF_CloseFont(ui_big_font_);

  SDL_FreeCursor(normal_mode_cursor_);
  SDL_FreeCursor(pan_mode_cursor_);
  SDL_FreeCursor(selection_mode_cursor_);

  delete[] diff_buffer_;

  if (left_buffer_ != nullptr) {
    delete[] left_buffer_;
  }
  if (right_buffer_ != nullptr) {
    delete[] right_buffer_;
  }

  release_transport_icon_textures();
  SDL_DestroyRenderer(renderer_);
  SDL_DestroyWindow(window_);
}

void Display::release_transport_icon_textures() {
  transport_loop_icon_texture_.release();
  transport_sync_icon_texture_.release();
  transport_icon_textures_ready_ = false;
}

void Display::recreate_video_textures_for_current_mode() {
  if (video_texture_linear_ != nullptr) {
    SDL_DestroyTexture(video_texture_linear_);
    video_texture_linear_ = nullptr;
  }
  if (video_texture_nn_ != nullptr) {
    SDL_DestroyTexture(video_texture_nn_);
    video_texture_nn_ = nullptr;
  }

  auto create_video_texture = [&](const std::string& scale_quality) {
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, scale_quality.c_str());
    SDL_Texture* texture = check_sdl(SDL_CreateTexture(renderer_, use_10_bpc_ ? SDL_PIXELFORMAT_ARGB2101010 : SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, mode_ == Mode::HStack ? video_width_ * 2 : video_width_,
                                                       mode_ == Mode::VStack ? video_height_ * 2 : video_height_),
                                     "video texture " + scale_quality);
    check_sdl(SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE) == 0, "video texture blend mode " + scale_quality);
    return texture;
  };

  video_texture_linear_ = create_video_texture("linear");
  video_texture_nn_ = create_video_texture("nearest");
  invalidate_video_texture_upload_state();
}

void Display::apply_window_size_and_relayout(const int target_w, const int target_h, const bool force_layout_refresh) {
  SDL_SetWindowSize(window_, target_w, target_h);
  handle_window_resize(true, force_layout_refresh);
}

void Display::fit_window_to_current_video_view() {
  const Uint32 window_flags = SDL_GetWindowFlags(window_);
  window_fit::FitSurfaceState surface_state;
  surface_state.native_fullscreen = (window_flags & SDL_WINDOW_FULLSCREEN) != 0;
  surface_state.borderless = (window_flags & SDL_WINDOW_BORDERLESS) != 0;
  surface_state.maximized = (window_flags & SDL_WINDOW_MAXIMIZED) != 0;
  surface_state.fullscreen_like = detect_fullscreen_like_state();
  const window_fit::FitSurfaceAction surface = window_fit::fit_surface_action(surface_state);
  if (surface == window_fit::FitSurfaceAction::Ignore) {
    // Native fullscreen, or a borderless desktop-sized surface. Do not resize it
    // and do not change zoom or pan.
    notify_user("Cannot fit window to video view while fullscreen");
    return;
  }

  // Choose the display once, before the resize. An oversized window can span
  // monitors; recentering must stay on the display that contained it.
  int display_index = SDL_GetWindowDisplayIndex(window_);
  if (display_index < 0) {
    display_index = display_number_;
  }

  bool have_bounds = false;
  window_fit::DisplayBounds display_bounds{0, 0, 0, 0};
  int max_w = 0;
  int max_h = 0;
  SDL_Rect bounds{};
  if (SDL_GetDisplayUsableBounds(display_index, &bounds) == 0) {
    have_bounds = true;
    display_bounds = {bounds.x, bounds.y, bounds.w, bounds.h};
    const auto limits = window_fit::usable_window_limits(bounds.w, bounds.h, MIN_WINDOW_WIDTH, MIN_WINDOW_HEIGHT);
    max_w = limits.max_w;
    max_h = limits.max_h;
  }

  // Capture content, zoom, and DPI before relayout. Resizing replaces content_window_
  // and the scale factors; deriving the size again afterwards would apply zoom twice.
  window_fit::FitWindowInput input{};
  input.content_w = static_cast<float>(std::max(1, content_window_.w));
  input.content_h = static_cast<float>(std::max(1, content_window_.h));
  input.zoom_factor = global_zoom_factor_;
  input.drawable_to_window_width_factor = drawable_to_window_width_factor_;
  input.drawable_to_window_height_factor = drawable_to_window_height_factor_;
  input.max_window_w = max_w;
  input.max_window_h = max_h;
  input.min_window_w = MIN_WINDOW_WIDTH;
  input.min_window_h = MIN_WINDOW_HEIGHT;

  const window_fit::FitWindowResult fit = window_fit::compute_fit_window_size(input);

  // A maximized window ignores SDL_SetWindowSize until it is restored.
  if (surface == window_fit::FitSurfaceAction::UnmaximizeThenFit) {
    SDL_RestoreWindow(window_);
  }
  if (surface == window_fit::FitSurfaceAction::UnmaximizeThenFit || fit.width != window_width_ || fit.height != window_height_) {
    apply_window_size_and_relayout(fit.width, fit.height, true);
  }

  // Aspect lock may have adjusted the request. Center that actual size on the
  // display chosen above, not a display queried again after the resize.
  int reported_w = fit.width;
  int reported_h = fit.height;
  SDL_GetWindowSize(window_, &reported_w, &reported_h);

  bool centered = false;
  if (have_bounds) {
    const window_fit::WindowPosition origin = window_fit::centered_window_position(display_bounds, reported_w, reported_h, MIN_WINDOW_WIDTH, MIN_WINDOW_HEIGHT);
    SDL_SetWindowPosition(window_, origin.x, origin.y);
    centered = true;
  }

  const window_fit::RecenteredPan pan = window_fit::pan_after_fit();
  update_move_offset(Vector2D(pan.move_x, pan.move_y));
  update_zoom_factor(window_fit::zoom_factor_after_fit());

  if (centered) {
    notify_user(string_sprintf("Fitted and centered window to current video view (%dx%d)", reported_w, reported_h));
  } else {
    notify_user(string_sprintf("Fitted window to current video view (%dx%d)", reported_w, reported_h));
  }
}

void Display::set_fullscreen(const bool fullscreen) {
  int current_window_w = window_width_;
  int current_window_h = window_height_;
  SDL_GetWindowSize(window_, &current_window_w, &current_window_h);
  const Uint32 flags_before = SDL_GetWindowFlags(window_);
  const bool sdl_fullscreen_before = (flags_before & SDL_WINDOW_FULLSCREEN) != 0;

  if (fullscreen == sdl_fullscreen_before) {
    return;
  }

  if (fullscreen) {
    windowed_size_before_fullscreen_ = {current_window_w, current_window_h};
    // The position of a windowed window: what the next start reopens at when the program is closed in fullscreen.
    SDL_GetWindowPosition(window_, &windowed_position_before_fullscreen_[0], &windowed_position_before_fullscreen_[1]);
    windowed_position_before_fullscreen_known_ = true;
  }

  if (SDL_SetWindowFullscreen(window_, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) != 0) {
    set_pending_message(string_sprintf("Unable to %s fullscreen (%s)", fullscreen ? "enter" : "exit", SDL_GetError()));
    return;
  }

  const bool sdl_fullscreen_after = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;

  if (sdl_fullscreen_after != fullscreen) {
    set_pending_message(string_sprintf("Unable to %s fullscreen mode", fullscreen ? "enter" : "exit"));
    return;
  }

  if (!fullscreen && windowed_size_before_fullscreen_[0] > 0 && windowed_size_before_fullscreen_[1] > 0) {
    apply_window_size_and_relayout(std::max(MIN_WINDOW_WIDTH, windowed_size_before_fullscreen_[0]), std::max(MIN_WINDOW_HEIGHT, windowed_size_before_fullscreen_[1]), true);
  } else {
    handle_window_resize(true, true);
  }
}

bool Display::detect_fullscreen_like_state() const {
  const Uint32 flags = SDL_GetWindowFlags(window_);
  if ((flags & SDL_WINDOW_FULLSCREEN) != 0) {
    return true;
  }

  if ((flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_BORDERLESS)) == 0) {
    return false;
  }

  int window_x = 0;
  int window_y = 0;
  int window_w = 0;
  int window_h = 0;
  SDL_GetWindowSize(window_, &window_w, &window_h);
  SDL_GetWindowPosition(window_, &window_x, &window_y);

  int display_index = SDL_GetWindowDisplayIndex(window_);
  if (display_index < 0) {
    display_index = display_number_;
  }

  SDL_Rect display_bounds{};
  SDL_Rect usable_bounds{};
  if (SDL_GetDisplayBounds(display_index, &display_bounds) != 0 || SDL_GetDisplayUsableBounds(display_index, &usable_bounds) != 0) {
    return false;
  }

  constexpr int tolerance = 4;
  const auto is_near = [&](const int a, const int b) { return std::abs(a - b) <= tolerance; };
  const bool fills_display_bounds = is_near(window_x, display_bounds.x) && is_near(window_y, display_bounds.y) && is_near(window_w, display_bounds.w) && is_near(window_h, display_bounds.h);
  const bool fills_usable_bounds = is_near(window_x, usable_bounds.x) && is_near(window_y, usable_bounds.y) && is_near(window_w, usable_bounds.w) && is_near(window_h, usable_bounds.h);

  return fills_display_bounds || fills_usable_bounds;
}

void Display::query_render_output_size(int& drawable_w, int& drawable_h) const {
  drawable_w = 0;
  drawable_h = 0;

  if (renderer_ != nullptr && SDL_GetRendererOutputSize(renderer_, &drawable_w, &drawable_h) == 0 && drawable_w > 0 && drawable_h > 0) {
    return;
  }

  SDL_GL_GetDrawableSize(window_, &drawable_w, &drawable_h);
}

// The DPI scale of the monitor the window is on (Windows, per-monitor DPI aware: 1.5 at 150 %); 0 when unknown or not DPI aware.
float Display::window_dpi_scale() const {
  float dpi_scale = 0.0F;

#ifdef _WIN32
  if (high_dpi_allowed_ && window_ != nullptr) {
    SDL_SysWMinfo wm_info;
    SDL_VERSION(&wm_info.version);
    if (SDL_GetWindowWMInfo(window_, &wm_info) == SDL_TRUE && wm_info.subsystem == SDL_SYSWM_WINDOWS && wm_info.info.win.window != nullptr) {
      using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
      HMODULE user32 = GetModuleHandleA("user32.dll");
      if (user32 != nullptr) {
        union {
          FARPROC proc;
          GetDpiForWindowFn fn;
        } get_dpi_for_window{GetProcAddress(user32, "GetDpiForWindow")};
        if (get_dpi_for_window.fn != nullptr) {
          const UINT dpi = get_dpi_for_window.fn(wm_info.info.win.window);
          if (dpi > 0) {
            dpi_scale = static_cast<float>(dpi) / 96.0F;
          }
        }
      }
    }
  }
#endif

  return dpi_scale;
}

// What the automatic UI scale is for the display the window is on now (see display_scale::auto_ui_scale).
float Display::compute_auto_ui_scale() const {
  const bool follows_dpi = ui_scale_follows_display_dpi(high_dpi_allowed_);
  float dpi = 0.0F;
  const float window_scale = window_dpi_scale();
  if (window_scale > 0.0F) {
    dpi = window_scale * display_scale::kReferenceDpi;
  } else if (window_ != nullptr) {
    const int display_index = SDL_GetWindowDisplayIndex(window_);
    dpi = display_dpi(display_index >= 0 ? display_index : display_number_);
  } else {
    dpi = display_dpi(display_number_);
  }
  return display_scale::auto_ui_scale(follows_dpi, dpi);
}

float Display::compute_ui_density_scale() const {
  const float drawable_scale = (drawable_to_window_width_factor_ + drawable_to_window_height_factor_) / 2.0F;
  const float dpi_scale = window_dpi_scale();

  if (dpi_scale > 0.0F) {
    return clamp_range(dpi_scale, 1.0F, 4.0F);
  }

  return std::max(1.0F, drawable_scale);
}

std::array<int, 2> Display::compute_mode_switch_target_window_size() const {
  const float target_aspect_ratio = std::max(compute_aspect_lock_content_aspect_ratio(), 0.001F);
  const int current_content_h = std::max(1, window_height_ - transport_panel_height_window());
  const double current_area = static_cast<double>(std::max(window_width_, MIN_WINDOW_WIDTH)) * static_cast<double>(std::max(current_content_h, MIN_WINDOW_HEIGHT));

  int target_w = std::max(MIN_WINDOW_WIDTH, static_cast<int>(std::round(std::sqrt(current_area * target_aspect_ratio))));
  int target_h = compute_window_height_for_content_width(target_w, target_aspect_ratio);

  int display_index = SDL_GetWindowDisplayIndex(window_);
  if (display_index < 0) {
    display_index = display_number_;
  }

  SDL_Rect bounds;
  if (SDL_GetDisplayUsableBounds(display_index, &bounds) == 0) {
    const int max_w = std::max(1, bounds.w);
    const int max_h = std::max(1, bounds.h);

    if (target_w > max_w || target_h > max_h) {
      const float scale = std::min(static_cast<float>(max_w) / static_cast<float>(std::max(1, target_w)), static_cast<float>(max_h) / static_cast<float>(std::max(1, target_h)));
      target_w = std::max(1, static_cast<int>(std::round(static_cast<float>(target_w) * scale)));
      target_h = compute_window_height_for_content_width(target_w, target_aspect_ratio);
      if (target_h > max_h) {
        target_h = max_h;
        target_w = compute_window_width_for_content_height(target_h, target_aspect_ratio);
      }
    }

    const int min_w = std::min(MIN_WINDOW_WIDTH, max_w);
    const int min_h = std::min(MIN_WINDOW_HEIGHT, max_h);
    target_w = std::max(min_w, std::min(target_w, max_w));
    target_h = std::max(min_h, std::min(target_h, max_h));
  }

  return {target_w, target_h};
}

void Display::resize_window_for_mode_switch() {
  const auto target_size = compute_mode_switch_target_window_size();
  const int target_w = target_size[0];
  const int target_h = target_size[1];
  const float target_aspect_ratio = std::max(compute_active_content_aspect_ratio(), 0.001F);

  // Keep WINDOW aspect lock consistent with the newly selected display mode.
  if (aspect_lock_mode_ == AspectLockMode::Window) {
    window_aspect_ratio_ = target_aspect_ratio;
  }

  if (is_fullscreen_) {
    // Keep the future windowed restore size in sync with mode changes done in fullscreen.
    windowed_size_before_fullscreen_ = target_size;
    handle_window_resize(true, true);
    return;
  }

  apply_window_size_and_relayout(target_w, target_h, true);
}

void Display::reinitialize_video_dimensions(const unsigned width, const unsigned height) {
  const int new_video_width = static_cast<int>(width);
  const int new_video_height = static_cast<int>(height);
  if (new_video_width <= 0 || new_video_height <= 0) {
    throw std::runtime_error("Video dimensions must be positive");
  }
  if (video_width_ == new_video_width && video_height_ == new_video_height) {
    return;
  }

  video_width_ = new_video_width;
  video_height_ = new_video_height;

  recreate_video_textures_for_current_mode();

  if (diff_buffer_ != nullptr) {
    delete[] diff_buffer_;
    diff_buffer_ = nullptr;
  }
  diff_buffer_ = new uint8_t[video_width_ * video_height_ * 3 * (use_10_bpc_ ? sizeof(uint16_t) : sizeof(uint8_t))];
  diff_planes_ = {diff_buffer_, nullptr, nullptr};
  diff_pitches_ = {video_width_ * 3 * (use_10_bpc_ ? sizeof(uint16_t) : sizeof(uint8_t)), 0, 0};

  if (left_buffer_ != nullptr) {
    delete[] left_buffer_;
    left_buffer_ = nullptr;
  }
  if (right_buffer_ != nullptr) {
    delete[] right_buffer_;
    right_buffer_ = nullptr;
  }
  left_planes_ = {nullptr, nullptr, nullptr};
  right_planes_ = {nullptr, nullptr, nullptr};

  move_offset_ = Vector2D((global_center_.x() - 0.5F) * static_cast<float>(video_width_), (global_center_.y() - 0.5F) * static_cast<float>(video_height_));

  // Force relayout because video dimensions changed even if window size did not.
  handle_window_resize(true, true);
  update_window_title_with_current_roi();
}

void Display::print_verbose_info() {
  const auto active_font_verbose_label = [this]() -> std::string { return ui_font_display_name(font_selection_); };

  std::cout << "Main program version:  " << version_with_mod() << std::endl;
  std::cout << "Video size:            " << video_width_ << "x" << video_height_ << std::endl;
  std::cout << "Video duration:        " << format_duration(duration_) << std::endl;
  std::cout << "Display mode:          " << mode_to_string(mode_) << std::endl;
  std::cout << "Fit to usable bounds:  " << std::boolalpha << fit_window_to_usable_bounds_ << std::endl;
  std::cout << "High-DPI allowed:      " << std::boolalpha << high_dpi_allowed_ << std::endl;
  std::cout << "UI font:               " << active_font_verbose_label() << std::endl;
  std::cout << "UI scale:              " << ui_scale_ << (ui_scale_auto_ ? " (auto)" : "") << std::endl;
  std::cout << "Aspect lock mode:      " << aspect_lock_mode_to_string(aspect_lock_mode_) << std::endl;
  std::cout << "Aspect view mode:      " << aspect_view_mode_to_string(aspect_view_mode_) << std::endl;
  std::cout << "Use 10 bpc:            " << std::boolalpha << use_10_bpc_ << std::endl;
  std::cout << "Fast input alignment:  " << std::boolalpha << fast_input_alignment_ << std::endl;
  std::cout << "Bilinear filtering:    " << std::boolalpha << bilinear_texture_filtering_ << std::endl;
  std::cout << "Conversion fit:        " << conversion_fit_to_string(conversion_fit_) << std::endl;
  std::cout << "Mouse whl sensitivity: " << wheel_sensitivity_ << std::endl;

  SDL_version sdl_linked_version;
  SDL_GetVersion(&sdl_linked_version);
  std::cout << "SDL version:           " << string_sprintf("%u.%u.%u", sdl_linked_version.major, sdl_linked_version.minor, sdl_linked_version.patch) << std::endl;

  const SDL_version* sdl_ttf_linked_version = TTF_Linked_Version();
  std::cout << "SDL_ttf version:       " << string_sprintf("%u.%u.%u", sdl_ttf_linked_version->major, sdl_ttf_linked_version->minor, sdl_ttf_linked_version->patch) << std::endl;

  SDL_RendererInfo info;
  SDL_GetRendererInfo(renderer_, &info);
  std::cout << "SDL renderer:          " << info.name << std::endl;

  int current_display_number = SDL_GetWindowDisplayIndex(window_);
  std::cout << "SDL display number:    " << current_display_number << (display_chosen_by_cursor_ ? " (opened on the display under the mouse cursor)" : "") << std::endl;

  SDL_DisplayMode desktop_display_mode;
  SDL_GetDesktopDisplayMode(current_display_number, &desktop_display_mode);
  std::cout << "SDL desktop size:      " << desktop_display_mode.w << "x" << desktop_display_mode.h << std::endl;

  std::cout << "SDL drawable size:     " << drawable_width_ << "x" << drawable_height_ << std::endl;
  std::cout << "SDL window size:       " << window_width_ << "x" << window_height_ << std::endl;

  auto stringify_format_and_bpp = [&](Uint32 pixel_format) -> std::string { return string_sprintf("%s (%d bpp)", SDL_GetPixelFormatName(pixel_format), SDL_BITSPERPIXEL(pixel_format)); };

  Uint32 window_pixel_format = SDL_GetWindowPixelFormat(window_);
  std::cout << "SDL window px format:  " << stringify_format_and_bpp(window_pixel_format) << std::endl;

  Uint32 video_pixel_format;
  SDL_QueryTexture(video_texture_linear_, &video_pixel_format, nullptr, nullptr, nullptr);
  std::cout << "SDL video px format:   " << stringify_format_and_bpp(video_pixel_format) << std::endl;

  std::cout << "FFmpeg version:        " << av_version_info() << std::endl;
  std::cout << "libavutil version:     " << format_libav_version(avutil_version()) << std::endl;
  std::cout << "libavcodec version:    " << format_libav_version(avcodec_version()) << std::endl;
  std::cout << "libavformat version:   " << format_libav_version(avformat_version()) << std::endl;
  std::cout << "libavfilter version:   " << format_libav_version(avfilter_version()) << std::endl;
  std::cout << "libswscale version:    " << format_libav_version(swscale_version()) << std::endl;
  std::cout << "libswresample version: " << format_libav_version(swresample_version()) << std::endl;
  std::cout << "libavcodec configuration: " << avcodec_configuration() << std::endl << std::endl;
}

void Display::clear_hud_text_caches() {
  for (auto& cache : hud_text_caches_) {
    cache.clear();
  }
}

const HudTextCache& Display::cached_hud_text(const HudLabel label, const std::string& text, const SDL_Color color) {
  HudTextCache& cache = hud_text_caches_[static_cast<size_t>(label)];
  cache.update(renderer_, small_font_, text, color);
  return cache;
}

void Display::rebuild_fonts() {
  static constexpr int MIN_SMALL_FONT_SIZE = 14;
  static constexpr int MAX_SMALL_FONT_SIZE = 64;
  static constexpr int MIN_BIG_FONT_SIZE = 20;
  static constexpr int MAX_BIG_FONT_SIZE = 96;

  const float scaled_font = font_scale_ * ui_scale_;
  const int small_font_size = clamp_range(static_cast<int>(std::lround(15.0F * scaled_font)), MIN_SMALL_FONT_SIZE, MAX_SMALL_FONT_SIZE);
  const int big_font_size = clamp_range(static_cast<int>(std::lround(22.0F * scaled_font)), MIN_BIG_FONT_SIZE, MAX_BIG_FONT_SIZE);
  const int transport_font_size = clamp_range(static_cast<int>(std::lround(12.0F * scaled_font)), 10, 48);

  TTF_FontPtr new_small{open_ui_font_at_size(font_selection_, small_font_size, "small text")};
  TTF_FontPtr new_large{open_ui_font_at_size(font_selection_, big_font_size, "large text")};
  TTF_FontPtr new_transport{open_ui_font_at_size(font_selection_, transport_font_size, "transport text")};
  TTF_FontPtr new_ui_transport{open_interface_font_at_size(font_selection_, transport_font_size, FontWeight::Regular, "interface text")};
  TTF_FontPtr new_ui_large{open_interface_font_at_size(font_selection_, big_font_size, FontWeight::Regular, "notification text")};

  // cached text textures are keyed by font
  release_transport_icon_textures();
  clear_temporary_text_textures();
  clear_text_texture_cache();
  clear_hud_text_caches();
  if (small_font_ != nullptr) {
    TTF_CloseFont(small_font_);
  }
  if (big_font_ != nullptr) {
    TTF_CloseFont(big_font_);
  }
  if (transport_font_ != nullptr) {
    TTF_CloseFont(transport_font_);
  }
  if (ui_transport_font_ != nullptr) {
    TTF_CloseFont(ui_transport_font_);
  }
  if (ui_big_font_ != nullptr) {
    TTF_CloseFont(ui_big_font_);
  }

  small_font_ = new_small.release();
  big_font_ = new_large.release();
  transport_font_ = new_transport.release();
  ui_transport_font_ = new_ui_transport.release();
  ui_big_font_ = new_ui_large.release();
  transport_label_width_font_ = nullptr;  // the label widths are measured with the interface font
}

void Display::warn_if_labels_not_drawable() {
  if (!pending_verbose_print_) {
    return;
  }

  const auto labels = hud_filename_labels(left_file_name_, right_file_name_, active_right_index_);
  TTF_FontPtr probe{open_ui_font_at_size(FontSelection{FontMode::SourceCodePro, {}}, 16, "probe")};
  const AutoFontLabelReport report = inspect_auto_font_labels(probe.get(), labels.first, labels.second);

  if (report.malformed_utf8) {
    std::cout << "WARNING: Malformed UTF-8 in filename label; drawing it with Source Code Pro (encoding is unchanged)." << std::endl;
  }
  if (report.missing_glyphs) {
    std::cout << "WARNING: Source Code Pro cannot draw some characters of the filename labels; pass a font file with --font to display them." << std::endl;
  }
}

void Display::rebuild_font_dependent_ui() {
  rebuild_fonts();
  update_hud_text_layout();
  rebuild_side_ui_textures();
  metadata_dirty_ = true;
}

void Display::update_hud_text_layout() {
  const int small_font_height = std::max(1, TTF_FontHeight(small_font_));
  const int outer_margin = std::max(8, static_cast<int>(std::lround(8.0F * font_scale_ * ui_scale_)));
  const int desired_line_spacing = std::max(small_font_height + double_border_extension_ + outer_margin / 2, static_cast<int>(std::lround(30.0F * font_scale_)));

  line1_y_ = outer_margin + border_extension_;
  line2_y_ = line1_y_ + desired_line_spacing;

  // Keep text clipping consistent with the current drawable width and left margin.
  if (mode_ != Mode::VStack) {
    max_text_width_ = drawable_width_ / 2 - double_border_extension_ - line1_y_;
  } else {
    max_text_width_ = drawable_width_ - double_border_extension_ - line1_y_;
  }
}

void Display::rebuild_side_ui_textures() {
  auto rebuild_side = [&](Side side, const std::string& label) {
    auto& ui = side_ui_[side.as_simple_index()];
    if (ui.text_texture != nullptr) {
      SDL_DestroyTexture(ui.text_texture);
      ui.text_texture = nullptr;
    }

    SDL_Surface* text_surface = render_text_with_fallback(label);
    ui.text_texture = create_texture_from_surface_counted(renderer_, text_surface);
    ui.text_width = text_surface->w;
    ui.text_height = text_surface->h;
    SDL_FreeSurface(text_surface);
  };

  side_ui_[LEFT.as_simple_index()].file_stem = strip_ffmpeg_patterns(get_file_stem(left_file_name_));
  side_ui_[RIGHT.as_simple_index()].file_stem = strip_ffmpeg_patterns(get_file_stem(right_file_name_));

  rebuild_side(LEFT, get_file_name_and_extension(left_file_name_));
  rebuild_side(RIGHT, format_right_file_label(left_file_name_, right_file_name_, active_right_index_ + 1));
}

void Display::clamp_overlay_offsets() {
  auto clamp_offset = [&](int& y_offset, const int total_height, const std::vector<SDL_Texture*>& textures) {
    const int min_offset = drawable_height_ - total_height - static_cast<int>(textures.size()) * HELP_TEXT_LINE_SPACING;
    y_offset = std::max(y_offset, min_offset);
    y_offset = std::min(y_offset, 0);
  };

  clamp_offset(metadata_y_offset_, metadata_total_height_, metadata_textures_);
}

Vector2D Display::video_layout_size() const {
  return Vector2D(static_cast<float>(video_width_) * ((mode_ == Mode::HStack) ? 2.0F : 1.0F), static_cast<float>(video_height_) * ((mode_ == Mode::VStack) ? 2.0F : 1.0F));
}

float Display::compute_content_aspect_ratio() const {
  const Vector2D layout = video_layout_size();
  return layout.x() / std::max(layout.y(), 1.0F);
}

float Display::compute_active_content_aspect_ratio() const {
  auto apply_mode_layout_multiplier = [&](const float single_frame_ratio) {
    if (mode_ == Mode::HStack) {
      return single_frame_ratio * 2.0F;
    }
    if (mode_ == Mode::VStack) {
      return single_frame_ratio * 0.5F;
    }
    return single_frame_ratio;
  };

  switch (aspect_view_mode_) {
    case AspectViewMode::Stretch:
      return static_cast<float>(std::max(window_width_, 1)) / static_cast<float>(std::max(window_height_, 1));
    case AspectViewMode::Preset16x9:
      return apply_mode_layout_multiplier(16.0F / 9.0F);
    case AspectViewMode::Preset4x3:
      return apply_mode_layout_multiplier(4.0F / 3.0F);
    case AspectViewMode::Preset1x1:
      return apply_mode_layout_multiplier(1.0F);
    case AspectViewMode::Dynamic:
      if (has_reference_display_aspect_ && reference_display_aspect_.den > 0) {
        return apply_mode_layout_multiplier(static_cast<float>(av_q2d(reference_display_aspect_)));
      }
      break;
    case AspectViewMode::Original:
    case AspectViewMode::Count:
    default:
      break;
  }

  return compute_content_aspect_ratio();
}

float Display::compute_aspect_lock_content_aspect_ratio() const {
  if (aspect_view_mode_ == AspectViewMode::Stretch) {
    return compute_content_aspect_ratio();
  }
  return compute_active_content_aspect_ratio();
}

int Display::compute_window_height_for_content_width(const int content_width, const float content_aspect_ratio) const {
  const int content_h = std::max(1, static_cast<int>(std::round(static_cast<float>(std::max(1, content_width)) / std::max(content_aspect_ratio, 0.001F))));
  return std::max(MIN_WINDOW_HEIGHT, content_h + transport_panel_height_window());
}

int Display::compute_window_width_for_content_height(const int window_height, const float content_aspect_ratio) const {
  const int content_h = std::max(1, window_height - transport_panel_height_window());
  return std::max(MIN_WINDOW_WIDTH, static_cast<int>(std::round(static_cast<float>(content_h) * std::max(content_aspect_ratio, 0.001F))));
}

float Display::compute_window_content_aspect_ratio(const int window_width, const int window_height) const {
  const int content_h = std::max(1, window_height - transport_panel_height_window());
  return static_cast<float>(std::max(1, window_width)) / static_cast<float>(content_h);
}

void Display::update_content_window_layout() {
  const int safe_window_w = std::max(1, window_width_);
  const int safe_window_h = std::max(1, window_height_ - transport_panel_height_window());

  content_window_ = SDL_Rect{0, 0, safe_window_w, safe_window_h};

  if (aspect_view_mode_ != AspectViewMode::Stretch) {
    const float content_aspect_ratio = std::max(compute_active_content_aspect_ratio(), 0.001F);
    const float window_aspect_ratio = static_cast<float>(safe_window_w) / static_cast<float>(safe_window_h);

    if (window_aspect_ratio > content_aspect_ratio) {
      content_window_.h = safe_window_h;
      content_window_.w = std::max(1, static_cast<int>(std::round(static_cast<float>(content_window_.h) * content_aspect_ratio)));
      content_window_.x = (safe_window_w - content_window_.w) / 2;
    } else {
      content_window_.w = safe_window_w;
      content_window_.h = std::max(1, static_cast<int>(std::round(static_cast<float>(content_window_.w) / content_aspect_ratio)));
      content_window_.y = (safe_window_h - content_window_.h) / 2;
    }
  }

  const float layout_w = static_cast<float>(std::max(1, video_width_)) * ((mode_ == Mode::HStack) ? 2.0F : 1.0F);
  const float layout_h = static_cast<float>(std::max(1, video_height_)) * ((mode_ == Mode::VStack) ? 2.0F : 1.0F);
  video_to_window_width_factor_ = layout_w / static_cast<float>(std::max(1, content_window_.w));
  video_to_window_height_factor_ = layout_h / static_cast<float>(std::max(1, content_window_.h));
}

void Display::handle_window_resize(const bool reset_forced_size_guard, const bool force_layout_refresh) {
  if (reset_forced_size_guard) {
    last_forced_window_size_ = {-1, -1};
  }

  int new_drawable_w = 0;
  int new_drawable_h = 0;
  int new_window_w = 0;
  int new_window_h = 0;

  // Query both logical window size and renderer output size since they can diverge (e.g. high-DPI).
  query_render_output_size(new_drawable_w, new_drawable_h);
  SDL_GetWindowSize(window_, &new_window_w, &new_window_h);
  if (new_drawable_w <= 0 || new_drawable_h <= 0 || new_window_w <= 0 || new_window_h <= 0) {
    return;
  }

  bool was_fullscreen = is_fullscreen_;
  is_fullscreen_ = detect_fullscreen_like_state();

  auto force_window_size = [&](int width, int height) {
    last_forced_window_size_ = {width, height};
    SDL_SetWindowSize(window_, width, height);
  };

  const bool skip_forced_size = (last_forced_window_size_[0] == new_window_w && last_forced_window_size_[1] == new_window_h);

  // Enforce minimum window size early to keep downstream math well-defined.
  if (!skip_forced_size && (new_window_w < MIN_WINDOW_WIDTH || new_window_h < MIN_WINDOW_HEIGHT)) {
    force_window_size(std::max(new_window_w, MIN_WINDOW_WIDTH), std::max(new_window_h, MIN_WINDOW_HEIGHT));
    return;
  }

  const bool window_size_changed = new_window_w != window_width_ || new_window_h != window_height_;
  const bool size_changed = new_drawable_w != drawable_width_ || new_drawable_h != drawable_height_ || window_size_changed;
  const float current_ui_density_scale = compute_ui_density_scale();
  const bool ui_density_changed = std::abs(current_ui_density_scale - font_scale_) > 0.01F;
  if (ui_density_changed && ui_scale_auto_) {
    // The window moved to a display with another DPI: the automatic UI scale follows, before the sizes below are computed from it.
    ui_scale_ = compute_auto_ui_scale();
  }

  // Moving to a screen with another DPI keeps the client size in pixels (SDL runs
  // without SDL_WINDOWS_DPI_SCALING, so the window and drawable sizes are both
  // physical). Scale the window by the DPI ratio so it keeps its apparent size,
  // and apply the aspect lock and the usable bounds in the same step. This must
  // run before the interactive aspect snap: the transport panel height already
  // follows the new DPI, so the snap would resize the window first and this
  // scaling was then skipped (100 % -> 175 % kept the physical size and a round
  // trip shrank the window).
  const Uint32 window_flags = SDL_GetWindowFlags(window_);
  const bool can_scale_window_for_dpi = !force_layout_refresh && ui_density_changed && !window_size_changed && !is_fullscreen_ && (window_flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED)) == 0 &&
                                        font_scale_ > 0.0F && current_ui_density_scale > 0.0F;
  if (can_scale_window_for_dpi) {
    const float scale_ratio = current_ui_density_scale / font_scale_;
    if (std::abs(scale_ratio - 1.0F) > 0.01F) {
      int target_w = std::max(MIN_WINDOW_WIDTH, static_cast<int>(std::lround(static_cast<float>(new_window_w) * scale_ratio)));
      int target_h = std::max(MIN_WINDOW_HEIGHT, static_cast<int>(std::lround(static_cast<float>(new_window_h) * scale_ratio)));

      const bool content_lock = aspect_lock_mode_ != AspectLockMode::Off && aspect_lock_mode_ != AspectLockMode::Window;
      const float lock_ratio = (aspect_lock_mode_ == AspectLockMode::Window) ? window_aspect_ratio_ : (content_lock ? compute_aspect_lock_content_aspect_ratio() : 0.0F);
      const float safe_lock_ratio = std::max(lock_ratio, 0.001F);
      const auto height_for_width = [&](const int w) {
        return content_lock ? compute_window_height_for_content_width(w, safe_lock_ratio) : std::max(MIN_WINDOW_HEIGHT, static_cast<int>(std::lround(static_cast<float>(w) / safe_lock_ratio)));
      };
      const auto width_for_height = [&](const int h) {
        return content_lock ? compute_window_width_for_content_height(h, safe_lock_ratio) : std::max(MIN_WINDOW_WIDTH, static_cast<int>(std::lround(static_cast<float>(h) * safe_lock_ratio)));
      };
      if (lock_ratio > 0.0F) {
        target_h = height_for_width(target_w);
      }

      int display_index = SDL_GetWindowDisplayIndex(window_);
      if (display_index < 0) {
        display_index = display_number_;
      }

      SDL_Rect bounds;
      const bool has_bounds = SDL_GetDisplayUsableBounds(display_index, &bounds) == 0;
      // The window size is the client area; keep the frame inside the usable area too.
      int border_top = 0;
      int border_left = 0;
      int border_bottom = 0;
      int border_right = 0;
      if (SDL_GetWindowBordersSize(window_, &border_top, &border_left, &border_bottom, &border_right) != 0) {
        border_top = border_left = border_bottom = border_right = 0;
      }
      if (has_bounds) {
        const int max_w = std::max(MIN_WINDOW_WIDTH, bounds.w - border_left - border_right);
        const int max_h = std::max(MIN_WINDOW_HEIGHT, bounds.h - border_top - border_bottom);
        if (target_w > max_w || target_h > max_h) {
          if (lock_ratio > 0.0F) {
            if (target_h > max_h) {
              target_h = max_h;
              target_w = width_for_height(target_h);
            }
            if (target_w > max_w) {
              target_w = max_w;
              target_h = height_for_width(target_w);
            }
          } else {
            const float fit = std::min(static_cast<float>(max_w) / static_cast<float>(std::max(1, target_w)), static_cast<float>(max_h) / static_cast<float>(std::max(1, target_h)));
            target_w = std::max(MIN_WINDOW_WIDTH, static_cast<int>(std::lround(static_cast<float>(target_w) * fit)));
            target_h = std::max(MIN_WINDOW_HEIGHT, static_cast<int>(std::lround(static_cast<float>(target_h) * fit)));
          }
        }
        target_w = std::min(target_w, max_w);
        target_h = std::min(target_h, max_h);
      }

      if (target_w != new_window_w || target_h != new_window_h) {
        force_window_size(target_w, target_h);
        if (has_bounds) {
          // A larger window can now overlap the taskbar or the screen edge: move it back inside.
          int window_x = 0;
          int window_y = 0;
          SDL_GetWindowPosition(window_, &window_x, &window_y);
          const int clamped_x = std::max(bounds.x + border_left, std::min(window_x, bounds.x + bounds.w - border_right - target_w));
          const int clamped_y = std::max(bounds.y + border_top, std::min(window_y, bounds.y + bounds.h - border_bottom - target_h));
          if (clamped_x != window_x || clamped_y != window_y) {
            SDL_SetWindowPosition(window_, clamped_x, clamped_y);
          }
        }
        return;
      }
    }
  }

  // If aspect-ratio locking is enabled, snap interactive resizes to the selected ratio.
  // Programmatic relayouts (startup sizing, script-provided window sizes, mode
  // switches, crop/filter dimension refreshes) already pass an intentional size.
  const bool allow_interactive_aspect_snap = !reset_forced_size_guard;
  if (allow_interactive_aspect_snap && !skip_forced_size && !is_fullscreen_ && aspect_lock_mode_ != AspectLockMode::Off) {
    const float target_aspect_ratio = (aspect_lock_mode_ == AspectLockMode::Window) ? window_aspect_ratio_ : compute_aspect_lock_content_aspect_ratio();
    const float safe_target_aspect_ratio = std::max(target_aspect_ratio, 0.001F);
    const float current_ratio = (aspect_lock_mode_ == AspectLockMode::Window) ? static_cast<float>(new_window_w) / static_cast<float>(new_window_h) : compute_window_content_aspect_ratio(new_window_w, new_window_h);
    if (std::abs(current_ratio - safe_target_aspect_ratio) > 0.001F) {
      int target_w = new_window_w;
      int target_h = new_window_h;

      if (current_ratio > safe_target_aspect_ratio) {
        target_w = (aspect_lock_mode_ == AspectLockMode::Window) ? static_cast<int>(std::round(new_window_h * safe_target_aspect_ratio)) : compute_window_width_for_content_height(new_window_h, safe_target_aspect_ratio);
        if (target_w < MIN_WINDOW_WIDTH) {
          target_w = MIN_WINDOW_WIDTH;
          target_h = (aspect_lock_mode_ == AspectLockMode::Window) ? std::max(MIN_WINDOW_HEIGHT, static_cast<int>(std::round(static_cast<float>(target_w) / safe_target_aspect_ratio))) : compute_window_height_for_content_width(target_w, safe_target_aspect_ratio);
        }
      } else {
        target_h = (aspect_lock_mode_ == AspectLockMode::Window) ? static_cast<int>(std::round(new_window_w / safe_target_aspect_ratio)) : compute_window_height_for_content_width(new_window_w, safe_target_aspect_ratio);
        if (target_h < MIN_WINDOW_HEIGHT) {
          target_h = MIN_WINDOW_HEIGHT;
          target_w = (aspect_lock_mode_ == AspectLockMode::Window) ? std::max(MIN_WINDOW_WIDTH, static_cast<int>(std::round(static_cast<float>(target_h) * safe_target_aspect_ratio))) : compute_window_width_for_content_height(target_h, safe_target_aspect_ratio);
        }
      }

      if (target_w != new_window_w || target_h != new_window_h) {
        force_window_size(target_w, target_h);
        return;
      }
    }
  }

  // Ignore invalid sizes (can occur during platform-specific resize transitions).
  if (new_drawable_w <= 0 || new_drawable_h <= 0 || new_window_w <= 0 || new_window_h <= 0) {
    return;
  }

  // No size or DPI change means we can skip the expensive rebuilds below.
  if (!force_layout_refresh && !size_changed && !ui_density_changed) {
    return;
  }

  drawable_width_ = new_drawable_w;
  drawable_height_ = new_drawable_h;
  window_width_ = new_window_w;
  window_height_ = new_window_h;

  drawable_to_window_width_factor_ = static_cast<float>(drawable_width_) / static_cast<float>(window_width_);
  drawable_to_window_height_factor_ = static_cast<float>(drawable_height_) / static_cast<float>(window_height_);
  update_content_window_layout();

  font_scale_ = compute_ui_density_scale();

  border_extension_ = 3 * font_scale_;
  double_border_extension_ = border_extension_ * 2;

  // Rebuild cached UI assets that are size-dependent (fonts, help, metadata, labels).
  rebuild_font_dependent_ui();

  // Clamp overlay scroll positions to the new size and refresh ROI-dependent title.
  clamp_overlay_offsets();
  update_window_title_with_current_roi();

  // Trigger a synthetic no-op mouse move after fullscreen transitions to force
  // slider/UI refresh without requiring physical mouse movement.
  if (was_fullscreen != is_fullscreen_) {
    int global_mouse_x = 0;
    int global_mouse_y = 0;
    SDL_GetGlobalMouseState(&global_mouse_x, &global_mouse_y);
    SDL_WarpMouseGlobal(global_mouse_x, global_mouse_y);

    set_pending_message(string_sprintf("Fullscreen mode set to '%s'", is_fullscreen_ ? "ON" : "OFF"));
  }
}

void Display::convert_to_packed_10_bpc(std::array<uint8_t*, 3> in_planes, std::array<size_t, 3> in_pitches, std::array<uint32_t*, 3> out_planes, std::array<size_t, 3> out_pitches, const SDL_Rect& roi, const bool input_is_packed_10) {
  row_workers_.run_dynamic(
      roi.h,
      [=](const int start_row, const int end_row) {
        uint16_t* p_in = reinterpret_cast<uint16_t*>(in_planes[0] + roi.x * 6 + in_pitches[0] * (roi.y + start_row));
        uint32_t* p_out = out_planes[0] + roi.x + out_pitches[0] * (roi.y + start_row) / sizeof(uint32_t);

        for (int y = start_row; y < end_row; y++) {
          for (int in_x = 0, out_x = 0; out_x < roi.w; in_x += 3, out_x++) {
            // RGB48 input is rounded to 10 bits; the difference plane already holds 10-bit values packed with << 6
            const uint32_t r = input_is_packed_10 ? (p_in[in_x] >> 6) : rgb48_to_10_bpc(p_in[in_x]);
            const uint32_t g = input_is_packed_10 ? (p_in[in_x + 1] >> 6) : rgb48_to_10_bpc(p_in[in_x + 1]);
            const uint32_t b = input_is_packed_10 ? (p_in[in_x + 2] >> 6) : rgb48_to_10_bpc(p_in[in_x + 2]);

            p_out[out_x] = (3u << 30) | (r << 20) | (g << 10) | b;
          }

          p_in += in_pitches[0] / sizeof(uint16_t);
          p_out += out_pitches[0] / sizeof(uint32_t);
        }
      },
      suggest_block_rows_by_bytes(roi.w, roi.h, sizeof(uint16_t), 3));
}

template <int Bpc>
inline void process_difference_scanline(const typename BitDepthTraits<Bpc>::P* plane_left,
                                        const typename BitDepthTraits<Bpc>::P* plane_right,
                                        typename BitDepthTraits<Bpc>::P* plane_difference,
                                        const int pixels,
                                        const Display::DiffMode mode,
                                        const bool luma_only,
                                        const std::vector<uint32_t>& mag_u,
                                        const std::vector<uint32_t>& mag_s) {
  using T = BitDepthTraits<Bpc>;
  constexpr uint32_t MAX = T::MaxCode;
  constexpr uint32_t MID = MAX >> 1;

  auto load = [](typename T::P v) -> int { return T::load(v); };

  for (int i = 0; i < pixels; i++) {
    const int idx = i * 3;
    const int rl = load(plane_left[idx]), gl = load(plane_left[idx + 1]), bl = load(plane_left[idx + 2]);
    const int rr = load(plane_right[idx]), gr = load(plane_right[idx + 1]), br = load(plane_right[idx + 2]);

    if (mode == Display::DiffMode::LegacyAbs) {
      // Original: per-channel abs * AMPLIFICATION, clamped to bit depth
      constexpr int AMPLIFICATION = 2;

      if (luma_only) {
        const int dl = luma709(rl, gl, bl) - luma709(rr, gr, br);
        const uint32_t Y = clamp_u32(std::abs(dl) * AMPLIFICATION, MAX);
        auto y_p = T::from10(Y);

        plane_difference[idx] = y_p;
        plane_difference[idx + 1] = y_p;
        plane_difference[idx + 2] = y_p;
      } else {
        const uint32_t R = clamp_u32(std::abs(rl - rr) * AMPLIFICATION, MAX);
        const uint32_t G = clamp_u32(std::abs(gl - gr) * AMPLIFICATION, MAX);
        const uint32_t B = clamp_u32(std::abs(bl - br) * AMPLIFICATION, MAX);

        plane_difference[idx + 0] = T::from10(R);
        plane_difference[idx + 1] = T::from10(G);
        plane_difference[idx + 2] = T::from10(B);
      }
      continue;
    }

    // Adaptive mapping with optional sign and luma-only
    if (luma_only) {
      const int dl = luma709(rl, gl, bl) - luma709(rr, gr, br);
      const uint32_t a = (uint32_t)std::min<int>(MAX, std::abs(dl));

      if (mode == Display::DiffMode::SignedDiverging) {
        const uint32_t m = mag_s[a];
        const uint32_t Y = (dl >= 0) ? (MID + m) : (MID - m);
        auto y_p = T::from10(Y);
        plane_difference[idx + 0] = plane_difference[idx + 1] = plane_difference[idx + 2] = y_p;
      } else {
        const uint32_t Y = mag_u[a];
        auto y_p = T::from10(Y);
        plane_difference[idx + 0] = plane_difference[idx + 1] = plane_difference[idx + 2] = y_p;
      }
    } else {
      const int dr = rl - rr, dg = gl - gr, db = bl - br;

      if (mode == Display::DiffMode::SignedDiverging) {
        const uint32_t ar = (uint32_t)std::min<int>(MAX, std::abs(dr));
        const uint32_t ag = (uint32_t)std::min<int>(MAX, std::abs(dg));
        const uint32_t ab = (uint32_t)std::min<int>(MAX, std::abs(db));

        plane_difference[idx + 0] = T::from10(dr >= 0 ? (MID + mag_s[ar]) : (MID - mag_s[ar]));
        plane_difference[idx + 1] = T::from10(dg >= 0 ? (MID + mag_s[ag]) : (MID - mag_s[ag]));
        plane_difference[idx + 2] = T::from10(db >= 0 ? (MID + mag_s[ab]) : (MID - mag_s[ab]));
      } else {
        const uint32_t ar = (uint32_t)std::min<int>(MAX, std::abs(dr));
        const uint32_t ag = (uint32_t)std::min<int>(MAX, std::abs(dg));
        const uint32_t ab = (uint32_t)std::min<int>(MAX, std::abs(db));

        plane_difference[idx + 0] = T::from10(mag_u[ar]);
        plane_difference[idx + 1] = T::from10(mag_u[ag]);
        plane_difference[idx + 2] = T::from10(mag_u[ab]);
      }
    }
  }
}

template <int Bpc>
float Display::calculate_frame_p99(const typename BitDepthTraits<Bpc>::P* plane_left, const typename BitDepthTraits<Bpc>::P* plane_right, const size_t pitch_left, const size_t pitch_right, const int width_right) const {
  PerfScopedTimer timer("display.diff_p99_us");
  using T = BitDepthTraits<Bpc>;
  static_assert(Bpc == 8 || Bpc == 10, "Bpc must be 8 or 10");
  constexpr int CHANNELS = 3;

  const size_t stride_l = pitch_left / sizeof(typename T::P);
  const size_t stride_r = pitch_right / sizeof(typename T::P);

  const int bins = static_cast<int>(T::MaxCode) + 1;
  const int num_threads = row_workers_.size();

  std::vector<std::vector<uint32_t>> thread_histograms(num_threads, std::vector<uint32_t>(bins, 0u));

  // Use RowWorkers to compute histograms for different row ranges
  auto histograms_ptr = std::make_shared<std::vector<std::vector<uint32_t>>>(std::move(thread_histograms));

  row_workers_.run_dynamic_indexed(
      video_height_,
      [=](const int start_row, const int end_row, const int worker_index) {
        auto& hist = (*histograms_ptr)[worker_index];

        for (int y = start_row; y < end_row; y++) {
          const typename T::P* row_l = plane_left + y * stride_l;
          const typename T::P* row_r = plane_right + y * stride_r;

          for (int x = 0; x < width_right; x++) {
            const int idx = x * CHANNELS;

            const int rl = T::load(row_l[idx + 0]);
            const int gl = T::load(row_l[idx + 1]);
            const int bl = T::load(row_l[idx + 2]);

            const int rr = T::load(row_r[idx + 0]);
            const int gr = T::load(row_r[idx + 1]);
            const int br = T::load(row_r[idx + 2]);

            int d;
            if (diff_luma_only_) {
              const int yl = luma709(rl, gl, bl);
              const int yr = luma709(rr, gr, br);
              d = std::abs(yl - yr);
            } else {
              const int dr = std::abs(rl - rr);
              const int dg = std::abs(gl - gr);
              const int db = std::abs(bl - br);
              d = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
            }

            const int bin = clamp_range(d, 0, bins - 1);
            hist[static_cast<size_t>(bin)]++;
          }
        }
      },
      suggest_block_rows_by_bytes(video_width_, video_height_, sizeof(typename BitDepthTraits<Bpc>::P), 3));

  // Merge histograms
  std::vector<uint32_t> hist(bins, 0u);
  for (const auto& thread_hist : *histograms_ptr) {
    for (size_t i = 0; i < bins; ++i) {
      hist[i] += thread_hist[i];
    }
  }

  // Sum of histogram counts
  uint64_t total = std::accumulate(hist.begin(), hist.end(), 0);

  if (total == 0) {
    return 1.f;
  }

  // Linear-interpolated 99th percentile
  const double target_f = 0.99 * (double)(total - 1);
  const uint64_t r0 = (uint64_t)std::floor(target_f);
  const uint64_t r1 = (uint64_t)std::ceil(target_f);
  const double frac = target_f - (double)r0;

  int v0 = bins - 1, v1 = bins - 1;
  uint64_t acc = 0;

  // Find the values at ranks r0 and r1
  for (int k = 0; k < bins; k++) {
    const uint64_t next = acc + hist[static_cast<size_t>(k)];
    if (acc <= r0 && r0 < next) {
      v0 = k;
    }
    if (acc <= r1 && r1 < next) {
      v1 = k;
      break;
    }
    acc = next;
  }

  const float p = (float)v0 + frac * (float)(v1 - v0);
  return p;
}

std::pair<std::vector<uint32_t>, std::vector<uint32_t>> make_diff_lut(uint32_t max_code, Display::DiffMode mode, uint32_t scale_max) {
  std::vector<uint32_t> mag_u(max_code + 1);
  std::vector<uint32_t> mag_s(max_code + 1);

  if (mode != Display::DiffMode::LegacyAbs) {
    if (scale_max == 0) {
      scale_max = 1;
    }

    const uint32_t MID = max_code >> 1;
    const uint32_t Q = 16;
    const uint32_t ONE_Q = 1u << Q;
    const uint64_t HALF = uint64_t(1) << (Q - 1);

    for (uint32_t a = 0; a <= max_code; a++) {
      // x_q = clamp(a/scale, 0..1) in Q16
      uint32_t x_q = (uint32_t)std::min<uint64_t>(ONE_Q, ((uint64_t)a << Q) / scale_max);

      // map_unit(x): Linear / Sqrt (SignedDiverging uses sqrt magnitude)
      uint32_t y_q;
      switch (mode) {
        case Display::DiffMode::AbsLinear:
          y_q = x_q;
          break;
        case Display::DiffMode::AbsSqrt:
        case Display::DiffMode::SignedDiverging: {
          const double x = double(x_q) / double(ONE_Q);
          const double y = std::sqrt(x);
          y_q = (uint32_t)std::llround(y * double(ONE_Q));
          break;
        }
        default:  // LegacyAbs not expected here; fall back to linear
          y_q = x_q;
          break;
      }

      // Scale back to code domain with Q16 rounding
      mag_u[a] = (uint32_t)(((uint64_t)y_q * max_code + HALF) >> Q);  // [0..MAX]
      mag_s[a] = (uint32_t)(((uint64_t)y_q * MID + HALF) >> Q);       // [0..MID]
    }
  }

  return std::pair<std::vector<uint32_t>, std::vector<uint32_t>>(std::move(mag_u), std::move(mag_s));
};

template <int Bpc>
void Display::process_difference_planes(const typename BitDepthTraits<Bpc>::P* plane_left0,
                                        const typename BitDepthTraits<Bpc>::P* plane_right0,
                                        typename BitDepthTraits<Bpc>::P* plane_difference0,
                                        const size_t pitch_left,
                                        const size_t pitch_right,
                                        const size_t pitch_difference,
                                        const int width_right,
                                        const float diff_max) const {
  PerfScopedTimer timer("display.diff_process_us");
  using T = BitDepthTraits<Bpc>;
  constexpr uint32_t MAX = T::MaxCode;

  const float scale_max = (diff_mode_ == Display::DiffMode::LegacyAbs) ? -1.f : clamp_range(diff_max, 4.f, (float)MAX);

  // Integerize/clip scale once
  const uint32_t scale_max_i = (uint32_t)std::max<double>(1.0, std::min<double>(double(MAX), std::round(std::fabs(scale_max))));

  // Build LUTs (only for adaptive mapping)
  auto luts = make_diff_lut(MAX, diff_mode_, scale_max_i);
  const std::vector<uint32_t> mag_u = std::move(luts.first);
  const std::vector<uint32_t> mag_s = std::move(luts.second);

  row_workers_.run_dynamic(
      video_height_,
      [=](const int start_row, const int end_row) {
        auto plane_left = plane_left0 + start_row * (pitch_left / sizeof(typename T::P));
        auto plane_right = plane_right0 + start_row * (pitch_right / sizeof(typename T::P));
        auto plane_difference = plane_difference0 + start_row * (pitch_difference / sizeof(typename T::P));

        for (int y = start_row; y < end_row; y++) {
          process_difference_scanline<Bpc>(plane_left, plane_right, plane_difference, width_right, diff_mode_, diff_luma_only_, mag_u, mag_s);
          plane_left += pitch_left / sizeof(typename T::P);
          plane_right += pitch_right / sizeof(typename T::P);
          plane_difference += pitch_difference / sizeof(typename T::P);
        }
      },
      suggest_block_rows_by_bytes(video_width_, video_height_, sizeof(typename BitDepthTraits<Bpc>::P), 3));
}

void Display::update_difference(std::array<uint8_t*, 3> planes_left, std::array<size_t, 3> pitches_left, std::array<uint8_t*, 3> planes_right, std::array<size_t, 3> pitches_right, int split_x) {
  PerfScopedTimer timer("display.update_difference_us");
  constexpr int CHANNELS = 3;

  const int width_right = (video_width_ - split_x);
  if (width_right <= 0) {
    return;
  }

  const bool update_frame_max = diff_mode_ != DiffMode::LegacyAbs;
  float frame_max = 1.f;

  // row starts after split_x pixels, i.e., split_x * 3 samples
  if (use_10_bpc_) {
    auto plane_left0 = reinterpret_cast<uint16_t*>(planes_left[0]) + split_x * CHANNELS;
    auto plane_right0 = reinterpret_cast<uint16_t*>(planes_right[0]) + split_x * CHANNELS;
    auto plane_difference0 = reinterpret_cast<uint16_t*>(diff_planes_[0]) + split_x * CHANNELS;

    if (update_frame_max) {
      frame_max = calculate_frame_p99<10>(plane_left0, plane_right0, pitches_left[0], pitches_right[0], width_right);
    }

    process_difference_planes<10>(plane_left0, plane_right0, plane_difference0, pitches_left[0], pitches_right[0], diff_pitches_[0], width_right, frame_max);
  } else {
    auto plane_left0 = planes_left[0] + split_x * CHANNELS;
    auto plane_right0 = planes_right[0] + split_x * CHANNELS;
    auto plane_difference0 = diff_planes_[0] + split_x * CHANNELS;

    if (update_frame_max) {
      frame_max = calculate_frame_p99<8>(plane_left0, plane_right0, pitches_left[0], pitches_right[0], width_right);
    }

    process_difference_planes<8>(plane_left0, plane_right0, plane_difference0, pitches_left[0], pitches_right[0], diff_pitches_[0], width_right, frame_max);
  }
}

void write_png(const AVFrame* frame, const std::string& filename, std::atomic_bool& error_occurred) {
  try {
    PngSaver::save(frame, filename);
  } catch (const PngSaver::IOException& e) {
    std::cerr << "Error saving video PNG image to file: " << filename << std::endl;
    error_occurred = true;
  } catch (const std::runtime_error& e) {
    std::cerr << "Unexpected while error saving PNG: " << e.what() << std::endl;
    error_occurred = true;
  }
};

void Display::save_image_frames(const AVFrame* left_frame, const AVFrame* right_frame) {
  std::atomic_bool error_occurred(false);

  const auto create_onscreen_display_avframe = [&]() -> AVFramePtr {
    const size_t pitch = use_10_bpc_ ? drawable_width_ * 3 * sizeof(uint16_t) : drawable_width_ * 3;
    uint8_t* pixels = reinterpret_cast<uint8_t*>(av_malloc(pitch * drawable_height_));

    if (use_10_bpc_) {
      const size_t temp_pitch = drawable_width_ * sizeof(uint32_t);
      std::vector<uint8_t> temp_pixels(temp_pitch * drawable_height_);

      SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_ARGB2101010, temp_pixels.data(), temp_pitch);

      const uint32_t* src = reinterpret_cast<const uint32_t*>(temp_pixels.data());
      uint16_t* dest = reinterpret_cast<uint16_t*>(pixels);

      for (int i = 0; i < drawable_width_ * drawable_height_; i++) {
        const uint32_t argb = *(src++);
        const uint32_t r10 = (argb >> 20) & 0x3FF;
        const uint32_t g10 = (argb >> 10) & 0x3FF;
        const uint32_t b10 = argb & 0x3FF;

        *(dest++) = static_cast<uint16_t>(expand_10_bpc_to_16_bit(r10));
        *(dest++) = static_cast<uint16_t>(expand_10_bpc_to_16_bit(g10));
        *(dest++) = static_cast<uint16_t>(expand_10_bpc_to_16_bit(b10));
      }
    } else {
      SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_RGB24, pixels, pitch);
    }

    AVFrame* renderer_frame = av_frame_alloc();
    renderer_frame->format = use_10_bpc_ ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24;
    renderer_frame->width = drawable_width_;
    renderer_frame->height = drawable_height_;
    renderer_frame->data[0] = pixels;
    renderer_frame->linesize[0] = pitch;

    return AVFramePtr(renderer_frame, frame_deleter);
  };

  const auto osd_frame = create_onscreen_display_avframe();

  const std::string& left_stem = side_ui_[displayed_left_side_.as_simple_index()].file_stem;
  const std::string& right_stem = side_ui_[displayed_right_side_.as_simple_index()].file_stem;
  const bool stems_equal = (left_stem == right_stem);
  const std::string left_filename = string_sprintf("%s%s_%04d.png", left_stem.c_str(), stems_equal ? "_left" : "", saved_image_number_);
  const std::string right_filename = string_sprintf("%s%s_%04d.png", right_stem.c_str(), stems_equal ? "_right" : "", saved_image_number_);
  const std::string osd_filename = string_sprintf("%s_%s_osd_%04d.png", left_stem.c_str(), right_stem.c_str(), saved_image_number_);

  auto save_frame = [&](const AVFrame* frame, const std::string& filename) { return write_png(frame, filename, error_occurred); };

  std::thread save_left_frame_thread(save_frame, left_frame, left_filename);
  std::thread save_right_frame_thread(save_frame, right_frame, right_filename);
  std::thread save_osd_frame_thread(save_frame, osd_frame.get(), osd_filename);

  save_left_frame_thread.join();
  save_right_frame_thread.join();
  save_osd_frame_thread.join();

  if (!error_occurred) {
    notify_user(string_sprintf("Saved %s, %s and %s", left_filename.c_str(), right_filename.c_str(), osd_filename.c_str()));

    saved_image_number_++;
  }
}

void Display::render_text(const int x, const int y, SDL_Texture* texture, const int texture_width, const int texture_height, const int border_extension, const bool left_adjust) {
  // compute clip amount which ensures the filename does not extend more than half the display width
  const int clip_amount = std::max((texture_width + double_border_extension_) - max_text_width_, 0);
  const int gradient_amount = std::min(clip_amount, 24);

  SDL_Rect fill_rect = {x - border_extension + gradient_amount, y - border_extension, texture_width + double_border_extension_ - clip_amount - gradient_amount, texture_height + double_border_extension_};

  SDL_Rect src_rect = {clip_amount + gradient_amount, 0, texture_width - clip_amount - gradient_amount, texture_height};
  SDL_Rect text_rect = {x + gradient_amount, y, texture_width - clip_amount - gradient_amount, texture_height};

  if (!left_adjust && (mode_ != Mode::VStack)) {
    fill_rect.x += clip_amount;
    text_rect.x += clip_amount;
  }

  SDL_RenderFillRect(renderer_, &fill_rect);
  SDL_RenderCopy(renderer_, texture, &src_rect, &text_rect);

  // render gradient
  if (gradient_amount > 0) {
    Uint8 draw_color_r;
    Uint8 draw_color_g;
    Uint8 draw_color_b;
    Uint8 draw_color_a;
    Uint8 alpha_mod;

    SDL_GetRenderDrawColor(renderer_, &draw_color_r, &draw_color_g, &draw_color_b, &draw_color_a);
    SDL_GetTextureAlphaMod(texture, &alpha_mod);

    fill_rect.x--;
    fill_rect.w = 1;

    src_rect.x--;
    src_rect.w = 1;
    text_rect.x--;
    text_rect.w = 1;

    for (int i = (gradient_amount - 1); i >= 0; i--, fill_rect.x--, src_rect.x--, text_rect.x--) {
      SDL_SetRenderDrawColor(renderer_, draw_color_r, draw_color_g, draw_color_b, draw_color_a * i / gradient_amount);
      SDL_RenderFillRect(renderer_, &fill_rect);

      SDL_SetTextureAlphaMod(texture, alpha_mod * i / gradient_amount);
      SDL_RenderCopy(renderer_, texture, &src_rect, &text_rect);
    }

    // reset
    SDL_SetRenderDrawColor(renderer_, draw_color_r, draw_color_g, draw_color_b, draw_color_a);
    SDL_SetTextureAlphaMod(texture, alpha_mod);
  }
}

void Display::render_progress_dots(const float position, const float progress, const bool is_top) {
  if (duration_ > 0) {
    const float dot_size = 2.f;

    const int dot_width = std::max(1, static_cast<int>(std::round(drawable_to_window_width_factor_ * dot_size)));
    const int dot_height = std::max(1, static_cast<int>(std::round(drawable_to_window_height_factor_ * dot_size)));

    const int y_offset = is_top ? 1 : drawable_height_ - 1 - dot_height;

    const int x_position = std::round(position * drawable_width_ / duration_);
    const int x_progress = std::round(progress * drawable_width_ / duration_);

    if (dot_height == 1 || !batch_progress_dots_) {
      // Preserve original rasterization for degenerate or driver-rendered lines.
      for (int x = 0; x < x_position; ++x) {
        if (x % (2 * dot_width) < dot_width) {
          SDL_SetRenderDrawColor(renderer_, POSITION_COLOR.r, POSITION_COLOR.g, POSITION_COLOR.b, BACKGROUND_ALPHA * 3 / 2);
        } else {
          SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA);
        }
        SDL_RenderDrawLine(renderer_, x, y_offset, x, y_offset + dot_height - 1);
      }
    } else {
      progress_dots::build_rects(x_position, drawable_width_, dot_width, dot_height, y_offset, progress_bright_rects_, progress_dark_rects_);
      if (!progress_bright_rects_.empty()) {
        SDL_SetRenderDrawColor(renderer_, POSITION_COLOR.r, POSITION_COLOR.g, POSITION_COLOR.b, BACKGROUND_ALPHA * 3 / 2);
        SDL_RenderFillRects(renderer_, progress_bright_rects_.data(), static_cast<int>(progress_bright_rects_.size()));
      }
      if (!progress_dark_rects_.empty()) {
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA);
        SDL_RenderFillRects(renderer_, progress_dark_rects_.data(), static_cast<int>(progress_dark_rects_.size()));
      }
    }

    // draw current frame
    SDL_SetRenderDrawColor(renderer_, POSITION_COLOR.r, POSITION_COLOR.g, POSITION_COLOR.b, BACKGROUND_ALPHA * 2);

    const SDL_Rect current_frame = {x_position, is_top ? y_offset : y_offset - dot_height, x_progress - x_position, dot_height * 2};
    SDL_RenderDrawRect(renderer_, &current_frame);
  }
}

bool Display::is_transport_visible() const {
  return show_hud_;
}

int Display::transport_panel_height_window() const {
  if (!is_transport_visible()) {
    return 0;
  }

  const float drawable_scale_y = std::max(0.001F, drawable_to_window_height_factor_);
  const float panel_scale = std::max(1.0F, compute_ui_density_scale() * ui_scale_);
  const int panel_height_drawable = std::max(56, static_cast<int>(std::lround(static_cast<float>(TRANSPORT_PANEL_BASE_HEIGHT) * panel_scale)));
  return std::max(1, static_cast<int>(std::lround(static_cast<float>(panel_height_drawable) / drawable_scale_y)));
}

SDL_Rect Display::transport_panel_rect_drawable() const {
  const int panel_h = std::max(0, static_cast<int>(std::lround(static_cast<float>(transport_panel_height_window()) * drawable_to_window_height_factor_)));
  return {0, std::max(0, drawable_height_ - panel_h), drawable_width_, panel_h};
}

SDL_Rect Display::transport_timeline_rect_drawable() const {
  const SDL_Rect panel = transport_panel_rect_drawable();
  const float scale = std::max(1.0F, font_scale_ * ui_scale_);
  const int margin_x = std::max(10, static_cast<int>(std::lround(12.0F * scale)));
  const int track_h = std::max(10, static_cast<int>(std::lround(12.0F * scale)));
  const int track_y = panel.y + std::max(7, static_cast<int>(std::lround(8.0F * scale)));
  return {margin_x, track_y, std::max(1, panel.w - margin_x * 2), track_h};
}

SDL_Rect Display::transport_timeline_hit_rect_drawable() const {
  const SDL_Rect track = transport_timeline_rect_drawable();
  const float scale = std::max(1.0F, font_scale_ * ui_scale_);
  const int pad_y = std::max(9, static_cast<int>(std::lround(13.0F * scale)));
  return {track.x, std::max(0, track.y - pad_y), track.w, track.h + pad_y * 2};
}

int Display::transport_content_bottom_drawable() const {
  return is_transport_visible() ? transport_panel_rect_drawable().y : drawable_height_;
}

bool Display::window_point_in_drawable_rect(const int window_x, const int window_y, const SDL_Rect& rect) const {
  const int drawable_x = static_cast<int>(std::lround(static_cast<float>(window_x) * drawable_to_window_width_factor_));
  const int drawable_y = static_cast<int>(std::lround(static_cast<float>(window_y) * drawable_to_window_height_factor_));
  return drawable_x >= rect.x && drawable_x < rect.x + rect.w && drawable_y >= rect.y && drawable_y < rect.y + rect.h;
}

float Display::transport_seek_fraction_from_window_x(const int window_x) const {
  const SDL_Rect track = transport_timeline_rect_drawable();
  const float drawable_x = static_cast<float>(window_x) * drawable_to_window_width_factor_;
  return clamp_range((drawable_x - static_cast<float>(track.x)) / static_cast<float>(std::max(1, track.w)), 0.0F, 1.0F);
}

void Display::layout_transport_buttons(std::vector<TransportButton>& buttons) const {
  buttons.clear();
  if (!is_transport_visible()) {
    return;
  }

  const SDL_Rect panel = transport_panel_rect_drawable();
  const float scale = std::max(1.0F, font_scale_ * ui_scale_);
  const int margin_x = std::max(10, static_cast<int>(std::lround(12.0F * scale)));
  const int gap = std::max(5, static_cast<int>(std::lround(7.0F * scale)));
  const int button_h = std::max(24, static_cast<int>(std::lround(27.0F * scale)));
  const int button_y = panel.y + std::max(30, static_cast<int>(std::lround(34.0F * scale)));

  auto command_tooltip = [](const TransportCommand command) {
    switch (command) {
      case TransportCommand::PlayPause:
        return "Play or pause playback.";
      case TransportCommand::Play:
        return "Play playback.";
      case TransportCommand::PlayBackward:
        return "Play backward through buffered frames.";
      case TransportCommand::Pause:
        return "Pause playback.";
      case TransportCommand::PreviousFrame:
        return "Step one frame backward.";
      case TransportCommand::SeekBackward10:
        return "Move backward 10 seconds.";
      case TransportCommand::SeekBackward1:
        return "Seek 1 second backward.";
      case TransportCommand::SeekForward1:
        return "Seek 1 second forward.";
      case TransportCommand::SeekForward10:
        return "Move forward 10 seconds.";
      case TransportCommand::NextFrame:
        return "Step one frame forward.";
      case TransportCommand::CycleLoop:
        return LOOP_MODE_TOOLTIP;
      case TransportCommand::AutoVideoSync:
        return "Auto video sync\nPauses playback, searches the active right video nearby first, then up to +/-60 seconds.\nThe offset is applied only when the match is confident.\nRuns by itself when files with different frame rates are opened (unless --time-shift is given).";
      case TransportCommand::NextRightVideo:
        return "Switch to the next right-side comparison video.";
      case TransportCommand::Settings:
        return "Open the quick settings.\nCtrl+, opens all settings.";
      default:
        return "";
    }
  };

  auto add_button = [&](const TransportCommand command, const TransportButtonIcon icon, const int width, const bool enabled = true, const bool highlighted = false, const std::string& tooltip_override = "") {
    const int x = buttons.empty() ? margin_x : buttons.back().rect.x + buttons.back().rect.w + gap;
    buttons.push_back({command, {x, button_y, std::max(button_h, static_cast<int>(std::lround(static_cast<float>(width) * scale))), button_h}, icon, "", enabled, tooltip_override.empty() ? command_tooltip(command) : tooltip_override, highlighted});
  };

  add_button(TransportCommand::SeekBackward10, TransportButtonIcon::SkipBackward, 42);
  add_button(TransportCommand::PreviousFrame, TransportButtonIcon::FrameBackward, 42);
  add_button(TransportCommand::PlayBackward, TransportButtonIcon::StepBackward, 42);
  add_button(TransportCommand::Pause, TransportButtonIcon::Pause, 42);
  add_button(TransportCommand::Play, TransportButtonIcon::Play, 42);
  add_button(TransportCommand::NextFrame, TransportButtonIcon::FrameForward, 42);
  add_button(TransportCommand::SeekForward10, TransportButtonIcon::SkipForward, 42);

  // "Icon + label" buttons: the width follows the content (icon, gap, reserved label width) instead of a fixed size.
  update_transport_label_widths();
  const transport_button_art::ContentMetrics art_metrics = transport_button_art::content_metrics(button_h, scale);
  auto add_labeled_button = [&](const TransportCommand command, const TransportButtonIcon icon, const std::string& label, const int reserved_text_w, const std::string& tooltip) {
    int label_w = 0;
    int label_h = 0;
    if (ui_transport_font_ != nullptr && !label.empty()) {
      TTF_SizeUTF8(ui_transport_font_, label.c_str(), &label_w, &label_h);
    }
    const int x = buttons.empty() ? margin_x : buttons.back().rect.x + buttons.back().rect.w + gap;
    const int width = std::max(button_h, transport_button_art::button_width(art_metrics, std::max(reserved_text_w, label_w)));
    buttons.push_back({command, {x, button_y, width, button_h}, icon, label, true, tooltip, false});
  };

  std::string loop_label;
  switch (buffer_play_loop_mode_) {
    case Loop::ForwardOnly:
      loop_label = "FW";
      break;
    case Loop::ReverseOnly:
      loop_label = "BW";
      break;
    case Loop::PingPong:
      loop_label = "PP";
      break;
    case Loop::Off:
    default:
      loop_label = "OFF";
      break;
  }
  add_labeled_button(TransportCommand::CycleLoop, TransportButtonIcon::Loop, loop_label, transport_loop_label_width_, command_tooltip(TransportCommand::CycleLoop));
  add_labeled_button(TransportCommand::AutoVideoSync, TransportButtonIcon::AutoSync, auto_sync_ui_label(), 0, command_tooltip(TransportCommand::AutoVideoSync));

  // Settings (gear) button: square, anchored to the right edge of the button row (the time text sits on the row below); skipped
  // when it would touch the last button of a very narrow window (Ctrl+, still opens the dialog).
  {
    const int right = drawable_width_ - margin_x;
    const int left = right - button_h;
    const int last_right = buttons.empty() ? margin_x : buttons.back().rect.x + buttons.back().rect.w;
    if (left >= last_right + gap) {
      buttons.push_back({TransportCommand::Settings, {left, button_y, button_h, button_h}, TransportButtonIcon::Settings, "", true, command_tooltip(TransportCommand::Settings), settings_dialog_ != nullptr && (settings_dialog_->is_open() || settings_dialog_->is_popover_open())});
    }
  }
}

std::string Display::auto_sync_ui_label() const {
  switch (auto_sync_ui_state_) {
    case AutoSyncUiState::Searching:
      return ui_transport_font_ != nullptr && TTF_GlyphIsProvided32(ui_transport_font_, 0x2026) ? "Sync\xE2\x80\xA6" : "Sync...";
    case AutoSyncUiState::Applied:
      return string_sprintf("%+.3f s", auto_sync_ui_offset_seconds_);
    case AutoSyncUiState::NoMatch:
      return "No match";
    case AutoSyncUiState::Idle:
    default:
      return "Sync";
  }
}

void Display::update_transport_label_widths() const {
  if (ui_transport_font_ == nullptr || transport_label_width_font_ == ui_transport_font_) {
    return;
  }
  auto text_width = [&](const char* text) {
    int w = 0;
    int h = 0;
    return TTF_SizeUTF8(ui_transport_font_, text, &w, &h) == 0 ? w : 0;
  };
  transport_loop_label_width_ = std::max({text_width("OFF"), text_width("FW"), text_width("BW"), text_width("PP")});
  transport_label_width_font_ = ui_transport_font_;
}

int Display::transport_text_block_height() const {
  int height = 1;
  for (TTF_Font* font : {transport_font_, ui_transport_font_}) {
    if (font != nullptr) {
      height = std::max(height, transport_text_baseline_shift(font) + TTF_FontHeight(font));
    }
  }
  return height;
}

int Display::transport_text_baseline_shift(TTF_Font* font) const {
  int ascent = 0;
  for (TTF_Font* candidate : {transport_font_, ui_transport_font_}) {
    if (candidate != nullptr) {
      ascent = std::max(ascent, TTF_FontAscent(candidate));
    }
  }
  return font != nullptr ? std::max(0, ascent - TTF_FontAscent(font)) : 0;
}

bool Display::auto_sync_ui_needs_redraw() {
  switch (auto_sync_ui_state_) {
    case AutoSyncUiState::Idle:
      return false;
    case AutoSyncUiState::Searching:
      return true;  // keeps the busy arc turning; only while a search is running
    case AutoSyncUiState::Applied:
    case AutoSyncUiState::NoMatch:
      if (static_cast<int32_t>(SDL_GetTicks() - auto_sync_ui_expires_ms_) >= 0) {
        auto_sync_ui_state_ = AutoSyncUiState::Idle;
        return true;  // one redraw to show the idle button again
      }
      return false;
  }
  return false;
}

void Display::set_auto_sync_ui_result(const bool applied, const double offset_seconds) {
  auto_sync_ui_state_ = applied ? AutoSyncUiState::Applied : AutoSyncUiState::NoMatch;
  auto_sync_ui_offset_seconds_ = offset_seconds;
  auto_sync_ui_expires_ms_ = SDL_GetTicks() + 4000U;
  input_received_ = true;
}

void Display::clear_auto_sync_ui() {
  if (auto_sync_ui_state_ != AutoSyncUiState::Idle) {
    auto_sync_ui_state_ = AutoSyncUiState::Idle;
    input_received_ = true;
  }
}

void Display::layout_transport_chips(std::vector<TransportChip>& chips, const int status_y, const int status_right, int& status_x) const {
  chips.clear();

  std::string loop_status;
  switch (buffer_play_loop_mode_) {
    case Loop::ForwardOnly:
      loop_status = "Loop FW";
      break;
    case Loop::ReverseOnly:
      loop_status = "Loop BW";
      break;
    case Loop::PingPong:
      loop_status = "Loop PP";
      break;
    case Loop::Off:
    default:
      loop_status = "Loop OFF";
      break;
  }

  const bool legacy_seek_mode = transport_status_.seek_mode == "LEGACY";
  const std::string seek_tooltip = "Seek mode\nRESPONSIVE: keeps the UI live and seeks the active pair.\nLEGACY: original full-pipeline seek; can freeze during/after seeks; Accuracy is ignored.";
  const std::string accuracy_tooltip =
      legacy_seek_mode ? "Accuracy is disabled while Seek is LEGACY.\nSwitch Seek to RESPONSIVE to use these modes.\nKEYFRAME: fastest rough snapping.\nHYBRID: preview, then refine.\nEXACT: wait for the requested frame."
                       : "Accuracy (RESPONSIVE only)\nKEYFRAME: fastest rough preview; stop there.\nHYBRID: display the same preview first, then Syncing refines toward exact.\nEXACT: wait for the requested frame before showing it.";
  const std::string tone_tooltip =
      "Tone (one shared transform for all inputs; refreshes the current frame; right click or Shift+click = previous; Ctrl+T)\nRaw HDR: no tone mapping, the PQ/HLG code values are shown as if they were SDR.\nSDR Mobius: the Mobius tone curve (peak 10000 nits), with an optional preview look.\nSDR BT.2390: standards-based mapping, 203 nit reference white and a BT.2390 roll-off up to the shared peak (--tone-peak-nits).\nHDR side data (MaxCLL, mastering display, RPU) is ignored, so a missing tag cannot change the picture.";
  const std::string exposure_tooltip = "Exposure for all inputs, in EV (before the tone curve)\nClick: +0.5 EV (wraps from +3 to -3). Right click or Shift+click: -0.5 EV. Ctrl+B / Ctrl+Shift+B.\nHidden in Raw HDR.";
  const std::string bit_depth_tooltip = "Video bit depth\n8 bits: safer default display path.\n10 bits: higher precision for banding/gradient checks; may depend on GPU driver support.";
  const std::string dither_tooltip =
      "Dither (8-bit display only)\nDither: high-bit-depth content is quantised to 8 bits with a static blue-noise dither (identical pattern on both sides, so identical content gives no difference).\nNo dither: plain rounding, which can show banding in smooth gradients. Shortcut: G.";
  const std::string loop_tooltip = LOOP_MODE_TOOLTIP;

  const std::string left_frame_rate = left_metadata_.get(MetadataProperties::FRAME_RATE, "");
  const std::string right_frame_rate = right_metadata_.get(MetadataProperties::FRAME_RATE, "");
  const bool frame_rate_mismatch = !left_frame_rate.empty() && !right_frame_rate.empty() && left_frame_rate != "N/A" && right_frame_rate != "N/A" && left_frame_rate != "unknown" && right_frame_rate != "unknown" && left_frame_rate != right_frame_rate;

  std::vector<TransportChip> source_chips = {
      {TransportChipCommand::None, {}, string_sprintf("L %s %s", left_metadata_.get(MetadataProperties::RESOLUTION).c_str(), left_metadata_.get(MetadataProperties::CODEC).c_str()), false, "Left video resolution and codec."},
      {TransportChipCommand::None, {}, string_sprintf("R%zu/%zu %s %s", active_right_index_ + 1, num_right_videos_, right_metadata_.get(MetadataProperties::RESOLUTION).c_str(), right_metadata_.get(MetadataProperties::CODEC).c_str()), false,
       "Active right video index, resolution, and codec."},
      {TransportChipCommand::ToggleSeekMode, {}, string_sprintf("Seek %s", transport_status_.seek_mode.c_str()), true, seek_tooltip},
      {TransportChipCommand::CycleSeekAccuracy, {}, string_sprintf("Accuracy %s", transport_status_.seek_accuracy.c_str()), !legacy_seek_mode, accuracy_tooltip},
      {TransportChipCommand::CycleToneMapping, {}, string_sprintf("Tone %s", transport_status_.tone_mapping.c_str()), true, tone_tooltip},
      {TransportChipCommand::CycleToneExposure, {}, transport_status_.tone_exposure.empty() ? "" : string_sprintf("Expo %s", transport_status_.tone_exposure.c_str()), true, exposure_tooltip},
      {TransportChipCommand::ToggleBitDepth, {}, transport_status_.bit_depth, true, bit_depth_tooltip, transport_status_.bit_depth == "10 bits"},
      {TransportChipCommand::ToggleDither, {}, transport_status_.dither, true, dither_tooltip, transport_status_.dither == "Dither"},
      {TransportChipCommand::None, {}, string_sprintf("Speed %.0f%%", playback_speed_factor_ * 100.0F), false, "Current playback speed."},
      {TransportChipCommand::None, {}, transport_status_.right_offset, false, "Current right-side time and frame offset.", false, true},
      {TransportChipCommand::CycleLoop, {}, loop_status, true, loop_tooltip, buffer_play_loop_mode_ != Loop::Off},
  };
  if (update_checker_ != nullptr && update_checker_->status().state == UpdateState::Available) {
    source_chips.insert(source_chips.begin(), {TransportChipCommand::OpenUpdate, {}, "Update available", true, "A new version of video-compare is available\nClick to see what is new and install it (About tab)", true});
  }
  if (frame_rate_mismatch) {
    source_chips.insert(source_chips.begin() + 2,
                        {TransportChipCommand::None,
                         {},
                         string_sprintf("FPS %s vs %s", left_frame_rate.c_str(), right_frame_rate.c_str()),
                         true,
                         "Different frame rates\nThe right video speed is matched to the left one, so the same frames stay paired without drift.\nThe speed factor is shown next to the right offset (--time-shift can set another one).\nThe offset is searched when the files are opened (unless --time-shift is given); click Sync to search again.",
                         true,
                         true});
  }

  const float scale = std::max(1.0F, font_scale_ * ui_scale_);
  const int group_gap = std::max(6, static_cast<int>(std::lround(7.0F * scale)));
  const int pad_x = std::max(4, static_cast<int>(std::lround(5.0F * scale)));
  const int chip_h = std::max(18, transport_text_block_height() + 2);
  const int min_group_width = std::max(32, static_cast<int>(std::lround(34.0F * scale)));

  for (const TransportChip& source : source_chips) {
    if (source.label.empty()) {
      continue;
    }

    int text_w = 0;
    int text_h = 0;
    TTF_SizeUTF8(source.fixed_width ? transport_font_ : ui_transport_font_, source.label.c_str(), &text_w, &text_h);

    const int available = status_right - status_x;
    if (available < min_group_width) {
      break;
    }

    TransportChip chip = source;
    chip.rect = {status_x, status_y - 2, std::min(text_w + pad_x * 2, available), chip_h};
    chips.push_back(chip);
    status_x += chip.rect.w + group_gap;
  }
}

SDL_Texture* Display::get_cached_text_texture(TTF_Font* font, const std::string& text, const SDL_Color& color, const bool wrapped, const Uint32 wrap_width, int& width, int& height) {
  width = 0;
  height = 0;

  if (font == nullptr || text.empty()) {
    return nullptr;
  }

  auto& metrics = PerfMetrics::instance();
  if (disable_text_texture_cache_) {
    SDL_Surface* surface = wrapped ? TTF_RenderUTF8_Blended_Wrapped(font, text.c_str(), color, std::max<Uint32>(1, wrap_width)) : TTF_RenderUTF8_Blended(font, text.c_str(), color);
    if (surface == nullptr) {
      return nullptr;
    }

    SDL_Texture* texture = create_texture_from_surface_counted(renderer_, surface);
    if (texture == nullptr) {
      SDL_FreeSurface(surface);
      return nullptr;
    }

    width = surface->w;
    height = surface->h;
    const size_t approx_bytes = approximate_surface_bytes(surface);
    SDL_FreeSurface(surface);

    temporary_text_textures_.push_back(texture);
    if (metrics.enabled()) {
      metrics.increment_counter("display.text_texture_cache_disabled_creates");
      metrics.record_value("display.temporary_text_texture_bytes", static_cast<double>(approx_bytes), "bytes");
      metrics.set_gauge("display.temporary_text_textures.entries", static_cast<double>(temporary_text_textures_.size()), "count");
    }

    SDL_SetTextureColorMod(texture, 255, 255, 255);
    SDL_SetTextureAlphaMod(texture, 255);
    return texture;
  }

  const std::string key = text_texture_cache_key(font, text, color, wrapped, wrap_width);
  const uint64_t generation = ++text_texture_cache_generation_;

  auto cached_it = text_texture_cache_.find(key);
  if (cached_it != text_texture_cache_.end()) {
    cached_it->second.last_used_generation = generation;
    width = cached_it->second.width;
    height = cached_it->second.height;
    if (metrics.enabled()) {
      metrics.increment_counter("display.text_texture_cache_hits");
    }
    SDL_SetTextureColorMod(cached_it->second.texture, 255, 255, 255);
    SDL_SetTextureAlphaMod(cached_it->second.texture, 255);
    return cached_it->second.texture;
  }

  if (metrics.enabled()) {
    metrics.increment_counter("display.text_texture_cache_misses");
  }

  SDL_Surface* surface = wrapped ? TTF_RenderUTF8_Blended_Wrapped(font, text.c_str(), color, std::max<Uint32>(1, wrap_width)) : TTF_RenderUTF8_Blended(font, text.c_str(), color);
  if (surface == nullptr) {
    return nullptr;
  }

  SDL_Texture* texture = create_texture_from_surface_counted(renderer_, surface);
  if (texture == nullptr) {
    SDL_FreeSurface(surface);
    return nullptr;
  }

  CachedTextTexture cached;
  cached.texture = texture;
  cached.width = surface->w;
  cached.height = surface->h;
  cached.last_used_generation = generation;
  cached.approx_bytes = approximate_surface_bytes(surface);
  width = cached.width;
  height = cached.height;
  text_texture_cache_bytes_ += cached.approx_bytes;
  SDL_FreeSurface(surface);

  text_texture_cache_.insert(std::make_pair(key, cached));
  trim_text_texture_cache();

  cached_it = text_texture_cache_.find(key);
  if (cached_it == text_texture_cache_.end()) {
    SDL_DestroyTexture(texture);
    return nullptr;
  }

  SDL_SetTextureColorMod(cached_it->second.texture, 255, 255, 255);
  SDL_SetTextureAlphaMod(cached_it->second.texture, 255);
  return cached_it->second.texture;
}

void Display::clear_temporary_text_textures() {
  for (SDL_Texture* texture : temporary_text_textures_) {
    SDL_DestroyTexture(texture);
  }
  temporary_text_textures_.clear();

  auto& metrics = PerfMetrics::instance();
  if (metrics.enabled()) {
    metrics.set_gauge("display.temporary_text_textures.entries", 0.0, "count");
  }
}

void Display::record_active_right_video_switch() const {
  auto& metrics = PerfMetrics::instance();
  if (metrics.enabled()) {
    metrics.increment_counter("display.active_right_video_switches");
    metrics.set_gauge("display.active_right_video_index", static_cast<double>(active_right_index_ + 1), "index");
  }
}

void Display::maybe_auto_switch_right_video() {
  if (perf_auto_right_switch_interval_ms_ <= 0 || num_right_videos_ <= 1) {
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (last_perf_auto_right_switch_time_.time_since_epoch().count() == 0) {
    last_perf_auto_right_switch_time_ = now;
    return;
  }

  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_perf_auto_right_switch_time_).count();
  if (elapsed_ms < perf_auto_right_switch_interval_ms_) {
    return;
  }

  if (handle_transport_command(TransportCommand::NextRightVideo)) {
    input_received_ = true;
  }
  last_perf_auto_right_switch_time_ = now;
}

void Display::maybe_auto_request_video_sync() {
  if (perf_auto_video_sync_after_ms_ <= 0 || perf_auto_video_sync_requested_) {
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (first_perf_auto_video_sync_time_.time_since_epoch().count() == 0) {
    first_perf_auto_video_sync_time_ = now;
    return;
  }

  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - first_perf_auto_video_sync_time_).count();
  if (elapsed_ms < perf_auto_video_sync_after_ms_) {
    return;
  }

  perf_auto_video_sync_requested_ = true;
  if (handle_transport_command(TransportCommand::AutoVideoSync)) {
    input_received_ = true;
    PerfMetrics::instance().increment_counter("display.perf_auto_sync_requested");
  }
}

void Display::clear_text_texture_cache() {
  for (auto& entry : text_texture_cache_) {
    SDL_DestroyTexture(entry.second.texture);
  }
  text_texture_cache_.clear();
  text_texture_cache_bytes_ = 0;

  auto& metrics = PerfMetrics::instance();
  if (metrics.enabled()) {
    metrics.set_gauge("display.text_texture_cache.entries", 0.0, "count");
    metrics.set_gauge("display.text_texture_cache.bytes", 0.0, "bytes");
  }
}

void Display::trim_text_texture_cache() {
  auto& metrics = PerfMetrics::instance();

  while (text_texture_cache_.size() > TEXT_TEXTURE_CACHE_MAX_ENTRIES || (text_texture_cache_bytes_ > TEXT_TEXTURE_CACHE_MAX_BYTES && text_texture_cache_.size() > 1)) {
    auto victim = std::min_element(text_texture_cache_.begin(), text_texture_cache_.end(), [](const std::map<std::string, CachedTextTexture>::value_type& a, const std::map<std::string, CachedTextTexture>::value_type& b) {
      return a.second.last_used_generation < b.second.last_used_generation;
    });

    if (victim == text_texture_cache_.end()) {
      break;
    }

    text_texture_cache_bytes_ -= std::min(text_texture_cache_bytes_, victim->second.approx_bytes);
    SDL_DestroyTexture(victim->second.texture);
    text_texture_cache_.erase(victim);
    if (metrics.enabled()) {
      metrics.increment_counter("display.text_texture_cache_evictions");
    }
  }

  if (metrics.enabled()) {
    metrics.set_gauge("display.text_texture_cache.entries", static_cast<double>(text_texture_cache_.size()), "count");
    metrics.set_gauge("display.text_texture_cache.bytes", static_cast<double>(text_texture_cache_bytes_), "bytes");
  }
}

void Display::render_transport_text(TTF_Font* font, const std::string& text, const int x, const int text_y, const SDL_Color& color, const bool right_aligned, const int max_width) {
  if (text.empty() || max_width == 0) {
    return;
  }

  int texture_width = 0;
  int texture_height = 0;
  SDL_Texture* texture = get_cached_text_texture(font, text, color, false, 0, texture_width, texture_height);
  if (texture == nullptr) {
    return;
  }

  const int y = text_y + transport_text_baseline_shift(font);
  const int render_w = max_width > 0 ? std::min(texture_width, max_width) : texture_width;
  const int src_x = right_aligned && max_width > 0 && texture_width > max_width ? texture_width - max_width : 0;
  SDL_Rect src_rect = {src_x, 0, render_w, texture_height};
  const int draw_x = right_aligned ? x - render_w : x;
  SDL_Rect rect = {draw_x, y, render_w, texture_height};
  SDL_RenderCopy(renderer_, texture, &src_rect, &rect);
}

static void draw_transport_triangle(SDL_Renderer* renderer, const int left, const int right, const int center_y, const int half_h, const bool points_right) {
  const int width = std::max(1, right - left);
  const int top = center_y - half_h;
  const int bottom = center_y + half_h;

  for (int y = top; y <= bottom; ++y) {
    const float taper = static_cast<float>(std::abs(y - center_y)) / static_cast<float>(std::max(1, half_h));
    const int span = std::max(1, static_cast<int>(std::lround(static_cast<float>(width) * (1.0F - taper))));
    if (points_right) {
      SDL_RenderDrawLine(renderer, left, y, left + span, y);
    } else {
      SDL_RenderDrawLine(renderer, right - span, y, right, y);
    }
  }
}

static void draw_transport_button_icon(SDL_Renderer* renderer, const SDL_Rect& rect, const Display::TransportButtonIcon icon, const int press_offset, const SDL_Color& color) {
  const int cx = rect.x + rect.w / 2 + press_offset;
  const int cy = rect.y + rect.h / 2 + press_offset;
  const int half_h = std::max(5, rect.h / 4);
  const int tri_w = std::max(7, rect.w / 5);
  const int gap = std::max(1, rect.w / 20);

  switch (icon) {
    case Display::TransportButtonIcon::SkipBackward: {
      const int total_w = tri_w * 2 + gap * 3 + 2;
      const int bar_x = cx - total_w / 2;
      SDL_RenderDrawLine(renderer, bar_x, cy - half_h, bar_x, cy + half_h);
      SDL_RenderDrawLine(renderer, bar_x + 1, cy - half_h, bar_x + 1, cy + half_h);
      const int tri1_right = bar_x + 2 + gap + tri_w;
      draw_transport_triangle(renderer, bar_x + 2 + gap, tri1_right, cy, half_h, false);
      draw_transport_triangle(renderer, tri1_right + gap, tri1_right + gap + tri_w, cy, half_h, false);
      break;
    }
    case Display::TransportButtonIcon::StepBackward:
      draw_transport_triangle(renderer, cx - tri_w / 2, cx + tri_w / 2, cy, half_h, false);
      break;
    case Display::TransportButtonIcon::Pause: {
      const int size = std::max(9, std::min(rect.w, rect.h) / 3);
      SDL_Rect square = {cx - size / 2, cy - size / 2, size, size};
      SDL_RenderFillRect(renderer, &square);
      break;
    }
    case Display::TransportButtonIcon::Play:
    case Display::TransportButtonIcon::StepForward:
      draw_transport_triangle(renderer, cx - tri_w / 2, cx + tri_w / 2, cy, half_h, true);
      break;
    case Display::TransportButtonIcon::SkipForward: {
      const int total_w = tri_w * 2 + gap * 3 + 2;
      const int start_x = cx - total_w / 2;
      draw_transport_triangle(renderer, start_x, start_x + tri_w, cy, half_h, true);
      draw_transport_triangle(renderer, start_x + tri_w + gap, start_x + tri_w * 2 + gap, cy, half_h, true);
      const int bar_x = start_x + tri_w * 2 + gap * 2;
      SDL_RenderDrawLine(renderer, bar_x, cy - half_h, bar_x, cy + half_h);
      SDL_RenderDrawLine(renderer, bar_x + 1, cy - half_h, bar_x + 1, cy + half_h);
      break;
    }
    case Display::TransportButtonIcon::FrameBackward: {
      const int total_w = tri_w + gap + 2;
      const int bar_x = cx - total_w / 2;
      SDL_RenderDrawLine(renderer, bar_x, cy - half_h, bar_x, cy + half_h);
      SDL_RenderDrawLine(renderer, bar_x + 1, cy - half_h, bar_x + 1, cy + half_h);
      draw_transport_triangle(renderer, bar_x + 2 + gap, bar_x + 2 + gap + tri_w, cy, half_h, false);
      break;
    }
    case Display::TransportButtonIcon::FrameForward: {
      const int total_w = tri_w + gap + 2;
      const int start_x = cx - total_w / 2;
      draw_transport_triangle(renderer, start_x, start_x + tri_w, cy, half_h, true);
      const int bar_x = start_x + tri_w + gap;
      SDL_RenderDrawLine(renderer, bar_x, cy - half_h, bar_x, cy + half_h);
      SDL_RenderDrawLine(renderer, bar_x + 1, cy - half_h, bar_x + 1, cy + half_h);
      break;
    }
    case Display::TransportButtonIcon::Settings:
      draw_gear_icon(renderer, cx, cy, std::max(6, rect.h / 3), color);
      break;
    case Display::TransportButtonIcon::Loop:
    case Display::TransportButtonIcon::AutoSync:
      // "Icon + label" buttons are drawn by render_transport_bar through transport_button_art.
      break;
  }
}

Display::TransportArtState Display::transport_art_state(const TransportButton& button) const {
  namespace art = transport_button_art;

  art::LoopIconKind loop_kind = art::LoopIconKind::Off;
  art::SyncIconKind sync_kind = art::SyncIconKind::Idle;
  art::ButtonStyle style;

  if (button.icon == TransportButtonIcon::Loop) {
    switch (buffer_play_loop_mode_) {
      case Loop::ForwardOnly:
        loop_kind = art::LoopIconKind::Forward;
        break;
      case Loop::ReverseOnly:
        loop_kind = art::LoopIconKind::Backward;
        break;
      case Loop::PingPong:
        loop_kind = art::LoopIconKind::PingPong;
        break;
      case Loop::Off:
      default:
        break;
    }
    style = art::loop_style(loop_kind, TRANSPORT_PANEL_BORDER_COLOR);
  } else {
    switch (auto_sync_ui_state_) {
      case AutoSyncUiState::Searching:
        sync_kind = art::SyncIconKind::Searching;
        break;
      case AutoSyncUiState::Applied:
        sync_kind = art::SyncIconKind::Applied;
        break;
      case AutoSyncUiState::NoMatch:
        sync_kind = art::SyncIconKind::NoMatch;
        break;
      case AutoSyncUiState::Idle:
      default:
        break;
    }
    style = art::sync_style(sync_kind, TRANSPORT_PANEL_BORDER_COLOR);
  }

  return TransportArtState{loop_kind, sync_kind, style};
}

void Display::warm_transport_icon_textures() {
  namespace art = transport_button_art;

  if (transport_icon_textures_ready_ || !is_transport_visible()) {
    return;
  }
  transport_icon_textures_ready_ = true;

  const float scale = std::max(1.0F, font_scale_ * ui_scale_);
  std::vector<TransportButton> buttons;
  layout_transport_buttons(buttons);
  for (const TransportButton& button : buttons) {
    const bool is_loop = button.icon == TransportButtonIcon::Loop;
    if (!is_loop && button.icon != TransportButtonIcon::AutoSync) {
      continue;
    }
    const TransportArtState state = transport_art_state(button);
    const art::ContentMetrics metrics = art::content_metrics(button.rect.h, scale);
    const art::ContentLayout layout = art::layout_content(button.rect, metrics, 0);
    if (is_loop) {
      art::prepare_loop_icon_texture(renderer_, layout.icon, state.loop_kind, state.style.icon, &transport_loop_icon_texture_);
    } else {
      art::prepare_sync_icon_texture(renderer_, layout.icon, state.sync_kind, state.style.icon, &transport_sync_icon_texture_);
    }
  }
}

void Display::draw_transport_labeled_button(const TransportButton& button, const int press_offset, const float scale) {
  namespace art = transport_button_art;

  const TransportArtState state = transport_art_state(button);
  const art::LoopIconKind loop_kind = state.loop_kind;
  const art::SyncIconKind sync_kind = state.sync_kind;
  const art::ButtonStyle& style = state.style;

  art::draw_button_border(renderer_, button.rect, style, scale);

  const art::ContentMetrics metrics = art::content_metrics(button.rect.h, scale);
  const art::ContentLayout layout = art::layout_content(button.rect, metrics, press_offset);
  // Static icon states are rendered once into a texture; the geometry path (also used for the animated Searching arc)
  // needs a colour with a real alpha (255).
  if (button.icon == TransportButtonIcon::Loop) {
    art::draw_loop_icon(renderer_, layout.icon, loop_kind, style.icon, &transport_loop_icon_cache_, &transport_loop_icon_texture_);
  } else {
    art::draw_sync_icon(renderer_, layout.icon, sync_kind, SDL_GetTicks(), style.icon, &transport_sync_icon_cache_, &transport_sync_icon_texture_);
  }

  int text_w = 0;
  int text_h = 0;
  SDL_Texture* texture = get_cached_text_texture(ui_transport_font_, button.label, art::text_color(style.text), false, 0, text_w, text_h);
  if (texture != nullptr) {
    SDL_Rect text_rect = {layout.text_x, button.rect.y + (button.rect.h - text_h) / 2 + press_offset, text_w, text_h};
    SDL_RenderCopy(renderer_, texture, nullptr, &text_rect);
  }
}

void Display::render_transport_bar(const float left_position, const float right_position) {
  if (!is_transport_visible()) {
    return;
  }

  const SDL_Rect panel = transport_panel_rect_drawable();
  const SDL_Rect track = transport_timeline_rect_drawable();
  const float scale = std::max(1.0F, font_scale_ * ui_scale_);
  const int margin_x = std::max(10, static_cast<int>(std::lround(12.0F * scale)));
  std::string control_tooltip;
  SDL_Rect control_tooltip_anchor{0, 0, 0, 0};

  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(renderer_, TRANSPORT_PANEL_COLOR.r, TRANSPORT_PANEL_COLOR.g, TRANSPORT_PANEL_COLOR.b, 238);
  SDL_RenderFillRect(renderer_, &panel);
  SDL_SetRenderDrawColor(renderer_, TRANSPORT_PANEL_BORDER_COLOR.r, TRANSPORT_PANEL_BORDER_COLOR.g, TRANSPORT_PANEL_BORDER_COLOR.b, 180);
  SDL_RenderDrawLine(renderer_, panel.x, panel.y, panel.x + panel.w, panel.y);

  SDL_SetRenderDrawColor(renderer_, TRANSPORT_TRACK_COLOR.r, TRANSPORT_TRACK_COLOR.g, TRANSPORT_TRACK_COLOR.b, 210);
  SDL_RenderFillRect(renderer_, &track);
  SDL_SetRenderDrawColor(renderer_, TRANSPORT_PANEL_BORDER_COLOR.r, TRANSPORT_PANEL_BORDER_COLOR.g, TRANSPORT_PANEL_BORDER_COLOR.b, 150);
  SDL_RenderDrawRect(renderer_, &track);

  if (duration_ > 0) {
    const float left_fraction = clamp_range(left_position / static_cast<float>(duration_), 0.0F, 1.0F);
    const float right_fraction = clamp_range(right_position / static_cast<float>(duration_), 0.0F, 1.0F);
    const bool show_pending_seek_preview = transport_timeline_dragging_ || transport_seek_preview_active_;
    const float visible_left_fraction = show_pending_seek_preview ? clamp_range(transport_pending_seek_fraction_, 0.0F, 1.0F) : left_fraction;
    SDL_Rect progress = track;
    progress.w = std::max(1, static_cast<int>(std::lround(static_cast<float>(track.w) * visible_left_fraction)));
    SDL_SetRenderDrawColor(renderer_, TRANSPORT_PROGRESS_COLOR.r, TRANSPORT_PROGRESS_COLOR.g, TRANSPORT_PROGRESS_COLOR.b, 235);
    SDL_RenderFillRect(renderer_, &progress);

    if (std::abs(left_fraction - right_fraction) > 0.001F) {
      const int right_x = track.x + static_cast<int>(std::lround(static_cast<float>(track.w) * right_fraction));
      SDL_SetRenderDrawColor(renderer_, LOOP_PP_LABEL_COLOR.r, LOOP_PP_LABEL_COLOR.g, LOOP_PP_LABEL_COLOR.b, 230);
      SDL_RenderDrawLine(renderer_, right_x, track.y - 3, right_x, track.y + track.h + 3);
    }

    const int left_x = track.x + static_cast<int>(std::lround(static_cast<float>(track.w) * visible_left_fraction));
    const int thumb_w = std::max(10, static_cast<int>(std::lround(12.0F * scale)));
    const int thumb_h = std::max(track.h + 12, static_cast<int>(std::lround(26.0F * scale)));
    SDL_Rect thumb = {clamp_range(left_x - thumb_w / 2, track.x, track.x + track.w - thumb_w), track.y + track.h / 2 - thumb_h / 2, thumb_w, thumb_h};
    SDL_SetRenderDrawColor(renderer_, 238, 241, 244, 245);
    SDL_RenderFillRect(renderer_, &thumb);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 210);
    SDL_RenderDrawRect(renderer_, &thumb);
    SDL_SetRenderDrawColor(renderer_, TRANSPORT_PLAYHEAD_COLOR.r, TRANSPORT_PLAYHEAD_COLOR.g, TRANSPORT_PLAYHEAD_COLOR.b, 255);
    SDL_RenderDrawLine(renderer_, left_x, thumb.y - 2, left_x, thumb.y + thumb.h + 2);

    if (transport_timeline_hovered_ || transport_timeline_dragging_) {
      const float hover_fraction = show_pending_seek_preview ? clamp_range(transport_pending_seek_fraction_, 0.0F, 1.0F) : transport_seek_fraction_from_window_x(mouse_x_);
      const std::string tooltip = format_position(hover_fraction * static_cast<float>(duration_), true);
      int tooltip_w = 0;
      int tooltip_h = 0;
      SDL_Texture* texture = get_cached_text_texture(transport_font_, tooltip, SDL_Color{20, 22, 24, 0}, false, 0, tooltip_w, tooltip_h);
      if (texture != nullptr) {
        const int hover_x = track.x + static_cast<int>(std::lround(static_cast<float>(track.w) * hover_fraction));
        SDL_Rect bubble = {clamp_range(hover_x - tooltip_w / 2 - 7, margin_x, drawable_width_ - margin_x - tooltip_w - 14), std::max(0, track.y - tooltip_h - 13), tooltip_w + 14, tooltip_h + 6};
        SDL_SetRenderDrawColor(renderer_, 238, 241, 244, 240);
        SDL_RenderFillRect(renderer_, &bubble);
        SDL_Rect text_rect = {bubble.x + 7, bubble.y + 3, tooltip_w, tooltip_h};
        SDL_RenderCopy(renderer_, texture, nullptr, &text_rect);
      }
    }
  }

  std::vector<TransportButton> buttons;
  layout_transport_buttons(buttons);
  for (const TransportButton& button : buttons) {
    const bool mouse_over_button = window_point_in_drawable_rect(mouse_x_, mouse_y_, button.rect);
    const bool hovered = button.enabled && mouse_over_button;
    const bool pressed = button.enabled && transport_button_pressed_ && transport_pressed_command_ == button.command;
    if (mouse_over_button && !button.tooltip.empty()) {
      control_tooltip = button.tooltip;
      control_tooltip_anchor = button.rect;
    }

    const bool art_button = button.icon == TransportButtonIcon::Loop || button.icon == TransportButtonIcon::AutoSync;
    // The settings button is amber while the dialog is open; the other highlighted buttons are green.
    const bool amber_button = button.highlighted && button.icon == TransportButtonIcon::Settings;
    SDL_Color fill = button.highlighted ? (amber_button ? SDL_Color{58, 46, 24, 0} : SDL_Color{38, 78, 52, 0}) : TRANSPORT_BUTTON_COLOR;
    if (hovered) {
      fill = button.highlighted ? (amber_button ? SDL_Color{74, 58, 30, 0} : SDL_Color{51, 104, 68, 0}) : TRANSPORT_BUTTON_HOVER_COLOR;
    }
    if (pressed) {
      fill = SDL_Color{26, 32, 36, 0};
    }
    SDL_SetRenderDrawColor(renderer_, fill.r, fill.g, fill.b, button.enabled ? 230 : 130);
    SDL_RenderFillRect(renderer_, &button.rect);

    if (art_button) {
      draw_transport_labeled_button(button, pressed ? 1 : 0, scale);
      continue;
    }

    const SDL_Color button_border = button.highlighted ? (amber_button ? SDL_Color{168, 120, 46, 0} : TRANSPORT_PROGRESS_COLOR) : TRANSPORT_PANEL_BORDER_COLOR;
    SDL_SetRenderDrawColor(renderer_, button_border.r, button_border.g, button_border.b, button.enabled ? (pressed || button.highlighted ? 255 : 210) : 90);
    SDL_RenderDrawRect(renderer_, &button.rect);

    // SDL_RenderGeometry (loop ring, arrowheads) takes the alpha of the vertex colour, not of SDL_SetRenderDrawColor:
    // the colour must carry its real alpha or those shapes are fully transparent.
    const Uint8 icon_alpha = button.enabled ? 255 : 110;
    SDL_Color icon_color =
        button.enabled ? (button.highlighted ? (amber_button ? SDL_Color{242, 182, 90, 0} : SDL_Color{205, 230, 210, 0}) : SDL_Color{172, 176, 180, 0}) : TRANSPORT_MUTED_TEXT_COLOR;
    icon_color.a = icon_alpha;
    SDL_SetRenderDrawColor(renderer_, icon_color.r, icon_color.g, icon_color.b, button.enabled ? 230 : 110);
    draw_transport_button_icon(renderer_, button.rect, button.icon, pressed ? 1 : 0, icon_color);
  }

  const int transport_font_h = transport_text_block_height();
  const int status_bottom_padding = std::max(5, static_cast<int>(std::lround(6.0F * scale)));
  const int status_y = panel.y + panel.h - transport_font_h - status_bottom_padding;
  const float visible_position = (duration_ > 0 && (transport_timeline_dragging_ || transport_seek_preview_active_)) ? transport_pending_seek_fraction_ * static_cast<float>(duration_) : left_position;
  const std::string time_status = duration_ > 0 ? string_sprintf("%s / %s", format_position(visible_position, true).c_str(), format_position(static_cast<float>(duration_), true).c_str()) : "";
  int time_width = 0;
  int time_height = 0;
  if (!time_status.empty()) {
    TTF_SizeText(transport_font_, time_status.c_str(), &time_width, &time_height);
  }

  const int status_right = drawable_width_ - margin_x - (time_width > 0 ? time_width + std::max(18, static_cast<int>(std::lround(22.0F * scale))) : 0);
  int status_x = margin_x;
  layout_transport_chips(transport_chips_, status_y, status_right, status_x);
  for (const TransportChip& chip : transport_chips_) {
    const bool mouse_over_chip = window_point_in_drawable_rect(mouse_x_, mouse_y_, chip.rect);
    const bool hovered = chip.enabled && mouse_over_chip;
    const bool control_chip = chip.command != TransportChipCommand::None;
    const bool framed_chip = control_chip || chip.highlighted;
    if (mouse_over_chip && !chip.tooltip.empty()) {
      control_tooltip = chip.tooltip;
      control_tooltip_anchor = chip.rect;
    }
    if (framed_chip) {
      const SDL_Color chip_fill = chip.highlighted ? (hovered ? SDL_Color{51, 104, 68, 0} : SDL_Color{38, 78, 52, 0}) : (hovered ? TRANSPORT_BUTTON_HOVER_COLOR : TRANSPORT_BUTTON_COLOR);
      SDL_SetRenderDrawColor(renderer_, chip_fill.r, chip_fill.g, chip_fill.b, chip.enabled ? (chip.highlighted ? (hovered ? 235 : 205) : (hovered ? 215 : 160)) : 90);
      SDL_RenderFillRect(renderer_, &chip.rect);
      const SDL_Color chip_border = chip.highlighted ? TRANSPORT_PROGRESS_COLOR : TRANSPORT_PANEL_BORDER_COLOR;
      SDL_SetRenderDrawColor(renderer_, chip_border.r, chip_border.g, chip_border.b, chip.enabled ? (chip.highlighted ? 240 : (hovered ? 230 : 150)) : 90);
      SDL_RenderDrawRect(renderer_, &chip.rect);
    }
    const int text_x = framed_chip ? chip.rect.x + std::max(4, static_cast<int>(std::lround(5.0F * scale))) : chip.rect.x;
    const int text_max_w = framed_chip ? chip.rect.w - std::max(8, static_cast<int>(std::lround(10.0F * scale))) : chip.rect.w;
    render_transport_text(chip.fixed_width ? transport_font_ : ui_transport_font_, chip.label, text_x, status_y, chip.enabled ? TEXT_COLOR : TRANSPORT_MUTED_TEXT_COLOR, false, text_max_w);
  }

  render_transport_text(transport_font_, time_status, drawable_width_ - margin_x, status_y, TEXT_COLOR, true);

  if (!control_tooltip.empty() && !(transport_timeline_hovered_ || transport_timeline_dragging_)) {
    const int max_tooltip_w = std::max(220, static_cast<int>(std::lround(520.0F * scale)));
    int tooltip_w = 0;
    int tooltip_h = 0;
    SDL_Texture* texture = get_cached_text_texture(ui_transport_font_, control_tooltip, TEXT_COLOR, true, static_cast<Uint32>(max_tooltip_w), tooltip_w, tooltip_h);
    if (texture != nullptr) {
      const int pad_x = std::max(7, static_cast<int>(std::lround(8.0F * scale)));
      const int pad_y = std::max(4, static_cast<int>(std::lround(5.0F * scale)));
      const int bubble_w = tooltip_w + pad_x * 2;
      const int bubble_h = tooltip_h + pad_y * 2;
      const int anchor_center = control_tooltip_anchor.x + control_tooltip_anchor.w / 2;
      const int bubble_x = clamp_range(anchor_center - bubble_w / 2, margin_x, std::max(margin_x, drawable_width_ - margin_x - bubble_w));
      const int bubble_y = std::max(0, panel.y - bubble_h - std::max(6, static_cast<int>(std::lround(7.0F * scale))));
      SDL_Rect bubble = {bubble_x, bubble_y, bubble_w, bubble_h};
      SDL_SetRenderDrawColor(renderer_, 20, 23, 26, 244);
      SDL_RenderFillRect(renderer_, &bubble);
      SDL_SetRenderDrawColor(renderer_, TRANSPORT_PANEL_BORDER_COLOR.r, TRANSPORT_PANEL_BORDER_COLOR.g, TRANSPORT_PANEL_BORDER_COLOR.b, 220);
      SDL_RenderDrawRect(renderer_, &bubble);
      SDL_Rect text_rect = {bubble.x + pad_x, bubble.y + pad_y, tooltip_w, tooltip_h};
      SDL_RenderCopy(renderer_, texture, nullptr, &text_rect);
    }
  }
}

bool Display::handle_transport_command(const TransportCommand command) {
  switch (command) {
    case TransportCommand::PlayPause:
    case TransportCommand::Play:
    case TransportCommand::PlayBackward:
    case TransportCommand::Pause:
    case TransportCommand::PreviousFrame:
    case TransportCommand::NextFrame:
    case TransportCommand::CycleLoop:
    case TransportCommand::AutoVideoSync:
      resume_after_auto_sync_ = false;  // the user's choice wins over the resume that follows an automatic sync
      break;
    default:
      break;
  }

  switch (command) {
    case TransportCommand::PlayPause:
      play_ = !play_;
      buffer_play_loop_mode_ = Loop::Off;
      tick_playback_ = play_;
      return true;
    case TransportCommand::Play:
      play_ = true;
      buffer_play_loop_mode_ = Loop::Off;
      tick_playback_ = true;
      return true;
    case TransportCommand::PlayBackward:
      set_buffer_play_loop_mode(Loop::ReverseOnly);
      return true;
    case TransportCommand::Pause:
      play_ = false;
      buffer_play_loop_mode_ = Loop::Off;
      tick_playback_ = false;
      return true;
    case TransportCommand::PreviousFrame:
      // Stepping pauses first, then goes back one frame (same as key A).
      play_ = false;
      buffer_play_loop_mode_ = Loop::Off;
      tick_playback_ = false;
      frame_buffer_offset_delta_++;
      return true;
    case TransportCommand::NextFrame:
      // Stepping pauses first; the main loop decides between D (newer buffered frame) and Shift+D (decode next frame).
      play_ = false;
      buffer_play_loop_mode_ = Loop::Off;
      tick_playback_ = false;
      frame_step_forward_requested_ = true;
      return true;
    case TransportCommand::SeekBackward10:
      seek_relative_ -= 10.0F;
      return true;
    case TransportCommand::SeekBackward1:
      seek_relative_ -= 1.0F;
      return true;
    case TransportCommand::SeekForward1:
      seek_relative_ += 1.0F;
      return true;
    case TransportCommand::SeekForward10:
      seek_relative_ += 10.0F;
      return true;
    case TransportCommand::CycleLoop:
      if (buffer_play_loop_mode_ == Loop::Off) {
        set_buffer_play_loop_mode(Loop::ForwardOnly);
      } else if (buffer_play_loop_mode_ == Loop::ForwardOnly) {
        set_buffer_play_loop_mode(Loop::ReverseOnly);
      } else if (buffer_play_loop_mode_ == Loop::ReverseOnly) {
        set_buffer_play_loop_mode(Loop::PingPong);
      } else {
        set_buffer_play_loop_mode(Loop::Off);
      }
      return true;
    case TransportCommand::AutoVideoSync:
      PerfMetrics::instance().set_gauge("display.auto_sync.playback_was_active", (play_ || buffer_play_loop_mode_ != Loop::Off) ? 1.0 : 0.0, "bool");
      play_ = false;
      buffer_play_loop_mode_ = Loop::Off;
      tick_playback_ = false;
      PerfMetrics::instance().set_gauge("display.auto_sync.playback_paused", 1.0, "bool");
      auto_video_sync_requested_ = true;
      auto_sync_ui_state_ = AutoSyncUiState::Searching;
      notify_user("Auto video sync...");
      return true;
    case TransportCommand::NextRightVideo:
      if (num_right_videos_ > 1) {
        active_right_index_ = (active_right_index_ + 1) % num_right_videos_;
        record_active_right_video_switch();
        notify_user(string_sprintf("Active right video: %d/%d", active_right_index_ + 1, num_right_videos_));
      }
      return true;
    case TransportCommand::Settings:
      toggle_quick_settings();
      return true;
    default:
      break;
  }

  return false;
}

bool Display::handle_transport_chip_command(const TransportChipCommand command, const int direction) {
  switch (command) {
    case TransportChipCommand::ToggleSeekMode:
      toggle_seek_mode_requested_ = true;
      return true;
    case TransportChipCommand::CycleSeekAccuracy:
      seek_accuracy_delta_ += 1;
      return true;
    case TransportChipCommand::CycleToneMapping:
      tone_mapping_delta_ += direction;
      return true;
    case TransportChipCommand::CycleToneExposure:
      tone_exposure_delta_ += direction;
      return true;
    case TransportChipCommand::ToggleBitDepth:
      bit_depth_toggle_requested_ = true;
      return true;
    case TransportChipCommand::ToggleDither:
      dither_toggle_requested_ = true;
      return true;
    case TransportChipCommand::CycleLoop:
      return handle_transport_command(TransportCommand::CycleLoop);
    case TransportChipCommand::OpenUpdate:
      open_settings_dialog(SettingsTab::About, false);
      return true;
    case TransportChipCommand::None:
    default:
      break;
  }
  return false;
}

bool Display::handle_transport_mouse_down(const int window_x, const int window_y) {
  if (!is_transport_visible()) {
    return false;
  }

  const SDL_Rect panel = transport_panel_rect_drawable();
  if (!window_point_in_drawable_rect(window_x, window_y, panel)) {
    return false;
  }

  const SDL_Rect timeline = transport_timeline_hit_rect_drawable();
  if (duration_ > 0 && window_point_in_drawable_rect(window_x, window_y, timeline)) {
    transport_timeline_dragging_ = true;
    transport_pending_seek_fraction_ = transport_seek_fraction_from_window_x(window_x);
    return true;
  }

  std::vector<TransportButton> buttons;
  layout_transport_buttons(buttons);
  for (const TransportButton& button : buttons) {
    if (window_point_in_drawable_rect(window_x, window_y, button.rect)) {
      if (button.enabled) {
        transport_button_pressed_ = true;
        transport_pressed_command_ = button.command;
        handle_transport_command(button.command);
      }
      return true;
    }
  }

  for (const TransportChip& chip : transport_chips_) {
    if (chip.enabled && window_point_in_drawable_rect(window_x, window_y, chip.rect)) {
      handle_transport_chip_command(chip.command, (SDL_GetModState() & KMOD_SHIFT) != 0 ? -1 : 1);
      return true;
    }
  }

  return true;
}

bool Display::handle_transport_chip_right_click(const int window_x, const int window_y) {
  if (!is_transport_visible()) {
    return false;
  }
  for (const TransportChip& chip : transport_chips_) {
    if (chip.enabled && window_point_in_drawable_rect(window_x, window_y, chip.rect)) {
      return handle_transport_chip_command(chip.command, -1);
    }
  }
  return false;
}

bool Display::is_mouse_in_transport_panel() const {
  return is_transport_visible() && window_point_in_drawable_rect(mouse_x_, mouse_y_, transport_panel_rect_drawable());
}

SDL_Texture* Display::get_video_texture() const {
  return bilinear_texture_filtering_ ? video_texture_linear_ : video_texture_nn_;
}

void Display::invalidate_video_texture_upload_state() {
  video_texture_upload_state_ = VideoTextureUploadState{};
  video_texture_upload_state_.split_x = 0;
}

void Display::update_texture(const SDL_Rect* rect, const void* pixels, int pitch, const std::string& message) {
  if (PerfMetrics::instance().enabled()) {
    PerfMetrics::instance().increment_counter("display.video_texture_updates");
    if (rect != nullptr) {
      const int bytes_per_pixel = use_10_bpc_ ? static_cast<int>(sizeof(uint32_t)) : 3;
      const int64_t bytes = static_cast<int64_t>(std::max(0, rect->w)) * static_cast<int64_t>(std::max(0, rect->h)) * bytes_per_pixel;
      PerfMetrics::instance().record_value("display.video_texture_update_bytes", static_cast<double>(bytes), "bytes");
    }
    PerfMetrics::instance().record_value("display.video_texture_update_pitch", static_cast<double>(pitch), "bytes");
  }

  check_sdl(SDL_UpdateTexture(get_video_texture(), rect, pixels, pitch) == 0, "video texture - " + message);
}

int Display::round_and_clamp(const float value) {
  const int result = static_cast<int>(std::roundf(value));

  return use_10_bpc_ ? clamp_int_to_10_bpc_range(result) : clamp_int_to_byte_range(result);
}

const std::array<int, 3> Display::get_rgb_pixel(uint8_t* rgb_plane, const size_t pitch, const int x, const int y) {
  int r, g, b;

  if (use_10_bpc_) {
    uint16_t* rgb_pixel = reinterpret_cast<uint16_t*>(rgb_plane + x * 6 + y * pitch);

    r = static_cast<int>(rgb48_to_10_bpc(*(rgb_pixel)));
    g = static_cast<int>(rgb48_to_10_bpc(*(rgb_pixel + 1)));
    b = static_cast<int>(rgb48_to_10_bpc(*(rgb_pixel + 2)));

  } else {
    uint8_t* rgb_pixel = rgb_plane + x * 3 + y * pitch;

    r = *(rgb_pixel);
    g = *(rgb_pixel + 1);
    b = *(rgb_pixel + 2);
  }

  return {r, g, b};
}

const std::array<int, 3> Display::convert_rgb_to_yuv(const std::array<int, 3> rgb, const AVPixelFormat rgb_format, const AVColorSpace color_space, const AVColorRange color_range) {
  auto allocate_frame = [&](const AVPixelFormat format) -> AVFramePtr {
    AVFrame* raw_frame = av_frame_alloc();

    if (raw_frame == nullptr) {
      throw ffmpeg::Error("Couldn't allocate frame");
    }

    raw_frame->format = format;
    raw_frame->width = 1;
    raw_frame->height = 1;
    raw_frame->colorspace = color_space;
    raw_frame->color_range = color_range;

    ffmpeg::check(av_image_alloc(raw_frame->data, raw_frame->linesize, raw_frame->width, raw_frame->height, format, 64));

    return AVFramePtr(raw_frame, frame_deleter);
  };

  const AVPixelFormat yuv_format = use_10_bpc_ ? AV_PIX_FMT_YUV444P10 : AV_PIX_FMT_YUV444P;

  auto rgb_pixel_frame = allocate_frame(rgb_format);
  auto yuv_pixel_frame = allocate_frame(yuv_format);

  if (use_10_bpc_) {
    uint16_t* rgb_data = reinterpret_cast<uint16_t*>(rgb_pixel_frame->data[0]);

    auto extend_10_to_16_bit = [](const int value) { return static_cast<int>(expand_10_bpc_to_16_bit(static_cast<uint32_t>(value))); };

    rgb_data[0] = extend_10_to_16_bit(rgb[0]);
    rgb_data[1] = extend_10_to_16_bit(rgb[1]);
    rgb_data[2] = extend_10_to_16_bit(rgb[2]);
  } else {
    uint8_t* rgb_data = reinterpret_cast<uint8_t*>(rgb_pixel_frame->data[0]);

    rgb_data[0] = rgb[0];
    rgb_data[1] = rgb[1];
    rgb_data[2] = rgb[2];
  }

  FormatConverter rgb_to_yuv_converter(1, 1, 1, 1, rgb_format, yuv_format, color_space, color_range);
  rgb_to_yuv_converter(rgb_pixel_frame.get(), yuv_pixel_frame.get());

  if (use_10_bpc_) {
    auto y_data = reinterpret_cast<const uint16_t*>(yuv_pixel_frame->data[0]);
    auto u_data = reinterpret_cast<const uint16_t*>(yuv_pixel_frame->data[1]);
    auto v_data = reinterpret_cast<const uint16_t*>(yuv_pixel_frame->data[2]);

    return {y_data[0], u_data[0], v_data[0]};
  } else {
    return {yuv_pixel_frame->data[0][0], yuv_pixel_frame->data[1][0], yuv_pixel_frame->data[2][0]};
  }
}

std::string Display::format_pixel(const std::array<int, 3>& pixel) {
  std::string hex_pixel = use_10_bpc_ ? to_hex((pixel[0] << 20) | (pixel[1] << 10) | pixel[2], 8) : to_hex((pixel[0] << 16) | (pixel[1] << 8) | pixel[2], 6);

  return use_10_bpc_ ? string_sprintf("(%4d,%4d,%4d#%s)", pixel[0], pixel[1], pixel[2], hex_pixel.c_str()) : string_sprintf("(%3d,%3d,%3d#%s)", pixel[0], pixel[1], pixel[2], hex_pixel.c_str());
}

std::string Display::get_and_format_rgb_yuv_pixel(uint8_t* rgb_plane, const size_t pitch, const AVFrame* frame, const int x, const int y) {
  auto rgb_format = static_cast<AVPixelFormat>(frame->format);

  const std::array<int, 3> rgb = get_rgb_pixel(rgb_plane, pitch, x, y);
  const std::array<int, 3> yuv = convert_rgb_to_yuv(rgb, rgb_format, frame->colorspace, frame->color_range);

  return "RGB" + format_pixel(rgb) + ", YUV" + format_pixel(yuv);
}

AVFrame* crop_rgb_frame(const AVFrame* src, const SDL_Rect& roi, SDL_Rect* out_effective_roi = nullptr) {
  AVFrame* cropped_frame = av_frame_clone(src);

  if (!cropped_frame) {
    throw std::runtime_error("Unable to clone source frame");
  }

  int bpp = 0;
  if (src->format == AV_PIX_FMT_RGB24) {
    bpp = 3;
  } else if (src->format == AV_PIX_FMT_RGB48LE) {
    bpp = 6;
  } else {
    throw std::runtime_error("Unknown packed RGB format");
  }

  const int x = clamp_range(roi.x, 0, src->width - 1);
  const int y = clamp_range(roi.y, 0, src->height - 1);
  const int w = clamp_range(roi.w, 1, src->width - x);
  const int h = clamp_range(roi.h, 1, src->height - y);

  if (out_effective_roi != nullptr) {
    *out_effective_roi = {x, y, w, h};
  }

  cropped_frame->data[0] = cropped_frame->data[0] + y * cropped_frame->linesize[0] + x * bpp;
  cropped_frame->width = w;
  cropped_frame->height = h;
  return cropped_frame;
}

float* Display::rgb_to_grayscale(const uint8_t* plane, const size_t pitch, const int width, const int height) {
  float* grayscale_image = new float[width * height];
  float* p_out = grayscale_image;

  auto to_grayscale = [](const float r, const float g, const float b, const float normalization_factor) -> float { return (r * 0.299f + g * 0.587f + b * 0.114f) * normalization_factor; };

  if (use_10_bpc_) {
    for (int y = 0; y < height; y++) {
      const uint16_t* row = reinterpret_cast<const uint16_t*>(plane + y * pitch);
      for (int x = 0; x < (width * 3); x += 3) {
        const float r = static_cast<float>(rgb48_to_10_bpc(row[x]));
        const float g = static_cast<float>(rgb48_to_10_bpc(row[x + 1]));
        const float b = static_cast<float>(rgb48_to_10_bpc(row[x + 2]));
        *(p_out++) = to_grayscale(r, g, b, 1.f / 1023.f);
      }
    }
  } else {
    for (int y = 0; y < height; y++) {
      const uint8_t* row = plane + y * pitch;
      for (int x = 0; x < (width * 3); x += 3) {
        const float r = row[x];
        const float g = row[x + 1];
        const float b = row[x + 2];
        *(p_out++) = to_grayscale(r, g, b, 1.f / 255.f);
      }
    }
  }

  return grayscale_image;
}

float Display::compute_ssim_block(const float* left_plane, const float* right_plane, const int width, const int x_offset, const int y_offset, const int block_size) {
  const int block_elements = block_size * block_size;

  auto compute_mean = [&](const float* plane) {
    float sum = 0;

    for (int y = y_offset; y < (y_offset + block_size); y++) {
      const float* row = plane + y * width + x_offset;

      for (int x = 0; x < block_size; x++) {
        sum += *(row++);
      }
    }

    return sum / block_elements;
  };

  float mean1 = compute_mean(left_plane);
  float mean2 = compute_mean(right_plane);

  // compute variance and convariance
  float sum_var1 = 0, sum_var2 = 0, sum_covar = 0;

  for (int y = y_offset; y < (y_offset + block_size); y++) {
    const float* row1 = left_plane + y * width + x_offset;
    const float* row2 = right_plane + y * width + x_offset;

    for (int x = 0; x < block_size; x++) {
      float diff1 = *(row1++) - mean1;
      float diff2 = *(row2++) - mean2;

      sum_var1 += diff1 * diff1;
      sum_var2 += diff2 * diff2;
      sum_covar += diff1 * diff2;
    }
  }

  float variance1 = sum_var1 / block_elements;
  float variance2 = sum_var2 / block_elements;
  float covariance = sum_covar / block_elements;

  float geomtric_mean_variance12 = sqrtf(variance1 * variance2);

  // compute SSIM metrics
  static constexpr float k1 = 0.01f;
  static constexpr float k2 = 0.03f;
  static constexpr float c1 = k1 * k1;
  static constexpr float c2 = k2 * k2;
  static constexpr float c3 = c2 / 2.f;

  float luminance = (2.f * mean1 * mean2 + c1) / (mean1 * mean1 + mean2 * mean2 + c1);
  float contrast = (2.f * geomtric_mean_variance12 + c2) / (variance1 + variance2 + c2);
  float structure = (covariance + c3) / (geomtric_mean_variance12 + c3);

  return luminance * contrast * structure;
}

std::string Display::compute_ssim(const float* left_plane, const float* right_plane, const int width, const int height) {
  static constexpr int overlap = 4;
  static constexpr int block_size = 8;

  float ssim_sum = 0.0;
  int count = 0;

  for (int y = 0; y < height - (block_size - 1); y += block_size - overlap) {
    for (int x = 0; x < width - (block_size - 1); count++, x += block_size - overlap) {
      ssim_sum += compute_ssim_block(left_plane, right_plane, width, x, y, block_size);
    }
  }

  if (count == 0) {
    return "n/a";
  }

  const float ssim = ssim_sum / static_cast<float>(count);
  return string_sprintf("%.5f", ssim);
}

std::string Display::compute_psnr(const float* left_plane, const float* right_plane, const int width, const int height) {
  // compute MSE
  double mse = 0.0;

  for (int i = 0; i < (width * height); i++) {
    const float diff = *(left_plane++) - *(right_plane++);
    mse += static_cast<double>(diff) * static_cast<double>(diff);
  }

  mse /= static_cast<double>(width) * static_cast<double>(height);

  if (mse == 0) {
    return "inf";
  }

  // compute PSNR
  return string_sprintf("%.3f", -10.f * log10f(static_cast<float>(mse)));
}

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
  if (frame_side_data == nullptr || static_cast<size_t>(frame_side_data->size) < sizeof(AVContentLightMetadata)) {
    return false;
  }

  const AVContentLightMetadata* cll_metadata = reinterpret_cast<const AVContentLightMetadata*>(frame_side_data->data);
  if (max_cll != nullptr) {
    *max_cll = cll_metadata->MaxCLL;
  }
  if (max_fall != nullptr) {
    *max_fall = cll_metadata->MaxFALL;
  }
  return cll_metadata->MaxCLL > 0 || cll_metadata->MaxFALL > 0;
}

static std::string format_frame_content_light_value(const char* value) {
  if (value == nullptr || value[0] == '\0') {
    return "";
  }

  const std::string text = value;
  return text.find_first_not_of("0123456789") == std::string::npos ? text + " nits" : text;
}

static std::string get_frame_content_light_value(const AVFrame* frame, const char* metadata_key, const bool use_max_cll) {
  if (frame == nullptr) {
    return "";
  }

  const AVDictionaryEntry* entry = av_dict_get(frame->metadata, metadata_key, nullptr, 0);
  const std::string metadata_value = entry != nullptr ? format_frame_content_light_value(entry->value) : "";
  if (!metadata_value.empty()) {
    return metadata_value;
  }

  unsigned max_cll = 0;
  unsigned max_fall = 0;
  if (!get_content_light_metadata_from_frame(frame, &max_cll, &max_fall)) {
    return "";
  }

  const unsigned value = use_max_cll ? max_cll : max_fall;
  return value > 0 ? string_sprintf("%u nits", value) : "";
}

void Display::render_content_light_osd(const AVFrame* left_frame, const AVFrame* right_frame) {
  auto content_light_label = [](const VideoMetadata& metadata, const AVFrame* frame) -> std::string {
    std::string max_cll = get_frame_content_light_value(frame, "content_light_max_cll", true);
    std::string max_fall = get_frame_content_light_value(frame, "content_light_max_fall", false);

    if (max_cll.empty()) {
      max_cll = metadata.get(MetadataProperties::MAX_CLL, "");
    }
    if (max_fall.empty()) {
      max_fall = metadata.get(MetadataProperties::MAX_FALL, "");
    }

    if (max_cll.empty() && max_fall.empty()) {
      return "";
    }
    if (max_cll.empty()) {
      max_cll = "unknown";
    }
    if (max_fall.empty()) {
      max_fall = "unknown";
    }

    return string_sprintf("MaxCLL %s | MaxFALL %s", max_cll.c_str(), max_fall.c_str());
  };

  auto metadata_for_side = [&](const Side& side) -> const VideoMetadata& { return side.is_left() ? left_metadata_ : right_metadata_; };
  auto frame_for_side = [&](const Side& side) -> const AVFrame* { return side.is_left() ? left_frame : right_frame; };

  const std::string left_label = show_left_ ? content_light_label(metadata_for_side(displayed_left_side_), frame_for_side(displayed_left_side_)) : "";
  const std::string right_label = show_right_ ? content_light_label(metadata_for_side(displayed_right_side_), frame_for_side(displayed_right_side_)) : "";

  if (left_label.empty() && right_label.empty()) {
    return;
  }

  const int content_x = static_cast<int>(std::lround(static_cast<float>(content_window_.x) * drawable_to_window_width_factor_));
  const int content_y = static_cast<int>(std::lround(static_cast<float>(content_window_.y) * drawable_to_window_height_factor_));
  const int content_w = std::max(1, static_cast<int>(std::lround(static_cast<float>(content_window_.w) * drawable_to_window_width_factor_)));
  const int content_h = std::max(1, std::min(transport_content_bottom_drawable() - content_y, static_cast<int>(std::lround(static_cast<float>(content_window_.h) * drawable_to_window_height_factor_))));

  SDL_Rect left_area{content_x, content_y, content_w, content_h};
  SDL_Rect right_area{content_x, content_y, content_w, content_h};

  if (mode_ == Mode::HStack) {
    left_area.w = content_w / 2;
    right_area.x = content_x + left_area.w;
    right_area.w = content_w - left_area.w;
  } else if (mode_ == Mode::VStack) {
    left_area.h = content_h / 2;
    right_area.y = content_y + left_area.h;
    right_area.h = content_h - left_area.h;
  }

  const int margin = std::max(5, line1_y_);
  constexpr int hud_scanline_gap = 2;
  const int lower_hud_gap = std::max(0, TTF_FontHeight(small_font_) + double_border_extension_ + hud_scanline_gap);
  const int extra_bottom_offset = mode_ == Mode::VStack ? 0 : lower_hud_gap;

  auto draw_label = [&](const std::string& label, const SDL_Rect& area, const bool align_right) {
    if (label.empty() || area.w <= 0 || area.h <= 0) {
      return;
    }

    int text_w = 0;
    int text_h = 0;
    SDL_Texture* texture = get_cached_text_texture(small_font_, label, TEXT_COLOR, false, 0, text_w, text_h);
    if (texture == nullptr || text_w <= 0 || text_h <= 0) {
      return;
    }

    const int max_label_w = std::max(1, area.w - 2 * margin - double_border_extension_);
    const int visible_w = std::min(text_w, max_label_w);
    const int x = align_right ? area.x + area.w - margin - visible_w : area.x + margin;
    const int y = std::max(area.y + margin, area.y + area.h - margin - text_h - extra_bottom_offset);

    SDL_Rect fill_rect{x - border_extension_, y - border_extension_, visible_w + double_border_extension_, text_h + double_border_extension_};
    SDL_Rect src_rect{align_right && text_w > visible_w ? text_w - visible_w : 0, 0, visible_w, text_h};
    SDL_Rect text_rect{x, y, visible_w, text_h};

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA * 2);
    SDL_RenderFillRect(renderer_, &fill_rect);
    SDL_RenderCopy(renderer_, texture, &src_rect, &text_rect);
  };

  draw_label(left_label, left_area, false);
  draw_label(right_label, right_area, true);
}

void Display::render_metadata_overlay() {
  ensure_metadata_textures_current();

  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA * 3 / 2);
  SDL_RenderFillRect(renderer_, nullptr);

  const int table_width = drawable_width_ - HELP_TEXT_HORIZONTAL_MARGIN * 2;
  const int table_x = HELP_TEXT_HORIZONTAL_MARGIN;

  // Calculate the starting Y position to center the table vertically
  int y;

  if (mode_ == Mode::VStack && metadata_total_height_ < drawable_height_ / 2) {
    y = (drawable_height_ / 2 - metadata_total_height_) / 2;
  } else if (mode_ != Mode::VStack && metadata_total_height_ < drawable_height_) {
    y = (drawable_height_ - metadata_total_height_) / 2;
  } else {
    y = metadata_y_offset_ + 10;
  }

  for (size_t i = 0; i < metadata_textures_.size(); i++) {
    int w, h;
    SDL_QueryTexture(metadata_textures_[i], nullptr, nullptr, &w, &h);

    int x_offset = (table_width - w) / 2;

    SDL_Rect screen_area = {table_x + x_offset, y, w, h};
    SDL_RenderCopy(renderer_, metadata_textures_[i], nullptr, &screen_area);

    y += h + HELP_TEXT_LINE_SPACING;
  }
}

void Display::refresh_display_side_mapping() {
  displayed_left_side_ = swap_left_right_ ? RIGHT : LEFT;
  displayed_right_side_ = swap_left_right_ ? LEFT : RIGHT;
}

void Display::build_metadata_textures(const VideoMetadata& left_metadata, const VideoMetadata& right_metadata) {
  constexpr char TOKENIZER = ',';

  for (auto texture : metadata_textures_) {
    SDL_DestroyTexture(texture);
  }
  metadata_textures_.clear();
  metadata_total_height_ = 0;

  auto add_metadata_texture = [&](TTF_Font* font, const std::string& text, bool primary_color, bool is_header) {
    int h;

    // choose text color based on content type and alternating pattern
    SDL_Color text_color = is_header ? HELP_TEXT_PRIMARY_COLOR : (primary_color ? HELP_TEXT_PRIMARY_COLOR : HELP_TEXT_ALTERNATE_COLOR);

    // render text with word wrapping to fit available width
    SDL_Surface* surface = TTF_RenderUTF8_Blended_Wrapped(font, text.c_str(), text_color, drawable_width_ - HELP_TEXT_HORIZONTAL_MARGIN * 2);
    SDL_Texture* texture = create_texture_from_surface_counted(renderer_, surface);
    SDL_FreeSurface(surface);

    // get texture dimensions and accumulate total height for scrolling calculations
    SDL_QueryTexture(texture, nullptr, nullptr, nullptr, &h);
    metadata_total_height_ += h + HELP_TEXT_LINE_SPACING;

    metadata_textures_.push_back(texture);
  };

  // Calculate max length for column sizing
  auto calculate_max_length = [](const VideoMetadata& metadata) -> size_t {
    size_t max_length = 0;
    for (const auto& kv : metadata.properties) {
      // comma tokenize value and find max length among all tokens
      std::vector<std::string> tokens = string_split(kv.second, TOKENIZER);
      for (const auto& token : tokens) {
        max_length = std::max(max_length, token.length());
      }
    }
    return max_length;
  };

  auto left_max_length = calculate_max_length(left_metadata);
  auto right_max_length = calculate_max_length(right_metadata);

  const std::vector<std::string> properties(MetadataProperties::ALL, MetadataProperties::ALL + MetadataProperties::COUNT);

  // calculate available display width (accounting for margins)
  const int available_width = drawable_width_ - HELP_TEXT_HORIZONTAL_MARGIN * 2;

  // dynamic column width calculation
  constexpr int spacing = 2;

  // calculate initial column widths based on content
  int prop_cols = MetadataProperties::LONGEST + spacing;
  int left_cols = left_max_length + spacing;
  int right_cols = right_max_length + spacing;
  int total_cols = prop_cols + left_cols + right_cols;

  // determine character widths for both font sizes to choose optimal font
  const std::string test_text = "FOR COMPUTING THE AVERAGE CHARACTER WIDTHS, WE NEED TO TEST THE WIDTH OF A STRING";

  int char_width_small = 10;
  int char_width_big = 14;

  int text_width, text_height;

  if (TTF_SizeText(small_font_, test_text.c_str(), &text_width, &text_height) == 0) {
    char_width_small = text_width / test_text.length() + 1;
  }
  if (TTF_SizeText(big_font_, test_text.c_str(), &text_width, &text_height) == 0) {
    char_width_big = text_width / test_text.length() + 1;
  }

  // calculate how many characters can fit per line with each font
  const int max_cols_per_line_big = available_width / char_width_big;
  const int max_cols_per_line_small = available_width / char_width_small;

  // choose the largest font that can accommodate all columns
  const int char_width = max_cols_per_line_big >= total_cols ? char_width_big : char_width_small;
  auto font = max_cols_per_line_big >= total_cols ? big_font_ : small_font_;

  const int max_cols_per_line = available_width / char_width;

  // if content is too wide for the window, proportionally reduce column widths
  if (total_cols > max_cols_per_line) {
    const int overshoot = total_cols - max_cols_per_line;

    // distribute the overshoot proportionally across columns
    // property column gets priority (2x weight) since it's the least important
    const int prop_cols_overshoot = std::min(prop_cols, overshoot * prop_cols / total_cols * 2);
    const int left_cols_overshoot = std::max(0, overshoot - prop_cols_overshoot) * left_cols / (left_cols + right_cols);
    const int right_cols_overshoot = overshoot - prop_cols_overshoot - left_cols_overshoot;

    prop_cols -= prop_cols_overshoot;
    left_cols -= left_cols_overshoot;
    right_cols -= right_cols_overshoot;
  }

  // generate table header
  TTF_SetFontStyle(font, TTF_STYLE_ITALIC | TTF_STYLE_UNDERLINE);
  add_metadata_texture(font, string_sprintf("%-*s%-*s%-*s", prop_cols, "", left_cols, "LEFT", right_cols, "RIGHT"), true, false);
  TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

  bool primary_color = false;

  for (const auto& prop : properties) {
    std::string prop_value = to_upper_case(prop);

    // extract values for both videos
    std::string left_value = left_metadata.get(prop);
    std::string right_value = right_metadata.get(prop);

    // tokenize values by comma
    std::vector<std::string> left_tokens = string_split(left_value, TOKENIZER);
    std::vector<std::string> right_tokens = string_split(right_value, TOKENIZER);

    // determine how many lines we need for this property
    size_t max_tokens = std::max(left_tokens.size(), right_tokens.size());

    for (size_t i = 0; i < max_tokens; i++) {
      std::string current_prop_value = (i == 0) ? prop_value : "";
      std::string current_left_value = (i < left_tokens.size()) ? left_tokens[i] : "";
      std::string current_right_value = (i < right_tokens.size()) ? right_tokens[i] : "";

      // text truncation for narrow columns
      if (static_cast<int>(current_prop_value.length()) >= prop_cols) {
        current_prop_value = prop_cols > 1 ? current_prop_value.substr(0, prop_cols - 2) + "… " : "";
      }
      if (static_cast<int>(current_left_value.length()) >= left_cols) {
        current_left_value = "…" + current_left_value.substr(current_left_value.length() - left_cols + 2) + " ";
      }
      if (static_cast<int>(current_right_value.length()) >= right_cols) {
        current_right_value = "…" + current_right_value.substr(current_right_value.length() - right_cols + 2) + " ";
      }

      add_metadata_texture(font, string_sprintf("%-*s%-*s%-*s", prop_cols, current_prop_value.c_str(), left_cols, current_left_value.c_str(), right_cols, current_right_value.c_str()), primary_color, false);

      primary_color = !primary_color;
    }
  }
}

void Display::update_metadata(const VideoMetadata left_metadata, const VideoMetadata right_metadata) {
  left_metadata_ = left_metadata;
  right_metadata_ = right_metadata;

  metadata_dirty_ = true;
}

void Display::set_frame_rates(const double left_frame_rate, const double right_frame_rate) {
  left_frame_rate_ = left_frame_rate;
  right_frame_rate_ = right_frame_rate;
}

void Display::update_right_video(const std::string& right_file_name, const VideoMetadata right_metadata) {
  right_metadata_ = right_metadata;
  right_file_name_ = right_file_name;

  side_ui_[RIGHT.as_simple_index()].file_stem = strip_ffmpeg_patterns(get_file_stem(right_file_name));

  metadata_dirty_ = true;

  if (side_ui_[RIGHT.as_simple_index()].text_texture != nullptr) {
    SDL_DestroyTexture(side_ui_[RIGHT.as_simple_index()].text_texture);
  }

  SDL_Surface* text_surface = render_text_with_fallback(format_right_file_label(left_file_name_, right_file_name, active_right_index_ + 1));
  side_ui_[RIGHT.as_simple_index()].text_texture = create_texture_from_surface_counted(renderer_, text_surface);
  side_ui_[RIGHT.as_simple_index()].text_width = text_surface->w;
  side_ui_[RIGHT.as_simple_index()].text_height = text_surface->h;
  SDL_FreeSurface(text_surface);

  update_window_title_with_current_roi();
}

void Display::update_window_title_with_current_roi() {
  const std::string base_title = format_window_title(left_file_name_, right_file_name_);

  std::string title = base_title;

  auto format_roi_bbox = [](const char* label, const SDL_Rect& r) -> std::string { return string_sprintf("%s(%d,%d)-(%d,%d)", label, r.x, r.y, r.x + r.w - 1, r.y + r.h - 1); };

  if (mode_ == Mode::HStack || mode_ == Mode::VStack) {
    const auto rois = get_visible_rois_in_single_frame_coordinates();
    const SDL_Rect left_roi = rois.first;
    const SDL_Rect right_roi = rois.second;

    const bool left_off = left_roi.w <= 0 || left_roi.h <= 0;
    const bool right_off = right_roi.w <= 0 || right_roi.h <= 0;

    const bool left_full = !left_off && left_roi.x == 0 && left_roi.y == 0 && left_roi.w == video_width_ && left_roi.h == video_height_;
    const bool right_full = !right_off && right_roi.x == 0 && right_roi.y == 0 && right_roi.w == video_width_ && right_roi.h == video_height_;

    if (left_off || right_off || !left_full || !right_full) {
      title += "   ";

      const std::string left_roi_str = (!left_off && !left_full) ? format_roi_bbox("L", left_roi) : "";
      const std::string right_roi_str = (!right_off && !right_full) ? format_roi_bbox("R", right_roi) : "";

      title += left_roi_str;
      if (!left_roi_str.empty() && !right_roi_str.empty()) {
        title += " ";
      }
      title += right_roi_str;
    }
  } else {
    const SDL_Rect roi = get_visible_roi_in_single_frame_coordinates();
    const bool roi_is_full = (roi.x == 0 && roi.y == 0 && roi.w == video_width_ && roi.h == video_height_);
    if (!roi_is_full && roi.w > 0 && roi.h > 0) {
      title += string_sprintf("   %s", format_roi_bbox("", roi).c_str());
    }
  }

  if (title != last_window_title_) {
    SDL_SetWindowTitle(window_, title.c_str());
    last_window_title_ = title;
  }
}

SDL_Surface* Display::render_text_with_fallback(const std::string& text) {
  SDL_Surface* surface = TTF_RenderUTF8_Blended(small_font_, text.c_str(), TEXT_COLOR);

  if (!surface) {
    std::cerr << "Falling back to lower-quality rendering for '" << text << "'" << std::endl;

    surface = check_sdl(TTF_RenderUTF8_Solid(small_font_, text.c_str(), TEXT_COLOR), "text surface");
  }

  return surface;
}

void Display::ensure_metadata_textures_current() {
  if (metadata_dirty_ || (swap_left_right_ != last_swap_left_right_state_)) {
    last_swap_left_right_state_ = swap_left_right_;

    const VideoMetadata& left_meta = (displayed_left_side_.is_left()) ? left_metadata_ : right_metadata_;
    const VideoMetadata& right_meta = (displayed_right_side_.is_right()) ? right_metadata_ : left_metadata_;
    build_metadata_textures(left_meta, right_meta);

    metadata_dirty_ = false;
  }
}

SDL_Rect Display::get_left_selection_rect() const {
  const int x = std::min(selection_start_.x(), selection_end_.x());
  const int y = std::min(selection_start_.y(), selection_end_.y());
  const int w = std::abs(selection_end_.x() - selection_start_.x());
  const int h = std::abs(selection_end_.y() - selection_start_.y());

  const int clipped_x = std::max(0, x);
  const int clipped_y = std::max(0, y);
  const int clipped_w = std::min(w - (clipped_x - x), video_width_ - clipped_x);
  const int clipped_h = std::min(h - (clipped_y - y), video_height_ - clipped_y);

  return {clipped_x, clipped_y, clipped_w, clipped_h};
}

Vector2D Display::wrap_to_left_frame(const Vector2D& video_position) const {
  switch (mode_) {
    case Mode::HStack:
      return video_position - Vector2D(video_width_, 0);
    case Mode::VStack:
      return video_position - Vector2D(0, video_height_);
    default:
      break;
  }

  return video_position;
}

void Display::refresh_selection_end_from_mouse() {
  if (selection_state_ != SelectionState::Started) {
    return;
  }

  selection_end_ = window_to_video_position(mouse_x_, mouse_y_, compute_zoom_rect());

  if (selection_wrap_) {
    selection_end_ = wrap_to_left_frame(selection_end_);
  }
}

void Display::on_view_transform_changed() {
  // Zoom, pan, and layout changes can move the selection endpoint without a
  // new mouse event. Sample the live cursor, then recompute from the cache.
  SDL_GetMouseState(&mouse_x_, &mouse_y_);
  refresh_selection_end_from_mouse();
}

void Display::draw_selection_rect() {
  if (selection_state_ != SelectionState::Started) {
    return;
  }

  const auto zoom_rect = compute_zoom_rect();

  auto draw_rect = [this](const SDL_FRect& r, Uint8 r_val, Uint8 g_val, Uint8 b_val, int alpha_divider = 1) {
    // Draw semi-transparent overlay
    SDL_SetRenderDrawColor(renderer_, r_val / 2, g_val / 2, b_val / 2, 128 / alpha_divider);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_RenderFillRectF(renderer_, &r);

    // Draw border
    SDL_SetRenderDrawColor(renderer_, r_val, g_val, b_val, 255 / alpha_divider);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);
    SDL_RenderDrawRectF(renderer_, &r);
  };

  SDL_Rect selection_rect = get_left_selection_rect();
  SDL_FRect drawable_rect = video_rect_to_drawable_transform(video_to_zoom_space(selection_rect, zoom_rect));

  if (mode_ == Mode::Split) {
    if (crop_mode_) {
      switch (crop_target_side_) {
        case CropTargetSide::Right:
          draw_rect(drawable_rect, 128, 128, 255);
          break;
        case CropTargetSide::Both:
          draw_rect(drawable_rect, 255, 255, 255);
          break;
        default:
          draw_rect(drawable_rect, 255, 128, 128);
          break;
      }
    } else {
      draw_rect(drawable_rect, 255, 255, 255);
    }
    return;
  } else {
    if (!crop_mode_ || crop_target_side_ == CropTargetSide::Left || crop_target_side_ == CropTargetSide::Both) {
      draw_rect(drawable_rect, 255, 128, 128);
    } else {
      draw_rect(drawable_rect, 96, 96, 96, 3);
    }
  }

  // Draw right rectangle with appropriate offset
  switch (mode_) {
    case Mode::HStack:
      selection_rect.x += video_width_;
      break;
    case Mode::VStack:
      selection_rect.y += video_height_;
      break;
    default:
      break;
  }

  drawable_rect = video_rect_to_drawable_transform(video_to_zoom_space(selection_rect, zoom_rect));

  if (!crop_mode_ || crop_target_side_ == CropTargetSide::Right || crop_target_side_ == CropTargetSide::Both) {
    draw_rect(drawable_rect, 128, 128, 255);
  } else {
    draw_rect(drawable_rect, 96, 96, 96, 3);
  }
}

void Display::possibly_save_selected_area(const AVFrame* left_frame, const AVFrame* right_frame) {
  if (selection_state_ != SelectionState::Completed) {
    return;
  }

  const SDL_Rect selection_rect = get_left_selection_rect();

  if (selection_rect.w <= 0 || selection_rect.h <= 0) {
    std::cerr << "Selection rectangle is empty. Please make a valid selection." << std::endl;
  } else {
    save_selected_area(left_frame, right_frame, selection_rect);
  }

  selection_state_ = SelectionState::None;
  save_selected_area_ = false;
}

void Display::possibly_apply_crop() {
  if (selection_state_ != SelectionState::Completed) {
    return;
  }

  const SDL_Rect selection_rect = get_left_selection_rect();

  pending_crop_request_ = PendingCropRequest{};

  if (selection_rect.w <= 0 || selection_rect.h <= 0) {
    std::cerr << "Crop rectangle is empty. Please make a valid selection." << std::endl;
  } else {
    pending_crop_request_.rect = selection_rect;
    pending_crop_request_.valid = true;
    pending_crop_request_.swap_left_right = swap_left_right_;

    switch (crop_target_side_) {
      case CropTargetSide::Left:
        pending_crop_request_.apply_left = true;
        pending_crop_request_.right_target_index = active_right_index_;
        break;
      case CropTargetSide::Right:
        pending_crop_request_.apply_right = true;
        pending_crop_request_.right_target_index = active_right_index_;
        break;
      case CropTargetSide::Both:
        pending_crop_request_.apply_left = true;
        pending_crop_request_.apply_right = true;
        pending_crop_request_.right_target_index = active_right_index_;
        break;
      case CropTargetSide::Undefined:
        pending_crop_request_.valid = false;
        break;
    }
  }

  selection_state_ = SelectionState::None;
  crop_mode_ = false;
  crop_target_side_ = CropTargetSide::Undefined;
}

void Display::commit_crop_selection_for_copy() {
  if (!crop_mode_) {
    return;
  }
  if (selection_state_ == SelectionState::Started) {
    selection_state_ = SelectionState::Completed;
  }
  possibly_apply_crop();
}

void Display::save_selected_area(const AVFrame* left_frame, const AVFrame* right_frame, const SDL_Rect& selection_rect) {
  std::atomic_bool error_occurred(false);

  // Lambda for creating and initializing frames
  auto create_frame = [&](const int width, const int height, const AVFrame* source_frame) -> AVFrame* {
    AVFrame* frame = av_frame_alloc();
    frame->format = source_frame->format;
    frame->width = width;
    frame->height = height;
    frame->colorspace = source_frame->colorspace;
    frame->color_range = source_frame->color_range;
    av_frame_get_buffer(frame, 0);
    return frame;
  };

  AVFrame* left_selected = create_frame(selection_rect.w, selection_rect.h, left_frame);
  AVFrame* right_selected = create_frame(selection_rect.w, selection_rect.h, right_frame);
  AVFrame* concatenated = create_frame(selection_rect.w * 2, selection_rect.h, left_frame);

  const int pixel_size = use_10_bpc_ ? 3 * sizeof(uint16_t) : 3;

  for (int y = 0; y < selection_rect.h; y++) {
    const int src_y = selection_rect.y + y;
    const int dst_y = y;

    // Copy left frame data
    memcpy(left_selected->data[0] + dst_y * left_selected->linesize[0], left_frame->data[0] + src_y * left_frame->linesize[0] + selection_rect.x * pixel_size, selection_rect.w * pixel_size);

    // Copy right frame data
    memcpy(right_selected->data[0] + dst_y * right_selected->linesize[0], right_frame->data[0] + src_y * right_frame->linesize[0] + selection_rect.x * pixel_size, selection_rect.w * pixel_size);

    // Copy to concatenated frame
    memcpy(concatenated->data[0] + dst_y * concatenated->linesize[0], left_frame->data[0] + src_y * left_frame->linesize[0] + selection_rect.x * pixel_size, selection_rect.w * pixel_size);
    memcpy(concatenated->data[0] + dst_y * concatenated->linesize[0] + selection_rect.w * pixel_size, right_frame->data[0] + src_y * right_frame->linesize[0] + selection_rect.x * pixel_size, selection_rect.w * pixel_size);
  }

  const std::string& left_stem = side_ui_[displayed_left_side_.as_simple_index()].file_stem;
  const std::string& right_stem = side_ui_[displayed_right_side_.as_simple_index()].file_stem;
  const bool stems_equal = (left_stem == right_stem);
  const std::string left_filename = string_sprintf("%s%s_cutout_%04d.png", left_stem.c_str(), stems_equal ? "_left" : "", saved_selected_image_number_);
  const std::string right_filename = string_sprintf("%s%s_cutout_%04d.png", right_stem.c_str(), stems_equal ? "_right" : "", saved_selected_image_number_);
  const std::string concatenated_filename = string_sprintf("%s_%s_cutout_concat_%04d.png", left_stem.c_str(), right_stem.c_str(), saved_selected_image_number_);

  auto save_frame = [&](const AVFrame* frame, const std::string& filename) { return write_png(frame, filename, error_occurred); };

  std::thread save_left_thread(save_frame, left_selected, left_filename);
  std::thread save_right_thread(save_frame, right_selected, right_filename);
  std::thread save_concatenated_thread(save_frame, concatenated, concatenated_filename);

  save_left_thread.join();
  save_right_thread.join();
  save_concatenated_thread.join();

  av_frame_free(&left_selected);
  av_frame_free(&right_selected);
  av_frame_free(&concatenated);

  if (!error_occurred) {
    std::cout << "Saved " << string_sprintf("%s, %s and %s", left_filename.c_str(), right_filename.c_str(), concatenated_filename.c_str()) << std::endl;

    saved_selected_image_number_++;
  }
}

namespace {
// Opt-in refresh section timers (VIDEO_COMPARE_PERF_LOG); one bool test per mark when disabled.
struct RefreshSectionClock {
  const bool on;
  int64_t last;
  RefreshSectionClock() : on(PerfMetrics::instance().enabled()), last(on ? PerfMetrics::now_us() : 0) {}
  void mark(const char* name) {
    if (!on) {
      return;
    }
    const int64_t now = PerfMetrics::now_us();
    PerfMetrics::instance().record_value(name, static_cast<double>(now - last), "us");
    last = now;
  }
};
}  // namespace

bool Display::frame_matches_canvas(const AVFrame* frame) const {
  return frame->width == video_width_ && frame->height == video_height_ && frame->format == (use_10_bpc_ ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24);
}

bool Display::possibly_refresh(const AVFrame* left_frame, const AVFrame* right_frame) {
  PerfScopedTimer refresh_timer("display.possibly_refresh_us");
  RefreshSectionClock refresh_sections;
  clear_temporary_text_textures();
  poll_update_status();
  flush_pending_preferences(false);
  maybe_auto_switch_right_video();

  if (!frame_matches_canvas(left_frame) || !frame_matches_canvas(right_frame)) {
    PerfMetrics::instance().increment_counter("display.refresh_skipped_stale_frame");
    return false;
  }

  const std::string left_frame_key = FrameMetadata::require_key(left_frame);
  const std::string right_frame_key = FrameMetadata::require_key(right_frame);

  const bool has_updated_left_frame = previous_left_frame_key_ != left_frame_key;
  const bool has_updated_right_frame = previous_right_frame_key_ != right_frame_key;

  // Callers pass visual-left/right after Swap. Recover the original left-input (seek master)
  // for Dynamic DAR; do not use visual-left.
  const AVFrame* reference_frame = swap_left_right_ ? right_frame : left_frame;
  const std::string& reference_frame_key = swap_left_right_ ? right_frame_key : left_frame_key;

  bool dynamic_layout_changed = false;
  AVRational reference_dar{};

  // A frame's DAR cannot change without its key (pts:filter generation) changing: only a new reference frame is read.
  const bool reference_frame_changed = reference_frame_key != reference_display_aspect_frame_key_;
  if (reference_frame_changed) {
    reference_display_aspect_frame_key_ = reference_frame_key;
  }

  if (reference_frame_changed && FrameMetadata::try_display_aspect_ratio(reference_frame, &reference_dar)) {
    const bool dar_changed = !has_reference_display_aspect_ || av_cmp_q(reference_dar, reference_display_aspect_) != 0;
    if (dar_changed) {
      reference_display_aspect_ = reference_dar;
      has_reference_display_aspect_ = true;

      if (aspect_view_mode_ == AspectViewMode::Dynamic) {
        update_content_window_layout();
        dynamic_layout_changed = true;
      }
    }
  }

  // Redraw only while the Auto sync button is animating (Searching) or when its result expires: false when idle.
  const bool auto_sync_ui_redraw = auto_sync_ui_needs_redraw();

  if (!input_received_ && !has_updated_left_frame && !has_updated_right_frame && !timer_based_update_performed_ && pending_message_.empty() && !dynamic_layout_changed && !auto_sync_ui_redraw) {
    PerfMetrics::instance().increment_counter("display.refresh_skipped_no_change");
    return false;
  }

  visual_left_pre_canvas_size_ = {FrameMetadata::get_original_width(left_frame, 0), FrameMetadata::get_original_height(left_frame, 0)};
  visual_right_pre_canvas_size_ = {FrameMetadata::get_original_width(right_frame, 0), FrameMetadata::get_original_height(right_frame, 0)};

  std::array<uint8_t*, 3> planes_left{left_frame->data[0], left_frame->data[1], left_frame->data[2]};
  std::array<uint8_t*, 3> planes_right{right_frame->data[0], right_frame->data[1], right_frame->data[2]};
  std::array<size_t, 3> pitches_left{static_cast<size_t>(left_frame->linesize[0]), static_cast<size_t>(left_frame->linesize[1]), static_cast<size_t>(left_frame->linesize[2])};
  std::array<size_t, 3> pitches_right{static_cast<size_t>(right_frame->linesize[0]), static_cast<size_t>(right_frame->linesize[1]), static_cast<size_t>(right_frame->linesize[2])};

  // init 10 bpc temp buffers
  if (use_10_bpc_) {
    if (left_buffer_ == nullptr) {
      left_buffer_ = new uint32_t[pitches_left[0] * video_height_ / 4];
      left_planes_ = {left_buffer_, nullptr, nullptr};
    }
    if (right_buffer_ == nullptr) {
      right_buffer_ = new uint32_t[pitches_right[0] * video_height_ / 4];
      right_planes_ = {right_buffer_, nullptr, nullptr};
    }
  }

  const bool compare_mode = show_left_ && show_right_;

  const auto zoom_rect = compute_zoom_rect();

  update_window_title_with_current_roi();

  const Vector2D mouse_video_pos = window_to_video_position(mouse_x_, mouse_y_, zoom_rect);
  const int mouse_video_x = mouse_video_pos.x();
  const int mouse_video_y = mouse_video_pos.y();

  // print pixel position in original video coordinates and RGB+YUV color value
  if (print_mouse_position_and_color_) {
    const bool print_left_pixel = mouse_video_x >= 0 && mouse_video_x < video_width_ && mouse_video_y >= 0 && mouse_video_y < video_height_;

    bool print_right_pixel;

    switch (mode_) {
      case Mode::HStack:
        print_right_pixel = mouse_video_x >= video_width_ && mouse_video_x < (2 * video_width_) && mouse_video_y >= 0 && mouse_video_y < video_height_;
        break;
      case Mode::VStack:
        print_right_pixel = mouse_video_x >= 0 && mouse_video_x < video_width_ && mouse_video_y >= video_height_ && mouse_video_y < (video_height_ * 2);
        break;
      default:
        print_right_pixel = print_left_pixel;
    }

    if (print_left_pixel || print_right_pixel) {
      const int pixel_video_x = mouse_video_x % video_width_;
      const int pixel_video_y = mouse_video_y % video_height_;

      auto get_original_dimensions = [&](const AVFrame* frame) -> std::pair<int, int> { return {FrameMetadata::get_original_width(frame, frame->width), FrameMetadata::get_original_height(frame, frame->height)}; };

      auto original_left_dims = get_original_dimensions(left_frame);
      auto original_right_dims = get_original_dimensions(right_frame);

      auto format_content_coord = [&](const std::pair<int, int>& original_dims) {
        int content_x = 0;
        int content_y = 0;
        if (!canvas_point_to_content(conversion_fit_, video_width_, video_height_, original_dims.first, original_dims.second, pixel_video_x, pixel_video_y, &content_x, &content_y)) {
          return std::string("[padding]");
        }
        return string_sprintf("[%4d,%4d]", content_x, content_y);
      };

      std::cout << "Left:  " << format_content_coord(original_left_dims);
      std::cout << ", " << get_and_format_rgb_yuv_pixel(planes_left[0], pitches_left[0], left_frame, pixel_video_x, pixel_video_y);
      std::cout << " - ";
      std::cout << "Right: " << format_content_coord(original_right_dims);
      std::cout << ", " << get_and_format_rgb_yuv_pixel(planes_right[0], pitches_right[0], right_frame, pixel_video_x, pixel_video_y);
      std::cout << std::endl;
    }

    print_mouse_position_and_color_ = false;
  }

  // print image similarity metrics
  if (print_image_similarity_metrics_) {
    if (conversion_fit_ == ConversionFit::Native && !metrics_padding_warned_) {
      const int left_orig_w = FrameMetadata::get_original_width(left_frame, left_frame->width);
      const int left_orig_h = FrameMetadata::get_original_height(left_frame, left_frame->height);
      const int right_orig_w = FrameMetadata::get_original_width(right_frame, right_frame->width);
      const int right_orig_h = FrameMetadata::get_original_height(right_frame, right_frame->height);
      const bool has_padding = (left_orig_w > 0 && left_orig_h > 0 && (left_orig_w < video_width_ || left_orig_h < video_height_)) || (right_orig_w > 0 && right_orig_h > 0 && (right_orig_w < video_width_ || right_orig_h < video_height_));
      if (has_padding) {
        std::cerr << "Objective metrics may include conversion-canvas padding in native fit mode." << std::endl;
        metrics_padding_warned_ = true;
      }
    }
    SDL_Rect roi = get_visible_roi_in_single_frame_coordinates();

    if (roi.w <= 0 || roi.h <= 0) {
      std::cerr << "ROI is empty, skipping metrics calculation" << std::endl;
    } else {
      SDL_Rect effective_roi_left{}, effective_roi_right{};

      AVFrame* left_crop = crop_rgb_frame(left_frame, roi, &effective_roi_left);
      AVFrame* right_crop = crop_rgb_frame(right_frame, roi, &effective_roi_right);

      // assert dimensions are the same
      if (!SDL_RectEquals(&effective_roi_left, &effective_roi_right)) {
        std::cerr << "Error: Left and right effective ROIs are different" << std::endl;
      } else {
        // compute metrics
        const int crop_width = effective_roi_left.w;
        const int crop_height = effective_roi_left.h;

        float* left_gray = rgb_to_grayscale(left_crop->data[0], left_crop->linesize[0], crop_width, crop_height);
        float* right_gray = rgb_to_grayscale(right_crop->data[0], right_crop->linesize[0], crop_width, crop_height);

        const std::string psnr = compute_psnr(left_gray, right_gray, crop_width, crop_height);
        const std::string ssim = compute_ssim(left_gray, right_gray, crop_width, crop_height);
        const std::string vmaf = (left_crop && right_crop) ? VMAFCalculator::instance().compute(left_crop, right_crop) : "n/a";

        const std::string roi_str =
            (crop_width < video_width_ || crop_height < video_height_) ? string_sprintf("  (%d,%d)-(%d,%d)", effective_roi_left.x, effective_roi_left.y, effective_roi_left.x + crop_width - 1, effective_roi_left.y + crop_height - 1) : "";

        std::cout << string_sprintf("Metrics: [%s|%s] PSNR(%s), SSIM(%s), VMAF(%s)%s", format_position(ffmpeg::pts_in_secs(left_frame), false).c_str(), format_position(ffmpeg::pts_in_secs(right_frame), false).c_str(), psnr.c_str(),
                                    ssim.c_str(), vmaf.c_str(), roi_str.c_str())
                  << std::endl;

        delete[] left_gray;
        delete[] right_gray;
      }

      if (left_crop) {
        av_frame_free(&left_crop);
      }
      if (right_crop) {
        av_frame_free(&right_crop);
      }
    }

    print_image_similarity_metrics_ = false;
  }

  // Build missing transport icon textures now, while no command is queued (see transport_button_art::prepare_*).
  warm_transport_icon_textures();

  refresh_sections.mark("display.refresh.pre_us");
  // clear everything
  SDL_SetRenderDrawColor(renderer_, BACKGROUND_COLOR.r, BACKGROUND_COLOR.g, BACKGROUND_COLOR.b, BACKGROUND_COLOR.a);
  SDL_RenderClear(renderer_);

  // mouse video x-position stretched to the active content area (letterboxed in fullscreen)
  const float content_mouse_x = static_cast<float>(mouse_x_ - content_window_.x);
  const float safe_content_window_w = static_cast<float>(std::max(1, content_window_.w));
  const float full_ws_mouse_video_x = (content_mouse_x * safe_content_window_w / std::max(1.0F, safe_content_window_w - 1.0F)) * video_to_window_width_factor_;

  // mouse x-position in video coordinates
  const float video_mouse_x = (full_ws_mouse_video_x - zoom_rect.start.x()) * static_cast<float>(video_width_) / zoom_rect.size.x();

  // the nearest texel border to the mouse x-position in window coordinates
  const float video_texel_clamped_mouse_x = static_cast<float>(content_window_.x) + (std::round(video_mouse_x) * zoom_rect.size.x() / static_cast<float>(video_width_) + zoom_rect.start.x()) / video_to_window_width_factor_;

  if (show_left_ || show_right_) {
    const int split_x = (compare_mode && mode_ == Mode::Split) ? clamp_range(std::round(video_mouse_x), 0.0F, float(video_width_)) : show_left_ ? video_width_ : 0;
    const std::string left_texture_key = "video|" + left_frame_key;
    std::string right_texture_key = "video|" + right_frame_key;
    if (subtraction_mode_) {
      right_texture_key = "diff|" + left_frame_key + "|" + right_frame_key + "|" + std::to_string(static_cast<int>(diff_mode_)) + "|" + (diff_luma_only_ ? "1" : "0");
    }

    const bool video_upload_cache_enabled = !disable_video_texture_upload_cache_;
    const bool upload_state_usable = video_upload_cache_enabled && video_texture_upload_state_.valid && video_texture_upload_state_.mode == mode_;
    const int previous_split_x = upload_state_usable ? clamp_range(video_texture_upload_state_.split_x, 0, video_width_) : 0;
    bool next_left_region_uploaded = upload_state_usable && video_texture_upload_state_.left_region_uploaded && video_texture_upload_state_.left_key == left_texture_key;
    bool next_right_region_uploaded = upload_state_usable && video_texture_upload_state_.right_region_uploaded && video_texture_upload_state_.right_key == right_texture_key;
    auto& metrics = PerfMetrics::instance();

    auto record_upload_skip = [&](const std::string& side) {
      if (metrics.enabled()) {
        metrics.increment_counter("display.video_texture_upload_skipped_" + side);
      }
    };

    auto record_delta_upload = [&](const std::string& side) {
      if (metrics.enabled()) {
        metrics.increment_counter("display.video_texture_upload_delta_" + side);
      }
    };

    auto upload_left_region = [&](const SDL_Rect& texture_rect, const SDL_Rect& roi, const std::string& message) {
      if (texture_rect.w <= 0 || texture_rect.h <= 0 || roi.w <= 0 || roi.h <= 0) {
        return;
      }

      if (use_10_bpc_) {
        convert_to_packed_10_bpc(planes_left, pitches_left, left_planes_, pitches_left, roi);
        update_texture(&texture_rect, left_planes_[0] + roi.x, pitches_left[0], message);
      } else {
        update_texture(&texture_rect, planes_left[0] + roi.x * 3, pitches_left[0], message);
      }
    };

    auto upload_right_region = [&](const SDL_Rect& texture_rect, const SDL_Rect& roi, const std::string& message) {
      if (texture_rect.w <= 0 || texture_rect.h <= 0 || roi.w <= 0 || roi.h <= 0) {
        return;
      }

      if (subtraction_mode_) {
        update_difference(planes_left, pitches_left, planes_right, pitches_right, roi.x);

        if (use_10_bpc_) {
          convert_to_packed_10_bpc(diff_planes_, diff_pitches_, right_planes_, pitches_right, roi, true);
          update_texture(&texture_rect, right_planes_[0] + roi.x, pitches_right[0], message);
        } else {
          update_texture(&texture_rect, diff_planes_[0] + roi.x * 3, diff_pitches_[0], message);
        }
      } else {
        if (use_10_bpc_) {
          convert_to_packed_10_bpc(planes_right, pitches_right, right_planes_, pitches_right, roi);
          update_texture(&texture_rect, right_planes_[0] + roi.x, pitches_right[0], message);
        } else {
          update_texture(&texture_rect, planes_right[0] + roi.x * 3, pitches_right[0], message);
        }
      }
    };

    // update video
    if (show_left_ && (split_x > 0)) {
      const SDL_Rect tex_render_quad_left = {0, 0, split_x, video_height_};
      const SDL_FRect screen_render_quad_left = video_rect_to_drawable_transform(video_to_zoom_space(tex_render_quad_left, zoom_rect));

      const bool left_key_changed = !upload_state_usable || video_texture_upload_state_.left_key != left_texture_key;
      if (!video_upload_cache_enabled) {
        if (input_received_ || has_updated_left_frame) {
          const SDL_Rect roi = {0, 0, split_x, video_height_};
          upload_left_region(tex_render_quad_left, roi, "left update (upload cache disabled)");
        }
      } else if (mode_ == Mode::Split) {
        if (left_key_changed) {
          const SDL_Rect roi = {0, 0, split_x, video_height_};
          upload_left_region(tex_render_quad_left, roi, "left update (new frame, split mode)");
        } else if (split_x > previous_split_x) {
          const SDL_Rect delta = {previous_split_x, 0, split_x - previous_split_x, video_height_};
          upload_left_region(delta, delta, "left update (split delta)");
          record_delta_upload("left");
        } else {
          record_upload_skip("left");
        }
      } else {
        const bool left_region_uploaded = upload_state_usable && video_texture_upload_state_.left_region_uploaded && video_texture_upload_state_.left_key == left_texture_key;
        if (!left_region_uploaded) {
          const SDL_Rect roi = {0, 0, video_width_, video_height_};
          upload_left_region(tex_render_quad_left, roi, "left update (video mode)");
          next_left_region_uploaded = true;
        } else {
          record_upload_skip("left");
        }
      }

      check_sdl(SDL_RenderCopyF(renderer_, get_video_texture(), &tex_render_quad_left, &screen_render_quad_left) == 0, "left video texture render copy");
    }
    if (show_right_ && ((split_x < video_width_) || mode_ != Mode::Split)) {
      const int start_right = (mode_ == Mode::Split) ? std::max(split_x, 0) : 0;
      const int right_x_offset = (mode_ == Mode::HStack) ? video_width_ : 0;
      const int right_y_offset = (mode_ == Mode::VStack) ? video_height_ : 0;

      const SDL_Rect tex_render_quad_right = {right_x_offset + start_right, right_y_offset, (video_width_ - start_right), video_height_};
      const SDL_Rect roi = {start_right, 0, (video_width_ - start_right), video_height_};
      const SDL_FRect screen_render_quad_right = video_rect_to_drawable_transform(video_to_zoom_space(tex_render_quad_right, zoom_rect));

      const bool right_key_changed = !upload_state_usable || video_texture_upload_state_.right_key != right_texture_key;
      if (!video_upload_cache_enabled) {
        if (input_received_ || has_updated_right_frame || (subtraction_mode_ && has_updated_left_frame)) {
          upload_right_region(tex_render_quad_right, roi, subtraction_mode_ ? "right update (subtraction mode, upload cache disabled)" : "right update (upload cache disabled)");
        }
      } else if (mode_ == Mode::Split) {
        const bool split_changed = upload_state_usable && split_x != previous_split_x;
        if (right_key_changed || (subtraction_mode_ && split_changed)) {
          upload_right_region(tex_render_quad_right, roi, right_key_changed ? "right update (new frame, split mode)" : "right update (subtraction split refresh)");
        } else if (split_x < previous_split_x) {
          const SDL_Rect delta_texture_rect = {split_x, 0, previous_split_x - split_x, video_height_};
          const SDL_Rect delta_roi = {split_x, 0, previous_split_x - split_x, video_height_};
          upload_right_region(delta_texture_rect, delta_roi, "right update (split delta)");
          record_delta_upload("right");
        } else {
          record_upload_skip("right");
        }
      } else {
        const bool right_region_uploaded = upload_state_usable && video_texture_upload_state_.right_region_uploaded && video_texture_upload_state_.right_key == right_texture_key;
        if (!right_region_uploaded) {
          upload_right_region(tex_render_quad_right, roi, subtraction_mode_ ? "right update (subtraction mode)" : "right update (video mode)");
          next_right_region_uploaded = true;
        } else {
          record_upload_skip("right");
        }
      }

      check_sdl(SDL_RenderCopyF(renderer_, get_video_texture(), &tex_render_quad_right, &screen_render_quad_right) == 0, "right video texture render copy");
    }

    if (video_upload_cache_enabled) {
      video_texture_upload_state_.valid = true;
      video_texture_upload_state_.mode = mode_;
      video_texture_upload_state_.left_key = left_texture_key;
      video_texture_upload_state_.right_key = right_texture_key;
      video_texture_upload_state_.split_x = split_x;
      if (mode_ == Mode::Split) {
        video_texture_upload_state_.left_region_uploaded = false;
        video_texture_upload_state_.right_region_uploaded = false;
      } else {
        video_texture_upload_state_.left_region_uploaded = next_left_region_uploaded;
        video_texture_upload_state_.right_region_uploaded = next_right_region_uploaded;
      }
    } else {
      invalidate_video_texture_upload_state();
    }
  }
  const int mouse_drawable_x = std::round(video_texel_clamped_mouse_x * drawable_to_window_width_factor_);
  const int mouse_drawable_y = std::round(static_cast<float>(mouse_y_) * drawable_to_window_height_factor_);

  const int drawable_content_bottom = transport_content_bottom_drawable();

  refresh_sections.mark("display.refresh.video_us");
  // zoomed area
  const int dst_zoomed_size = static_cast<int>(std::round(std::min(drawable_width_, drawable_content_bottom) * 0.5F)) & -2;  // size must be an even number of pixels
  const int dst_half_zoomed_size = dst_zoomed_size / 2;

  if (zoom_left_ || zoom_right_) {
    const int src_zoomed_size = 64;
    const int src_half_zoomed_size = src_zoomed_size / 2;

    SDL_Rect src_zoomed_area = {clamp_range(mouse_drawable_x - src_half_zoomed_size, 0, drawable_width_ - src_zoomed_size - 1), clamp_range(mouse_drawable_y - src_half_zoomed_size, 0, drawable_height_ - src_zoomed_size - 1),
                                src_zoomed_size, src_zoomed_size};

    SDL_Surface* render_surface = SDL_CreateRGBSurface(0, src_zoomed_size, src_zoomed_size, 32, 0, 0, 0, 0);
    SDL_RenderReadPixels(renderer_, &src_zoomed_area, render_surface->format->format, render_surface->pixels, render_surface->pitch);
    SDL_Texture* render_texture = create_texture_from_surface_counted(renderer_, render_surface);

    if (zoom_left_) {
      const SDL_Rect dst_zoomed_area = {0, drawable_content_bottom - dst_zoomed_size, dst_zoomed_size, dst_zoomed_size};
      SDL_RenderCopy(renderer_, render_texture, nullptr, &dst_zoomed_area);
    }
    if (zoom_right_) {
      const SDL_Rect dst_zoomed_area = {drawable_width_ - dst_zoomed_size, drawable_content_bottom - dst_zoomed_size, dst_zoomed_size, dst_zoomed_size};
      SDL_RenderCopy(renderer_, render_texture, nullptr, &dst_zoomed_area);
    }

    SDL_DestroyTexture(render_texture);
    SDL_FreeSurface(render_surface);
  }

  timer_based_update_performed_ = false;

  SDL_Rect fill_rect;
  SDL_Rect text_rect;
  SDL_Surface* text_surface;

  refresh_sections.mark("display.refresh.zoom_us");
  if (show_hud_) {
    static constexpr int HUD_SCANLINE_GAP = 2;

    const float left_position = ffmpeg::pts_in_secs(left_frame);
    const float right_position = ffmpeg::pts_in_secs(right_frame);
    const float left_sync_position = sync_pts_in_secs(left_frame);
    const float right_sync_position = sync_pts_in_secs(right_frame);
    const float left_progress = left_position + ffmpeg::frame_duration_in_secs(left_frame);
    const float right_progress = right_position + ffmpeg::frame_duration_in_secs(right_frame);

    // render background rectangles and text on top
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

    if (show_left_) {
      // file name and current position of left video
      const std::string left_picture_type(1, av_get_picture_type_char(left_frame->pict_type));
      const std::string left_pos_str = format_position(left_position, true) + " " + left_picture_type + format_position_difference(left_sync_position, right_sync_position);
      int left_position_text_width = 0;
      int left_position_text_height = 0;
      SDL_Texture* left_position_text_texture = get_cached_text_texture(small_font_, left_pos_str, POSITION_COLOR, false, 0, left_position_text_width, left_position_text_height);
      int left_frame_text_width = 0;
      int left_frame_text_height = 0;
      SDL_Texture* left_frame_text_texture = get_cached_text_texture(small_font_, hud_frame_number_text(left_frame, displayed_left_side_.is_left() ? left_frame_rate_ : right_frame_rate_), POSITION_COLOR, false, 0, left_frame_text_width,
                                                                     left_frame_text_height);

      if (mode_ == Mode::VStack) {
        if (left_position_text_texture != nullptr) {
          render_text(line1_y_, line1_y_, left_position_text_texture, left_position_text_width, left_position_text_height, border_extension_, true);
        }
        const int left_frame_row_y = line1_y_ + left_position_text_height + double_border_extension_ + HUD_SCANLINE_GAP;
        if (left_frame_text_texture != nullptr) {
          render_text(line1_y_, left_frame_row_y, left_frame_text_texture, left_frame_text_width, left_frame_text_height, border_extension_, true);
        }
        const int left_file_row_y = left_frame_row_y + left_frame_text_height + double_border_extension_ + HUD_SCANLINE_GAP;
        render_text(line1_y_, left_file_row_y, side_ui_[displayed_left_side_.as_simple_index()].text_texture, side_ui_[displayed_left_side_.as_simple_index()].text_width, side_ui_[displayed_left_side_.as_simple_index()].text_height,
                    border_extension_, true);
      } else {
        render_text(line1_y_, line1_y_, side_ui_[displayed_left_side_.as_simple_index()].text_texture, side_ui_[displayed_left_side_.as_simple_index()].text_width, side_ui_[displayed_left_side_.as_simple_index()].text_height,
                    border_extension_, true);
        const int left_position_row_y = line1_y_ + side_ui_[displayed_left_side_.as_simple_index()].text_height + double_border_extension_ + HUD_SCANLINE_GAP;
        if (left_position_text_texture != nullptr) {
          render_text(line1_y_, left_position_row_y, left_position_text_texture, left_position_text_width, left_position_text_height, border_extension_, true);
        }
        if (left_frame_text_texture != nullptr) {
          const int left_frame_row_y = left_position_row_y + left_position_text_height + double_border_extension_ + HUD_SCANLINE_GAP;
          render_text(line1_y_, left_frame_row_y, left_frame_text_texture, left_frame_text_width, left_frame_text_height, border_extension_, true);
        }
      }
    }
    if (show_right_) {
      // file name and current position of right video
      const std::string right_picture_type(1, av_get_picture_type_char(right_frame->pict_type));
      const std::string right_pos_str = format_position(right_position, true) + " " + right_picture_type + format_position_difference(right_sync_position, left_sync_position);
      int right_position_text_width = 0;
      int right_position_text_height = 0;
      SDL_Texture* right_position_text_texture = get_cached_text_texture(small_font_, right_pos_str, POSITION_COLOR, false, 0, right_position_text_width, right_position_text_height);
      int right_frame_text_width = 0;
      int right_frame_text_height = 0;
      SDL_Texture* right_frame_text_texture = get_cached_text_texture(small_font_, hud_frame_number_text(right_frame, displayed_right_side_.is_left() ? left_frame_rate_ : right_frame_rate_), POSITION_COLOR, false, 0,
                                                                      right_frame_text_width, right_frame_text_height);

      int text1_x;
      int text1_y;
      int text2_x;
      int text2_y;
      int text3_x;
      int text3_y;

      if (mode_ == Mode::VStack) {
        // Bottom-left block: file name, frame number, time (time stays on the outer edge).
        text1_x = line1_y_;
        text2_x = line1_y_;
        text3_x = line1_y_;
        text2_y = drawable_content_bottom - line1_y_ - side_ui_[displayed_right_side_.as_simple_index()].text_height;
        text3_y = text2_y - right_frame_text_height - double_border_extension_ - HUD_SCANLINE_GAP;
        text1_y = text3_y - side_ui_[displayed_right_side_.as_simple_index()].text_height - double_border_extension_ - HUD_SCANLINE_GAP;
      } else {
        text1_x = drawable_width_ - line1_y_ - side_ui_[displayed_right_side_.as_simple_index()].text_width;
        text1_y = line1_y_;
        text2_x = drawable_width_ - line1_y_ - right_position_text_width;
        text2_y = line1_y_ + side_ui_[displayed_right_side_.as_simple_index()].text_height + double_border_extension_ + HUD_SCANLINE_GAP;
        text3_x = drawable_width_ - line1_y_ - right_frame_text_width;
        text3_y = text2_y + right_position_text_height + double_border_extension_ + HUD_SCANLINE_GAP;
      }

      render_text(text1_x, text1_y, side_ui_[displayed_right_side_.as_simple_index()].text_texture, side_ui_[displayed_right_side_.as_simple_index()].text_width, side_ui_[displayed_right_side_.as_simple_index()].text_height,
                  border_extension_, false);
      if (right_position_text_texture != nullptr) {
        render_text(text2_x, text2_y, right_position_text_texture, right_position_text_width, right_position_text_height, border_extension_, false);
      }
      if (right_frame_text_texture != nullptr) {
        render_text(text3_x, text3_y, right_frame_text_texture, right_frame_text_width, right_frame_text_height, border_extension_, false);
      }
    }
    // zoom factor
    std::string zoom_factor_str;
    const uint64_t global_zoom_factor_rounded = lrintf(global_zoom_factor_ * 1000);
    int global_zoom_factor_trailing_zeros = (global_zoom_factor_rounded % 10) > 0 ? 0 : 1;
    global_zoom_factor_trailing_zeros += (global_zoom_factor_rounded % 100) > 0 ? 0 : 1;
    global_zoom_factor_trailing_zeros += (global_zoom_factor_rounded % 1000) > 0 ? 0 : 1;

    if (global_zoom_factor_ < 1e-1 || (global_zoom_factor_trailing_zeros == 0 && global_zoom_factor_rounded < 1000)) {
      zoom_factor_str = string_sprintf("x%1.3f", global_zoom_factor_);
    } else if (global_zoom_factor_trailing_zeros <= 1 && global_zoom_factor_rounded < 10000) {
      zoom_factor_str = string_sprintf("x%1.2f", global_zoom_factor_);
    } else if (global_zoom_factor_trailing_zeros <= 2 && global_zoom_factor_rounded < 100000) {
      zoom_factor_str = string_sprintf("x%1.1f", global_zoom_factor_);
    } else {
      zoom_factor_str = string_sprintf("x%1.0f", global_zoom_factor_);
    }

    int zoom_position_text_width = 0;
    int zoom_position_text_height = 0;
    SDL_Texture* zoom_position_text_texture = get_cached_text_texture(small_font_, zoom_factor_str, ZOOM_COLOR, false, 0, zoom_position_text_width, zoom_position_text_height);

    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA * 2);

    int text_x = (mode_ == Mode::VStack) ? drawable_width_ - line1_y_ - zoom_position_text_width : line1_y_;
    int text_y = (mode_ == Mode::VStack) ? line1_y_ : drawable_content_bottom - line1_y_ - zoom_position_text_height;

    if (zoom_position_text_texture != nullptr) {
      render_text(text_x, text_y, zoom_position_text_texture, zoom_position_text_width, zoom_position_text_height, border_extension_, false);
    }

    render_content_light_osd(left_frame, right_frame);

    const float left_timeline_position = std::max(0.0F, left_sync_position - static_cast<float>(timeline_start_));
    const float right_timeline_position = std::max(0.0F, right_sync_position - static_cast<float>(timeline_start_));
    refresh_sections.mark("display.refresh.hud_text_us");
    render_transport_bar(left_timeline_position, right_timeline_position);
    refresh_sections.mark("display.refresh.transport_us");
  }
  refresh_sections.mark("display.refresh.hud_tail_us");
  // render (optional) message
  if (!pending_message_.empty()) {
    message_shown_at_ = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
    text_surface = TTF_RenderText_Blended(pending_message_fixed_width_ ? big_font_ : ui_big_font_, pending_message_.c_str(), TEXT_COLOR);

    if (message_texture_ != nullptr) {
      SDL_DestroyTexture(message_texture_);
    }
    message_texture_ = create_texture_from_surface_counted(renderer_, text_surface);

    message_width_ = text_surface->w;
    message_height_ = text_surface->h;
    SDL_FreeSurface(text_surface);

    pending_message_.clear();
  }
  if (message_texture_ != nullptr) {
    std::chrono::milliseconds now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
    const float keep_alpha = std::max(sqrtf(1.0F - (now - message_shown_at_).count() / 1000.0F / 4.0F), 0.0F);

    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, BACKGROUND_ALPHA * keep_alpha);
    fill_rect = {drawable_width_ / 2 - message_width_ / 2 - 2, drawable_height_ / 2 - message_height_ / 2 - 2, message_width_ + 4, message_height_ + 4};
    SDL_RenderFillRect(renderer_, &fill_rect);

    SDL_SetTextureAlphaMod(message_texture_, 255 * keep_alpha);
    text_rect = {drawable_width_ / 2 - message_width_ / 2, drawable_height_ / 2 - message_height_ / 2, message_width_, message_height_};
    SDL_RenderCopy(renderer_, message_texture_, nullptr, &text_rect);

    timer_based_update_performed_ = timer_based_update_performed_ || (keep_alpha > 0.0F);
  }

  if (mode_ == Mode::Split && show_hud_ && compare_mode) {
    // render movable slider(s)
    SDL_SetRenderDrawColor(renderer_, 255, 255, 255, SDL_ALPHA_OPAQUE);
    SDL_RenderDrawLine(renderer_, mouse_drawable_x, 0, mouse_drawable_x, drawable_content_bottom);

    if (zoom_left_) {
      SDL_RenderDrawLine(renderer_, dst_half_zoomed_size, drawable_content_bottom - dst_zoomed_size, dst_half_zoomed_size, drawable_content_bottom);
    }
    if (zoom_right_) {
      SDL_RenderDrawLine(renderer_, drawable_width_ - dst_half_zoomed_size - 1, drawable_content_bottom - dst_zoomed_size, drawable_width_ - dst_half_zoomed_size - 1, drawable_content_bottom);
    }
  }

  draw_selection_rect();

  if (show_metadata_) {
    render_metadata_overlay();
  }

  if (help_panel_ != nullptr && help_panel_->is_open()) {
    help_panel_->set_scale(std::max(1.0F, font_scale_ * ui_scale_));
    help_panel_->render();
  }

  if (settings_dialog_ != nullptr && settings_dialog_->is_popover_open()) {
    // The popover follows its gear button; without the button (transport bar hidden, window too narrow) it closes.
    SDL_Rect gear{0, 0, 0, 0};
    if (settings_gear_rect(&gear)) {
      settings_dialog_->set_popover_anchor(gear);
    } else {
      settings_dialog_->close_popover();
    }
  }
  if (settings_dialog_ != nullptr && (settings_dialog_->is_open() || settings_dialog_->is_popover_open())) {
    settings_dialog_->set_scale(std::max(1.0F, font_scale_ * ui_scale_));
    settings_dialog_->render(build_settings_snapshot());
  }

  if (save_image_frames_) {
    save_image_frames(left_frame, right_frame);
    save_image_frames_ = false;
  }

  if (save_selected_area_) {
    possibly_save_selected_area(left_frame, right_frame);
  }
  if (crop_mode_) {
    possibly_apply_crop();
  }

  refresh_sections.mark("display.refresh.overlay_us");
  SDL_RenderPresent(renderer_);
  refresh_sections.mark("display.refresh.present_us");
  PerfMetrics::instance().increment_counter("display.refresh_presented");

  input_received_ = false;
  previous_left_frame_pts_ = left_frame->pts;
  previous_right_frame_pts_ = right_frame->pts;
  previous_left_frame_key_ = left_frame_key;
  previous_right_frame_key_ = right_frame_key;

  return true;
}

void Display::set_pending_message(const std::string& message, const bool fixed_width) {
  pending_message_ = message;
  pending_message_fixed_width_ = fixed_width;
}

void Display::clear_pending_message() {
  pending_message_.clear();
  if (message_texture_ != nullptr) {
    SDL_DestroyTexture(message_texture_);
    message_texture_ = nullptr;
  }
  message_width_ = 0;
  message_height_ = 0;
}

void Display::notify_user(const std::string& message) {
  if (!is_fullscreen_) {
    std::cout << message << std::endl;
  }
  set_pending_message(message);
}

void Display::update_transport_status(const std::string& seek_mode,
                                      const std::string& seek_accuracy,
                                      const std::string& tone_mapping,
                                      const std::string& tone_exposure,
                                      const std::string& bit_depth,
                                      const std::string& dither,
                                      const std::string& right_offset) {
  transport_status_.seek_mode = seek_mode;
  transport_status_.seek_accuracy = seek_accuracy;
  transport_status_.tone_mapping = tone_mapping;
  transport_status_.tone_exposure = tone_exposure;
  transport_status_.bit_depth = bit_depth;
  transport_status_.dither = dither;
  transport_status_.right_offset = right_offset;
}

void Display::clear_transport_seek_preview() {
  transport_seek_preview_active_ = false;
}

bool Display::set_use_10_bpc(const bool use_10_bpc) {
  if (use_10_bpc_ == use_10_bpc) {
    return false;
  }

  use_10_bpc_ = use_10_bpc;
  recreate_video_textures_for_current_mode();

  if (diff_buffer_ != nullptr) {
    delete[] diff_buffer_;
    diff_buffer_ = nullptr;
  }
  diff_buffer_ = new uint8_t[video_width_ * video_height_ * 3 * (use_10_bpc_ ? sizeof(uint16_t) : sizeof(uint8_t))];
  diff_planes_ = {diff_buffer_, nullptr, nullptr};
  diff_pitches_ = {video_width_ * 3 * (use_10_bpc_ ? sizeof(uint16_t) : sizeof(uint8_t)), 0, 0};

  if (left_buffer_ != nullptr) {
    delete[] left_buffer_;
    left_buffer_ = nullptr;
  }
  if (right_buffer_ != nullptr) {
    delete[] right_buffer_;
    right_buffer_ = nullptr;
  }
  left_planes_ = {nullptr, nullptr, nullptr};
  right_planes_ = {nullptr, nullptr, nullptr};

  previous_left_frame_key_.clear();
  previous_right_frame_key_.clear();
  input_received_ = true;

  return true;
}

void Display::focus_main_window() {
  if (window_ != nullptr) {
    SDL_RaiseWindow(window_);
  }
}

float Display::compute_zoom_factor(const float zoom_level) const {
  return pow(ZOOM_STEP_SIZE, zoom_level);
}

Vector2D Display::compute_relative_move_offset(const Vector2D& zoom_point, const float zoom_factor) const {
  // zoom_point is the layout-space focal point (cursor, or the stack seam for
  // keys 4-9). The transform origin/pivot is the single-frame center; do not
  // include content_window_.x/y (zoom_point is already content-relative).
  const auto next = zoom_transform::compute_zoom_move_offset({move_offset_.x(), move_offset_.y()}, global_zoom_factor_, {zoom_point.x(), zoom_point.y()}, zoom_factor, static_cast<float>(video_width_), static_cast<float>(video_height_));
  return Vector2D(next.x, next.y);
}

void Display::update_zoom_factor_and_move_offset(const float zoom_factor) {
  update_move_offset(compute_relative_move_offset(video_layout_size() * 0.5F, zoom_factor));

  update_zoom_factor(zoom_factor);
}

void Display::update_zoom_factor(const float zoom_factor) {
  global_zoom_factor_ = zoom_factor;
  global_zoom_level_ = log(zoom_factor) / log(ZOOM_STEP_SIZE);
  on_view_transform_changed();
}

void Display::update_move_offset(const Vector2D& move_offset) {
  move_offset_ = move_offset;
  const auto center = zoom_transform::zoom_global_center_from_move_offset({move_offset_.x(), move_offset_.y()}, static_cast<float>(video_width_), static_cast<float>(video_height_));
  global_center_ = Vector2D(center.x, center.y);
  on_view_transform_changed();
}

Display::ZoomRect Display::compute_zoom_rect() const {
  const auto state = zoom_transform::compute_zoom_rect_state({global_center_.x(), global_center_.y()}, global_zoom_factor_, static_cast<float>(video_width_), static_cast<float>(video_height_));
  return {Vector2D(state.start.x, state.start.y), Vector2D(state.end.x, state.end.y), Vector2D(state.size.x, state.size.y), state.zoom_factor};
}

Vector2D Display::window_to_video_position(const int window_x_position, const int window_y_position, const Display::ZoomRect& zoom_rect, const bool floor_result) const {
  auto floor_or_ceil = [&](const float value) -> int {
    // -Ofast may evaluate an exact pixel boundary one ULP to either side
    // (for example 20.0 as 19.999998). Bias by one representable float
    // toward the requested integer direction before floor/ceil.
    const float biased = std::nextafter(value, floor_result ? std::numeric_limits<float>::max() : std::numeric_limits<float>::lowest());
    return floor_result ? std::floor(biased) : std::ceil(biased);
  };

  const float window_x_in_content = static_cast<float>(window_x_position - content_window_.x);
  const float window_y_in_content = static_cast<float>(window_y_position - content_window_.y);
  const zoom_transform::ZoomRectState state{{zoom_rect.start.x(), zoom_rect.start.y()}, {zoom_rect.end.x(), zoom_rect.end.y()}, {zoom_rect.size.x(), zoom_rect.size.y()}, zoom_rect.zoom_factor};
  const auto video =
      zoom_transform::zoom_space_to_video_point({window_x_in_content * video_to_window_width_factor_, window_y_in_content * video_to_window_height_factor_}, state, static_cast<float>(video_width_), static_cast<float>(video_height_));

  return Vector2D(floor_or_ceil(video.x), floor_or_ceil(video.y));
}

SDL_FRect Display::video_to_zoom_space(const SDL_Rect& video_rect, const Display::ZoomRect& zoom_rect) const {
  const zoom_transform::ZoomRectState state{{zoom_rect.start.x(), zoom_rect.start.y()}, {zoom_rect.end.x(), zoom_rect.end.y()}, {zoom_rect.size.x(), zoom_rect.size.y()}, zoom_rect.zoom_factor};
  const auto mapped = zoom_transform::video_point_to_zoom_space({static_cast<float>(video_rect.x), static_cast<float>(video_rect.y)}, state);
  return SDL_FRect({mapped.x, mapped.y, std::min(float(video_rect.w) * zoom_rect.zoom_factor, zoom_rect.size.x()), std::min(float(video_rect.h) * zoom_rect.zoom_factor, zoom_rect.size.y())});
};

std::pair<SDL_Rect, SDL_Rect> Display::get_visible_rois_in_single_frame_coordinates() const {
  const auto zoom_rect = compute_zoom_rect();

  // p0/p1 are in *layout* coordinates in hstack/vstack, single-frame in split.
  const Vector2D p0 = window_to_video_position(0, 0, zoom_rect, true);
  const Vector2D p1 = window_to_video_position(window_width_, window_height_, zoom_rect, false);

  const int lx0 = static_cast<int>(std::min(p0.x(), p1.x()));
  const int ly0 = static_cast<int>(std::min(p0.y(), p1.y()));
  const int lx1 = static_cast<int>(std::max(p0.x(), p1.x()));
  const int ly1 = static_cast<int>(std::max(p0.y(), p1.y()));

  auto clamp_x = [&](int x) { return clamp_range(x, 0, video_width_); };
  auto clamp_y = [&](int y) { return clamp_range(y, 0, video_height_); };

  auto intersect_1d = [&](int a0, int a1, int b0, int b1) -> std::pair<int, int> {
    const int lo = std::max(a0, b0);
    const int hi = std::min(a1, b1);
    return (hi > lo) ? std::make_pair(lo, hi) : std::make_pair(0, 0);
  };

  // Default: single-frame layout (split) => both sides share the same ROI.
  if (mode_ != Mode::HStack && mode_ != Mode::VStack) {
    const int x0 = clamp_x(lx0);
    const int y0 = clamp_y(ly0);
    const int x1 = clamp_x(lx1);
    const int y1 = clamp_y(ly1);
    const SDL_Rect roi = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    return {roi, roi};
  }

  if (mode_ == Mode::HStack) {
    const int w = video_width_;
    const auto left_x = intersect_1d(lx0, lx1, 0, w);
    const auto right_x_layout = intersect_1d(lx0, lx1, w, 2 * w);
    const std::pair<int, int> right_x = (right_x_layout.second > right_x_layout.first) ? std::make_pair(right_x_layout.first - w, right_x_layout.second - w) : std::make_pair(0, 0);

    const int y0 = clamp_y(ly0);
    const int y1 = clamp_y(ly1);

    SDL_Rect left{0, 0, 0, 0};
    if (left_x.second > left_x.first) {
      const int x0 = clamp_x(left_x.first);
      const int x1 = clamp_x(left_x.second);
      left = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }

    SDL_Rect right{0, 0, 0, 0};
    if (right_x.second > right_x.first) {
      const int x0 = clamp_x(right_x.first);
      const int x1 = clamp_x(right_x.second);
      right = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }

    return {left, right};
  }

  // VSTACK
  const int h = video_height_;
  const auto top_y = intersect_1d(ly0, ly1, 0, h);
  const auto bottom_y_layout = intersect_1d(ly0, ly1, h, 2 * h);
  const std::pair<int, int> bottom_y = (bottom_y_layout.second > bottom_y_layout.first) ? std::make_pair(bottom_y_layout.first - h, bottom_y_layout.second - h) : std::make_pair(0, 0);

  const int x0 = clamp_x(lx0);
  const int x1 = clamp_x(lx1);

  SDL_Rect left{0, 0, 0, 0};
  if (top_y.second > top_y.first) {
    const int y0 = clamp_y(top_y.first);
    const int y1 = clamp_y(top_y.second);
    left = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
  }

  SDL_Rect right{0, 0, 0, 0};
  if (bottom_y.second > bottom_y.first) {
    const int y0 = clamp_y(bottom_y.first);
    const int y1 = clamp_y(bottom_y.second);
    right = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
  }

  return {left, right};
}

SDL_Rect Display::get_visible_roi_in_single_frame_coordinates() const {
  const auto rois = get_visible_rois_in_single_frame_coordinates();
  const SDL_Rect left_roi = rois.first;
  const SDL_Rect right_roi = rois.second;

  const bool left_off = left_roi.w <= 0 || left_roi.h <= 0;
  const bool right_off = right_roi.w <= 0 || right_roi.h <= 0;

  if (mode_ == Mode::HStack || mode_ == Mode::VStack) {
    // Prefer the side that the view center is currently over, but fall back to the other
    // if that side is not visible.
    const auto zoom_rect = compute_zoom_rect();
    const Vector2D center_layout = window_to_video_position(window_width_ / 2, window_height_ / 2, zoom_rect, true);

    const bool prefer_right = (mode_ == Mode::HStack) ? (center_layout.x() >= static_cast<float>(video_width_)) : (center_layout.y() >= static_cast<float>(video_height_));
    const SDL_Rect preferred = prefer_right ? right_roi : left_roi;
    const SDL_Rect other = prefer_right ? left_roi : right_roi;

    const bool preferred_off = prefer_right ? right_off : left_off;
    const bool other_off = prefer_right ? left_off : right_off;

    if (!preferred_off) {
      return preferred;
    }
    if (!other_off) {
      return other;
    }
    return {0, 0, 0, 0};
  }

  // SPLIT (single-frame layout): both ROIs are identical.
  return left_roi;
}

void Display::update_playback_speed(const float playback_speed_level_delta) {
  const float playback_speed_level = playback_speed_level_ + playback_speed_level_delta;

  // allow 128x change of playback speed
  if (std::abs(playback_speed_level) <= static_cast<float>(PLAYBACK_SPEED_KEY_PRESSES_TO_DOUBLE * 7)) {
    playback_speed_level_ = playback_speed_level;
    playback_speed_factor_ = pow(PLAYBACK_SPEED_STEP_SIZE, playback_speed_level);
  }
}

void Display::begin_input_frame() {
  seek_relative_ = 0.0F;
  seek_from_start_ = false;
  seek_exact_requested_ = false;
  frame_buffer_offset_delta_ = 0;
  frame_navigation_delta_ = 0;
  frame_step_forward_requested_ = false;
  keyframe_navigation_delta_ = 0;
  shift_right_frames_ = 0;
  tick_playback_ = false;
  possibly_tick_playback_ = false;
  seek_accuracy_delta_ = 0;
  toggle_seek_mode_requested_ = false;
  auto_video_sync_requested_ = false;
  tone_mapping_delta_ = 0;
  tone_exposure_delta_ = 0;
  bit_depth_toggle_requested_ = false;
  dither_toggle_requested_ = false;
  toggle_scope_window_requested_.fill(false);
  if (has_deferred_seek_request_) {
    seek_relative_ = deferred_seek_relative_;
    seek_from_start_ = deferred_seek_from_start_;
    seek_exact_requested_ = deferred_seek_exact_requested_;
    frame_navigation_delta_ = deferred_frame_navigation_delta_;
    shift_right_frames_ = deferred_shift_right_frames_;
    has_deferred_seek_request_ = false;
    deferred_seek_relative_ = 0.0F;
    deferred_seek_from_start_ = false;
    deferred_seek_exact_requested_ = false;
    deferred_frame_navigation_delta_ = 0;
    deferred_shift_right_frames_ = 0;
  }
  maybe_auto_request_video_sync();
  maybe_perf_restart();
}

bool Display::has_pending_seek_request() const {
  return seek_relative_ != 0.0F || seek_from_start_ || frame_navigation_delta_ < 0 || shift_right_frames_ != 0;
}

void Display::defer_seek_request() {
  if (seek_from_start_) {
    // a later absolute seek replaces whatever was deferred before it
    deferred_seek_relative_ = seek_relative_;
    deferred_seek_from_start_ = true;
    deferred_seek_exact_requested_ = seek_exact_requested_;
  } else {
    deferred_seek_relative_ += seek_relative_;
  }
  deferred_frame_navigation_delta_ += frame_navigation_delta_;
  deferred_shift_right_frames_ += shift_right_frames_;
  has_deferred_seek_request_ = true;

  clear_seek_request();
}

void Display::clear_seek_request() {
  seek_relative_ = 0.0F;
  seek_from_start_ = false;
  seek_exact_requested_ = false;
  frame_navigation_delta_ = 0;
  shift_right_frames_ = 0;
}

void Display::mark_input_received() {
  input_received_ = true;
}

void Display::handle_event(const SDL_Event& event) {
  event_ = event;
  input_received_ = true;

  // The settings dialog is modal: while it is open it takes every mouse, wheel and key press before the handlers below.
  if (handle_settings_dialog_event(event)) {
    return;
  }
  // So is the help panel.
  if (handle_help_panel_event(event)) {
    return;
  }

  auto update_cursor = [&]() {
    SDL_Cursor* cursor;

    if (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_RMASK) {
      cursor = pan_mode_cursor_;
    } else if ((save_selected_area_ || crop_mode_) && selection_state_ != SelectionState::Completed) {
      cursor = selection_mode_cursor_;
    } else {
      cursor = normal_mode_cursor_;
    }

    SDL_SetCursor(cursor);
  };

  auto handle_scroll = [&](int& y_offset, const int total_height, std::vector<SDL_Texture*>& textures) {
    y_offset += (-event_.motion.yrel * total_height * 3) / drawable_height_;
    y_offset = std::max(y_offset, drawable_height_ - total_height - static_cast<int>(textures.size()) * HELP_TEXT_LINE_SPACING);
    y_offset = std::min(y_offset, 0);
  };

  switch (event_.type) {
    case SDL_RENDER_TARGETS_RESET:
      // Render-target contents are lost; the transport icon textures are rebuilt on the next refresh.
      release_transport_icon_textures();
      if (settings_dialog_ != nullptr) {
        settings_dialog_->release_textures();
      }
      if (help_panel_ != nullptr) {
        help_panel_->release_textures();
      }
      break;
    case SDL_RENDER_DEVICE_RESET:
      if (settings_dialog_ != nullptr) {
        settings_dialog_->release_textures();
      }
      if (help_panel_ != nullptr) {
        help_panel_->release_textures();
      }
      // SDL reports that textures must be recreated. Reuse the display's
      // existing asset builders, including the persistent HUD text cache.
      release_transport_icon_textures();
      clear_hud_text_caches();
      recreate_video_textures_for_current_mode();
      rebuild_side_ui_textures();
      for (SDL_Texture* texture : metadata_textures_) {
        SDL_DestroyTexture(texture);
      }
      metadata_textures_.clear();
      metadata_total_height_ = 0;
      metadata_dirty_ = true;
      if (message_texture_ != nullptr) {
        SDL_DestroyTexture(message_texture_);
        message_texture_ = nullptr;
      }
      break;
    case SDL_WINDOWEVENT:
      switch (event_.window.event) {
        case SDL_WINDOWEVENT_CLOSE: {
          // If the main application window is being closed, request application quit
          if (event_.window.windowID == SDL_GetWindowID(window_)) {
            quit_ = true;
          }
          break;
        }
        case SDL_WINDOWEVENT_LEAVE:
          mouse_is_inside_window_ = false;
          transport_timeline_hovered_ = false;
          transport_button_pressed_ = false;
          break;
        case SDL_WINDOWEVENT_ENTER:
          mouse_is_inside_window_ = true;
          break;
        case SDL_WINDOWEVENT_SHOWN:
        case SDL_WINDOWEVENT_MOVED:
        case SDL_WINDOWEVENT_RESIZED:
        case SDL_WINDOWEVENT_SIZE_CHANGED:
        case SDL_WINDOWEVENT_MAXIMIZED:
        case SDL_WINDOWEVENT_RESTORED:
#if SDL_VERSION_ATLEAST(2, 0, 18)
        case SDL_WINDOWEVENT_DISPLAY_CHANGED:
#endif
          handle_window_resize();

          if (pending_verbose_print_) {
            print_verbose_info();
            pending_verbose_print_ = false;
          }
          break;
      }
      break;
    case SDL_MOUSEWHEEL:
      if (mouse_is_inside_window_ && event_.wheel.y != 0 && !is_mouse_in_transport_panel()) {
        // Wheel up (away from the user) zooms in, as in image viewers; upstream zooms out. A negative sensitivity inverts it.
        float delta_zoom = -wheel_sensitivity_ * event_.wheel.y * (event_.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1);
        if (delta_zoom > 0) {
          delta_zoom /= 2.0F;
        }
        if (SDL_GetModState() & (KMOD_SHIFT | KMOD_CTRL)) {
          delta_zoom /= ZOOM_SLOWDOWN_RATIO;
        }

        const float new_global_zoom_factor = compute_zoom_factor(global_zoom_level_ - delta_zoom);

        // logic ported from YUView's MoveAndZoomableView.cpp with thanks :)
        if (new_global_zoom_factor >= 0.001 && new_global_zoom_factor <= 10000) {
          const Vector2D zoom_point = Vector2D(static_cast<float>(mouse_x_ - content_window_.x) * video_to_window_width_factor_, static_cast<float>(mouse_y_ - content_window_.y) * video_to_window_height_factor_);
          update_move_offset(compute_relative_move_offset(zoom_point, new_global_zoom_factor));
          update_zoom_factor(new_global_zoom_factor);
        }
      }
      break;
    case SDL_MOUSEMOTION:
      mouse_x_ = event_.motion.x;
      mouse_y_ = event_.motion.y;
      transport_timeline_hovered_ = is_transport_visible() && window_point_in_drawable_rect(mouse_x_, mouse_y_, transport_timeline_hit_rect_drawable());

      refresh_selection_end_from_mouse();

      if (transport_timeline_dragging_) {
        transport_pending_seek_fraction_ = transport_seek_fraction_from_window_x(mouse_x_);
        break;
      }

      if (event_.motion.state & SDL_BUTTON_RMASK) {
        // SDL mouse deltas are in logical window coordinates, not drawable pixels.
        const auto pan_offset = zoom_transform::window_delta_to_layout({static_cast<float>(event_.motion.xrel), static_cast<float>(event_.motion.yrel)}, video_to_window_width_factor_, video_to_window_height_factor_);
        update_move_offset(move_offset_ + Vector2D(pan_offset.x, pan_offset.y));
      }

      if (show_metadata_) {
        handle_scroll(metadata_y_offset_, metadata_total_height_, metadata_textures_);
      }

      break;
    case SDL_MOUSEBUTTONDOWN:
      mouse_x_ = event_.button.x;
      mouse_y_ = event_.button.y;
      transport_timeline_hovered_ = is_transport_visible() && window_point_in_drawable_rect(mouse_x_, mouse_y_, transport_timeline_hit_rect_drawable());
      if (event_.button.button == SDL_BUTTON_RIGHT && handle_transport_chip_right_click(mouse_x_, mouse_y_)) {
        // Right click on a transport chip steps it backward (Tone, Expo).
      } else if (event_.button.button == SDL_BUTTON_LEFT && handle_transport_mouse_down(mouse_x_, mouse_y_)) {
        // Transport clicks are fully handled by the bottom bar.
      } else if (event_.button.button == SDL_BUTTON_LEFT && (save_selected_area_ || crop_mode_) && selection_state_ == SelectionState::None) {
        selection_state_ = SelectionState::Started;
        selection_start_ = window_to_video_position(mouse_x_, mouse_y_, compute_zoom_rect());

        // Check if the selection is outside the left video frame
        selection_wrap_ = (mode_ == Mode::HStack && selection_start_.x() >= video_width_) || (mode_ == Mode::VStack && selection_start_.y() >= video_height_);

        if (selection_wrap_) {
          selection_start_ = wrap_to_left_frame(selection_start_);
        }

        selection_end_ = selection_start_;
      } else if (event_.button.button == SDL_BUTTON_LEFT && duration_ > 0 && !is_mouse_in_transport_panel() && mouse_x_ >= content_window_.x && mouse_x_ < content_window_.x + content_window_.w && mouse_y_ >= content_window_.y &&
                 mouse_y_ < content_window_.y + content_window_.h) {
        seek_relative_ = clamp_range(static_cast<float>(mouse_x_ - content_window_.x) / static_cast<float>(std::max(1, content_window_.w)), 0.0F, 1.0F);
        seek_from_start_ = true;
        transport_pending_seek_fraction_ = seek_relative_;
        transport_seek_preview_active_ = true;
      }
      update_cursor();
      break;
    case SDL_MOUSEBUTTONUP:
      mouse_x_ = event_.button.x;
      mouse_y_ = event_.button.y;
      if (event_.button.button == SDL_BUTTON_LEFT && transport_timeline_dragging_) {
        transport_pending_seek_fraction_ = transport_seek_fraction_from_window_x(mouse_x_);
        seek_relative_ = transport_pending_seek_fraction_;
        seek_from_start_ = true;
        transport_seek_preview_active_ = true;
        transport_timeline_dragging_ = false;
      } else if (event_.button.button == SDL_BUTTON_LEFT && selection_state_ == SelectionState::Started) {
        refresh_selection_end_from_mouse();
        selection_state_ = SelectionState::Completed;
      }
      if (event_.button.button == SDL_BUTTON_LEFT) {
        transport_button_pressed_ = false;
      }
      update_cursor();
      break;
    case SDL_KEYDOWN: {
      const SDL_Keymod keymod = static_cast<SDL_Keymod>(event_.key.keysym.mod);
      const SDL_Keycode keycode = event_.key.keysym.sym;
      const bool is_shift_down = (keymod & KMOD_SHIFT) != 0;
      const bool is_ctrl_down = (keymod & KMOD_CTRL) != 0;
      const bool is_alt_down = (keymod & KMOD_ALT) != 0;
      const bool is_gui_down = (keymod & KMOD_GUI) != 0;

      const float relative_seek_scale = (is_shift_down || is_ctrl_down) ? 1.0F / RELATIVE_SEEK_SLOWDOWN_RATIO : 1.0F;
      const float playback_speed_scale = (is_shift_down || is_ctrl_down) ? 1.0F / PLAYBACK_SPEED_SLOWDOWN_RATIO : 1.0F;

      auto is_clipboard_mod_pressed = [is_ctrl_down, keymod]() -> bool {
#ifdef __APPLE__
        return (keymod & KMOD_GUI);
#else
        return is_ctrl_down;
#endif
      };

      auto start_crop_mode_for_side = [&](const CropTargetSide side) {
        save_selected_area_ = false;
        crop_target_side_ = side;
        crop_mode_ = true;
        selection_state_ = SelectionState::None;
        update_cursor();
      };
      auto reset_crop_mode = [&]() {
        crop_mode_ = false;
        crop_target_side_ = CropTargetSide::Undefined;
        selection_state_ = SelectionState::None;
        update_cursor();
      };
      auto toggle_crop_mode_for_side = [&](const CropTargetSide side) {
        if (crop_mode_) {
          reset_crop_mode();
        } else {
          start_crop_mode_for_side(side);
        }
      };
      auto restore_window_size = [&](const std::array<int, 2>& size) {
        const int target_w = std::max(MIN_WINDOW_WIDTH, size[0]);
        const int target_h = std::max(MIN_WINDOW_HEIGHT, size[1]);
        // Route restore operations through the normal resize path so active
        // aspect-lock constraints (window/content) are always enforced.
        apply_window_size_and_relayout(target_w, target_h, false);
      };

      // Handle CTRL+SHIFT+1..0 for direct right video selection
      if (is_ctrl_down && is_shift_down) {
        size_t target_index = SIZE_MAX;

        if (keycode >= SDLK_1 && keycode <= SDLK_9) {
          target_index = keycode - SDLK_1;
        } else if (keycode >= SDLK_KP_1 && keycode <= SDLK_KP_9) {
          target_index = keycode - SDLK_KP_1;
        } else if ((keycode == SDLK_KP_0) || (keycode == SDLK_0)) {
          target_index = 9;
        }

        if (target_index != SIZE_MAX) {
          if (target_index < num_right_videos_) {
            const size_t previous_active_right_index = active_right_index_;
            active_right_index_ = target_index;
            if (active_right_index_ != previous_active_right_index) {
              record_active_right_video_switch();
            }
            notify_user(string_sprintf("Active right video: %d/%d", active_right_index_ + 1, num_right_videos_));
          }
          break;
        }
      }

      // Ctrl+, opens (and closes) the settings dialog.
      if (is_ctrl_down && (keycode == SDLK_COMMA || keycode == SDLK_KP_COMMA)) {
        toggle_settings_dialog();
        break;
      }

      switch (keycode) {
        case SDLK_h:
          toggle_help_panel();
          break;
        case SDLK_ESCAPE:
          quit_ = true;
          break;
        case SDLK_BACKSPACE:
          pending_crop_request_ = PendingCropRequest{};
          pending_crop_request_.clear_requested = true;
          reset_crop_mode();
          break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
          if (is_alt_down) {
            const bool sdl_fullscreen_now = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;

            if (sdl_fullscreen_now) {
              set_fullscreen(false);
            } else if (detect_fullscreen_like_state()) {
              set_pending_message("Alt+Enter cannot toggle native fullscreen; use window fullscreen button");
            } else {
              set_fullscreen(true);
            }
          }
          break;
        case SDLK_w: {
          switch (window_fit::window_size_chord(is_ctrl_down, is_shift_down, is_alt_down, is_gui_down)) {
            case window_fit::WindowSizeChord::SaveCurrent:
              saved_window_size_ = {window_width_, window_height_};
              std::cout << string_sprintf("Saved window size (%dx%d)", saved_window_size_[0], saved_window_size_[1]) << std::endl;
              break;
            case window_fit::WindowSizeChord::RestoreStartup:
              restore_window_size(startup_window_size_);
              std::cout << string_sprintf("Restored startup window size (%dx%d)", startup_window_size_[0], startup_window_size_[1]) << std::endl;
              break;
            case window_fit::WindowSizeChord::RestoreSaved:
              restore_window_size(saved_window_size_);
              std::cout << string_sprintf("Restored saved window size (%dx%d)", saved_window_size_[0], saved_window_size_[1]) << std::endl;
              break;
            case window_fit::WindowSizeChord::FitToVideoView:
              fit_window_to_current_video_view();
              break;
            case window_fit::WindowSizeChord::None:
              break;
          }
          break;
        }
        case SDLK_SPACE:
          resume_after_auto_sync_ = false;
          play_ = !play_;
          buffer_play_loop_mode_ = Loop::Off;
          tick_playback_ = play_;
          break;
        case SDLK_COMMA:
        case SDLK_KP_COMMA:
          set_buffer_play_loop_mode(buffer_play_loop_mode_ != Loop::PingPong ? Loop::PingPong : Loop::Off);
          break;
        case SDLK_PERIOD:
          set_buffer_play_loop_mode(buffer_play_loop_mode_ != Loop::ForwardOnly ? Loop::ForwardOnly : Loop::Off);
          break;
        case SDLK_F1:
          toggle_scope_window_requested_[ScopeWindow::index(ScopeWindow::Type::Histogram)] = true;
          break;
        case SDLK_1:
        case SDLK_KP_1:
          if (is_shift_down) {
            // Fallback for layouts where F-keys are inconvenient
            toggle_scope_window_requested_[ScopeWindow::index(ScopeWindow::Type::Histogram)] = true;
          } else {
            show_left_ = !show_left_;
          }
          break;
        case SDLK_F2:
          toggle_scope_window_requested_[ScopeWindow::index(ScopeWindow::Type::Vectorscope)] = true;
          break;
        case SDLK_2:
        case SDLK_KP_2:
          if (is_shift_down) {
            // Fallback for layouts where F-keys are inconvenient
            toggle_scope_window_requested_[ScopeWindow::index(ScopeWindow::Type::Vectorscope)] = true;
          } else {
            show_right_ = !show_right_;
          }
          break;
        case SDLK_F3:
          toggle_scope_window_requested_[ScopeWindow::index(ScopeWindow::Type::Waveform)] = true;
          break;
        case SDLK_F4:
          if (is_ctrl_down) {
            toggle_seek_mode_requested_ = true;
          } else {
            seek_accuracy_delta_ += is_shift_down ? -1 : 1;
          }
          break;
        case SDLK_3:
        case SDLK_KP_3:
          if (is_shift_down) {
            // Fallback for layouts where F-keys are inconvenient
            toggle_scope_window_requested_[ScopeWindow::index(ScopeWindow::Type::Waveform)] = true;
          } else {
            show_hud_ = !show_hud_;
            handle_window_resize(true, true);
          }
          break;
        case SDLK_0:
        case SDLK_KP_0:
          subtraction_mode_ = !subtraction_mode_;
          break;
        case SDLK_z:
          zoom_left_ = true;
          break;
        case SDLK_c: {
          if (is_clipboard_mod_pressed()) {
            const float previous_left_frame_secs = previous_left_frame_pts_ * AV_TIME_TO_SEC;
            const std::string previous_left_frame_secs_str = format_position(previous_left_frame_secs, false);

            SDL_SetClipboardText(previous_left_frame_secs_str.c_str());

            notify_user(string_sprintf("Copied to clipboard: %s", previous_left_frame_secs_str.c_str()));
          } else {
            zoom_right_ = true;
          }
          break;
        }
        case SDLK_v: {
          if (is_clipboard_mod_pressed()) {
            char* clip_text = SDL_GetClipboardText();

            if (!clip_text) {
              std::cerr << "Failed to get clipboard text: " << SDL_GetError() << std::endl;
              return;
            }

            std::string clipboard_str(clip_text);
            SDL_free(clip_text);

            static const std::regex timestamp_regex(R"((?:(\d+):)?(?:(\d+):)?(\d+(?:\.\d+)?))");
            std::smatch match;

            if (std::regex_search(clipboard_str, match, timestamp_regex)) {
              std::string timestamp = match.str();
              notify_user(string_sprintf("Timestamp pasted: %s", timestamp.c_str()));

              seek_relative_ = parse_timestamp_for_seek_seconds(timestamp) / static_cast<float>(duration_);
              seek_from_start_ = true;
              // A pasted timestamp must land on that exact frame, whatever the seek accuracy preference.
              seek_exact_requested_ = true;
            } else {
              notify_user("No valid timestamp found in clipboard.");
            }
          } else {
            show_metadata_ = !show_metadata_;
          }
          break;
        }
        case SDLK_a:
          if (is_ctrl_down && is_shift_down) {
            --keyframe_navigation_delta_;
          } else if (is_shift_down) {
            --frame_navigation_delta_;
          } else {
            frame_buffer_offset_delta_++;
          }
          break;
        case SDLK_d:
          if (is_ctrl_down && is_shift_down) {
            ++keyframe_navigation_delta_;
          } else if (is_shift_down) {
            frame_navigation_delta_++;
          } else {
            frame_buffer_offset_delta_--;
          }
          break;
        case SDLK_i:
          set_fast_input_alignment(!fast_input_alignment_);
          break;
        case SDLK_g:
          dither_toggle_requested_ = true;
          break;
        case SDLK_t:
          if (is_ctrl_down) {
            tone_mapping_delta_ += is_shift_down ? -1 : 1;
          } else {
            set_bilinear_texture_filtering(!bilinear_texture_filtering_);
          }
          break;
        case SDLK_s: {
          if (is_shift_down) {
            const int kModeCount = static_cast<int>(AspectViewMode::Count);
            const int delta = is_ctrl_down ? -1 : 1;
            aspect_view_mode_ = static_cast<AspectViewMode>((static_cast<int>(aspect_view_mode_) + delta + kModeCount) % kModeCount);

            if (is_fullscreen_) {
              handle_window_resize(true, true);
            } else {
              const auto target_size = compute_mode_switch_target_window_size();
              apply_window_size_and_relayout(target_size[0], target_size[1], true);
            }

            notify_user(string_sprintf("Aspect view mode set to '%s'", to_upper_case(aspect_view_mode_to_string(aspect_view_mode_)).c_str()));
          } else {
            swap_left_right_ = !swap_left_right_;
            refresh_display_side_mapping();
          }
          break;
        }
        case SDLK_f:
          if (is_shift_down) {
            if (!save_selected_area_) {
              reset_crop_mode();
              save_selected_area_ = true;
            } else {
              save_selected_area_ = false;
              selection_state_ = SelectionState::None;
            }
            update_cursor();
          } else {
            save_image_frames_ = true;
          }
          break;
        case SDLK_p:
          print_mouse_position_and_color_ = mouse_is_inside_window_;
          break;
        case SDLK_TAB:
          if (is_shift_down) {
            active_right_index_ = (active_right_index_ + num_right_videos_ - 1) % num_right_videos_;
          } else {
            active_right_index_ = (active_right_index_ + 1) % num_right_videos_;
          }
          record_active_right_video_switch();
          notify_user(string_sprintf("Active right video: %d/%d", active_right_index_ + 1, num_right_videos_));
          break;
        case SDLK_m:
          if (is_shift_down) {
            constexpr int kModeCount = 3;
            const int delta = is_ctrl_down ? -1 : 1;
            set_display_mode(static_cast<Mode>((static_cast<int>(mode_) + delta + kModeCount) % kModeCount));
          } else {
            print_image_similarity_metrics_ = true;
          }
          break;
        case SDLK_4:
        case SDLK_KP_4:
        case SDLK_5:
        case SDLK_KP_5:
        case SDLK_6:
        case SDLK_KP_6:
        case SDLK_7:
        case SDLK_KP_7:
        case SDLK_8:
        case SDLK_KP_8:
        case SDLK_9:
        case SDLK_KP_9: {
          const int preset_index = (keycode >= SDLK_KP_4 && keycode <= SDLK_KP_9) ? (keycode - SDLK_KP_4) : (keycode - SDLK_4);
          if (is_shift_down) {
            // Shift+4..9: physical magnification presets 25 %..800 % of 1:1 drawable pixels (upstream)
            update_zoom_factor_and_move_offset(
                display_pixel_scale::zoom_preset_viewport_factor(preset_index, true, video_to_window_width_factor_, drawable_to_window_width_factor_, video_to_window_height_factor_, drawable_to_window_height_factor_));
          } else if (preset_index == 0) {
            // 4: 1:1 video pixels to drawable pixels (fork mapping)
            update_zoom_factor_and_move_offset(display_pixel_scale::physical_1to1_viewport_zoom_base(video_to_window_width_factor_, drawable_to_window_width_factor_, video_to_window_height_factor_, drawable_to_window_height_factor_));
          } else {
            // 5..9: 50 %, 100 %, 200 %, 400 %, 800 % viewport zoom (fork mapping)
            static const float k_fork_zoom_presets[6] = {1.0F, 0.5F, 1.0F, 2.0F, 4.0F, 8.0F};
            update_zoom_factor_and_move_offset(k_fork_zoom_presets[preset_index]);
          }
          break;
        }
        case SDLK_e: {
          SDL_GetMouseState(&mouse_x_, &mouse_y_);

          const auto zoom_rect = compute_zoom_rect();
          const Vector2D mouse_video = window_to_video_position(mouse_x_, mouse_y_, zoom_rect);
          const Vector2D center_video = window_to_video_position(content_window_.x + content_window_.w / 2, content_window_.y + content_window_.h / 2, zoom_rect);

          update_move_offset(move_offset_ + (center_video - mouse_video) * global_zoom_factor_);
          break;
        }
        case SDLK_r:
          if (is_ctrl_down && is_shift_down) {
            commit_crop_selection_for_copy();
            pending_crop_copy_.request = CropCopyRequest::ActiveRightToLeft;
            pending_crop_copy_.right_target_index = active_right_index_;
            pending_crop_copy_.swap_left_right = swap_left_right_;
          } else if (is_shift_down) {
            toggle_crop_mode_for_side(CropTargetSide::Right);
          } else if (is_ctrl_down) {
            pending_crop_clear_.request = CropClearRequest::VisualRight;
            pending_crop_clear_.right_target_index = active_right_index_;
            pending_crop_clear_.swap_left_right = swap_left_right_;
            reset_crop_mode();
          } else {
            move_offset_ = Vector2D(0.0F, 0.0F);
            global_center_ = Vector2D(0.5F, 0.5F);
            update_zoom_factor(1.0F);
          }
          break;
        case SDLK_LEFT:
          seek_relative_ -= 1.0F * relative_seek_scale;
          break;
        case SDLK_DOWN:
          seek_relative_ -= 10.0F * relative_seek_scale;
          break;
        case SDLK_PAGEDOWN:
          seek_relative_ -= 600.0F * relative_seek_scale;
          break;
        case SDLK_RIGHT:
          seek_relative_ += 1.0F * relative_seek_scale;
          break;
        case SDLK_UP:
          seek_relative_ += 10.0F * relative_seek_scale;
          break;
        case SDLK_PAGEUP:
          seek_relative_ += 600.0F * relative_seek_scale;
          break;
        case SDLK_j:
          update_playback_speed(-1.0F * playback_speed_scale);
          possibly_tick_playback_ = true;
          break;
        case SDLK_l:
          if (is_ctrl_down && is_shift_down) {
            commit_crop_selection_for_copy();
            pending_crop_copy_.request = CropCopyRequest::LeftToAllRights;
            pending_crop_copy_.right_target_index = active_right_index_;
            pending_crop_copy_.swap_left_right = swap_left_right_;
          } else if (is_shift_down) {
            toggle_crop_mode_for_side(CropTargetSide::Left);
          } else if (is_ctrl_down) {
            pending_crop_clear_.request = CropClearRequest::VisualLeft;
            pending_crop_clear_.right_target_index = active_right_index_;
            pending_crop_clear_.swap_left_right = swap_left_right_;
            reset_crop_mode();
          } else {
            update_playback_speed(1.0F * playback_speed_scale);
            tick_playback_ = true;
          }
          break;
        case SDLK_b:
          if (is_ctrl_down) {
            tone_exposure_delta_ += is_shift_down ? -1 : 1;
          } else if (is_shift_down) {
            toggle_crop_mode_for_side(CropTargetSide::Both);
          }
          break;
        case SDLK_x:
          if (is_shift_down) {
            // content= is the letterbox viewport in window coordinates. Dynamic
            // sizes it from the original left input; visual Swap must not retarget it.
            std::string message = string_sprintf("Display state: window=%dx%d content=%d,%d,%dx%d aspect=%s", window_width_, window_height_, content_window_.x, content_window_.y, content_window_.w, content_window_.h,
                                                 aspect_view_mode_to_string(aspect_view_mode_).c_str());
            display_pixel_scale::append_display_state_viewport_and_pixel_scale(message, global_zoom_factor_, drawable_to_window_width_factor_, drawable_to_window_height_factor_, video_to_window_width_factor_,
                                                                               video_to_window_height_factor_);
            message += string_sprintf(" drawable=%dx%d hud_scale=%.3g", drawable_width_, drawable_height_, font_scale_);
            video_filter_state::append_display_state_mapping(message, swap_left_right_, active_right_index_);
            if (visual_left_pre_canvas_size_.first > 0 && visual_left_pre_canvas_size_.second > 0) {
              message += string_sprintf(" visual_left=%dx%d", visual_left_pre_canvas_size_.first, visual_left_pre_canvas_size_.second);
            }
            if (visual_right_pre_canvas_size_.first > 0 && visual_right_pre_canvas_size_.second > 0) {
              message += string_sprintf(" visual_right=%dx%d", visual_right_pre_canvas_size_.first, visual_right_pre_canvas_size_.second);
            }
            if (has_reference_display_aspect_) {
              message += string_sprintf(" ref_dar=%d:%d", reference_display_aspect_.num, reference_display_aspect_.den);
            }
            video_filter_state::append_display_state_filters(message, left_metadata_.get(MetadataProperties::FILTERS, "copy"), right_metadata_.get(MetadataProperties::FILTERS, "copy"));
            notify_user(message);
          } else {
            show_fps_ = true;
          }
          break;
        case SDLK_PLUS:
        case SDLK_KP_PLUS:
        case SDLK_EQUALS:  // for tenkeyless keyboards
          if (is_alt_down) {
            shift_right_frames_ += 100;
          } else if (is_ctrl_down) {
            shift_right_frames_ += 10;
          } else {
            shift_right_frames_++;
          }
          break;
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
          if (is_alt_down) {
            shift_right_frames_ -= 100;
          } else if (is_ctrl_down) {
            shift_right_frames_ -= 10;
          } else {
            shift_right_frames_--;
          }
          break;
        case SDLK_y: {
          // Cycle through subtraction modes
          const bool forward = !is_shift_down;

          switch (diff_mode_) {
            case DiffMode::LegacyAbs:
              diff_mode_ = forward ? DiffMode::AbsLinear : DiffMode::SignedDiverging;
              break;
            case DiffMode::AbsLinear:
              diff_mode_ = forward ? DiffMode::AbsSqrt : DiffMode::LegacyAbs;
              break;
            case DiffMode::AbsSqrt:
              diff_mode_ = forward ? DiffMode::SignedDiverging : DiffMode::AbsLinear;
              break;
            case DiffMode::SignedDiverging:
              diff_mode_ = forward ? DiffMode::LegacyAbs : DiffMode::AbsSqrt;
              break;
          }

          std::string diff_mode_name;
          switch (diff_mode_) {
            case DiffMode::LegacyAbs:
              diff_mode_name = "ABSOLUTE LINEAR (FIXED GAIN)";
              break;
            case DiffMode::AbsLinear:
              diff_mode_name = "ABSOLUTE LINEAR (ADAPTIVE)";
              break;
            case DiffMode::AbsSqrt:
              diff_mode_name = "ABSOLUTE SQUARE ROOT";
              break;
            case DiffMode::SignedDiverging:
              diff_mode_name = "SIGNED DIVERGING";
              break;
          }
          notify_user(string_sprintf("Subtraction mode set to '%s'", diff_mode_name.c_str()));
          break;
        }
        case SDLK_u:
          diff_luma_only_ = !diff_luma_only_;
          notify_user(string_sprintf("Subtraction luminance-only set to '%s'", diff_luma_only_ ? "ON" : "OFF"));
          break;
        default:
          break;
      }
      break;
    }
    case SDL_KEYUP:
      switch (event_.key.keysym.sym) {
        case SDLK_z:
          zoom_left_ = false;
          break;
        case SDLK_c:
          zoom_right_ = false;
          break;
        case SDLK_x:
          show_fps_ = false;
          break;
      }
      break;
    case SDL_QUIT:
      quit_ = true;
      break;
    default:
      break;
  }
}

void Display::set_display_mode(const Mode mode) {
  if (mode == mode_) {
    return;
  }
  mode_ = mode;

  recreate_video_textures_for_current_mode();
  resize_window_for_mode_switch();

  const std::string mode_name = mode_to_string(mode_);
  save_runtime_preference(SettingId::DisplayMode, mode_name);
  notify_user(string_sprintf("Display mode set to '%s'", to_upper_case(mode_name).c_str()));
}

void Display::set_bilinear_texture_filtering(const bool enabled) {
  if (enabled == bilinear_texture_filtering_) {
    return;
  }
  bilinear_texture_filtering_ = enabled;
  save_runtime_preference(SettingId::TextureFiltering, enabled ? "on" : "off");
  invalidate_video_texture_upload_state();
  notify_user(string_sprintf("Video texture filter set to '%s'", bilinear_texture_filtering_ ? "BILINEAR" : "NEAREST NEIGHBOR"));
}

void Display::set_fast_input_alignment(const bool enabled) {
  if (enabled == fast_input_alignment_) {
    return;
  }
  fast_input_alignment_ = enabled;
  save_runtime_preference(SettingId::InputAlignment, enabled ? "on" : "off");
  notify_user(string_sprintf("Input alignment resizing filter set to '%s' (takes effect for the next decoded frame)", fast_input_alignment_ ? "BILINEAR (fast)" : "BICUBIC (high-quality)"));
}

void Display::set_aspect_lock_mode(const AspectLockMode mode) {
  if (mode == aspect_lock_mode_) {
    return;
  }
  aspect_lock_mode_ = mode;
  if (mode == AspectLockMode::Window && window_width_ > 0 && window_height_ > 0) {
    // WINDOW lock keeps the ratio the window has when the lock is chosen.
    window_aspect_ratio_ = static_cast<float>(window_width_) / static_cast<float>(window_height_);
  }
  notify_user(string_sprintf("Aspect lock set to '%s'", to_upper_case(aspect_lock_mode_to_string(aspect_lock_mode_)).c_str()));
}

void Display::set_ui_scale(const float ui_scale) {
  const float clamped = clamp_range(ui_scale, display_scale::kMinFixedUiScale, display_scale::kMaxFixedUiScale);
  const bool was_auto = ui_scale_auto_;
  ui_scale_auto_ = false;
  if (!was_auto && std::abs(clamped - ui_scale_) < 1e-4F) {
    return;
  }
  ui_scale_ = clamped;
  // Fonts, text caches, transport icons and the layout all follow font_scale_ * ui_scale_: the forced refresh rebuilds them,
  // the same path as a change of the display DPI.
  handle_window_resize(true, true);
}

void Display::set_ui_scale_auto() {
  const bool was_auto = ui_scale_auto_;
  ui_scale_auto_ = true;
  const float automatic = compute_auto_ui_scale();
  if (was_auto && std::abs(automatic - ui_scale_) < 1e-4F) {
    return;
  }
  ui_scale_ = automatic;
  handle_window_resize(true, true);
}

bool Display::set_font_selection(const FontSelection& selection) {
  if (selection.mode == FontMode::CustomFile && selection.custom_file_path.empty()) {
    return false;
  }
  // Open the fonts first: a file that cannot be opened must leave the current font (and the saved setting) alone.
  try {
    TTF_FontPtr probe_fixed{open_ui_font_at_size(selection, 16, "small text")};
    TTF_FontPtr probe_interface{open_interface_font_at_size(selection, 16, FontWeight::Regular, "interface text")};
    TTF_FontPtr probe_semibold{open_interface_font_at_size(selection, 16, FontWeight::SemiBold, "settings text")};
  } catch (const std::exception& error) {
    notify_user(string_sprintf("Could not use that font: %s", error.what()));
    return false;
  }
  if (selection.mode == font_selection_.mode && selection.custom_file_path == font_selection_.custom_file_path) {
    return true;
  }
  font_selection_ = selection;
  if (settings_dialog_ != nullptr) {
    settings_dialog_->set_font_selection(selection);
  }
  if (help_panel_ != nullptr) {
    help_panel_->set_font_selection(selection);
  }
  // Fonts, text caches, transport icons and the layout follow the fonts: the forced refresh rebuilds them, as for set_ui_scale.
  handle_window_resize(true, true);
  notify_user("Interface font set to '" + ui_font_display_name(font_selection_) + "'");
  return true;
}

bool Display::apply_interface_font_change(SettingChange& change) {
  std::string value = change.value;
  if (!change.reset && value == "custom") {
    value = pick_font_file(window_);
    if (value.empty()) {
      return false;  // cancelled
    }
  }
  FontSelection selection;
  try {
    selection = parse_font_selection(value);
  } catch (const std::exception& error) {
    notify_user(string_sprintf("Could not use that font: %s", error.what()));
    return false;
  }
  if (!set_font_selection(selection)) {
    return false;
  }
  change.value = value;  // the spelling kept in the settings file (a path for a custom file)
  return true;
}

void Display::set_wheel_sensitivity(const float wheel_sensitivity) {
  wheel_sensitivity_ = wheel_sensitivity;
}

void Display::set_fps_pinned(const bool pinned) {
  fps_pinned_ = pinned;
}

void Display::set_settings_store(std::shared_ptr<SettingsStore> store) {
  settings_store_ = std::move(store);
  init_updater();
}

bool Display::capture_window_placement(int* width_out, int* height_out, int* x_out, int* y_out, window_position_setting::Rect* display_out, bool* display_known_out) const {
  if (window_ == nullptr) {
    return false;
  }
  const Uint32 flags = SDL_GetWindowFlags(window_);
  // The window as the user left it: the windowed size and position, also when the program is closed in fullscreen (the values from before).
  int width = 0;
  int height = 0;
  int x = 0;
  int y = 0;
  if ((flags & SDL_WINDOW_FULLSCREEN) != 0 || detect_fullscreen_like_state()) {
    if (!windowed_position_before_fullscreen_known_ || windowed_size_before_fullscreen_[0] <= 0 || windowed_size_before_fullscreen_[1] <= 0) {
      return false;  // the program started in fullscreen and never was windowed
    }
    width = windowed_size_before_fullscreen_[0];
    height = windowed_size_before_fullscreen_[1];
    x = windowed_position_before_fullscreen_[0];
    y = windowed_position_before_fullscreen_[1];
    if (high_dpi_allowed_) {
      // The size before fullscreen is in window units; --window-size counts drawable pixels with --high-dpi.
      width = static_cast<int>(std::lround(static_cast<float>(width) * drawable_to_window_width_factor_));
      height = static_cast<int>(std::lround(static_cast<float>(height) * drawable_to_window_height_factor_));
    }
  } else {
    SDL_GetWindowSize(window_, &width, &height);
    SDL_GetWindowPosition(window_, &x, &y);
    if (high_dpi_allowed_) {
      // --window-size counts drawable pixels with --high-dpi.
      int drawable_w = 0;
      int drawable_h = 0;
      query_render_output_size(drawable_w, drawable_h);
      if (drawable_w > 0 && drawable_h > 0) {
        width = drawable_w;
        height = drawable_h;
      }
    }
  }
  if (width < window_size_setting::kMinDimension || height < window_size_setting::kMinDimension) {
    return false;
  }

  // The display the window is on, to tell a later start whether the monitors are still the same.
  window_position_setting::Rect display_rect;
  const bool position_valid = std::abs(x) <= window_position_setting::kMaxCoordinate && std::abs(y) <= window_position_setting::kMaxCoordinate;
  bool display_known = false;
  if (position_valid) {
    int display_index = SDL_GetWindowDisplayIndex(window_);
    if ((flags & SDL_WINDOW_FULLSCREEN) == 0 && !detect_fullscreen_like_state()) {
      // The display that holds the title bar, as at the next start (a window half on two displays reports the one with most of its area).
      std::vector<window_position_setting::Rect> full_bounds;
      std::vector<window_position_setting::Rect> usable_bounds;
      collect_display_rects(&full_bounds, &usable_bounds);
      if (static_cast<int>(full_bounds.size()) == SDL_GetNumVideoDisplays()) {
        const int under_title = window_position_setting::visible_display_index(x, y, window_width_, usable_bounds);
        if (under_title >= 0) {
          display_index = under_title;
        }
      }
    }
    SDL_Rect bounds{0, 0, 0, 0};
    if (display_index >= 0 && SDL_GetDisplayBounds(display_index, &bounds) == 0 && bounds.w > 0 && bounds.h > 0) {
      display_rect = {bounds.x, bounds.y, bounds.w, bounds.h};
      display_known = true;
    }
  }

  *width_out = width;
  *height_out = height;
  *x_out = x;
  *y_out = y;
  *display_out = display_rect;
  *display_known_out = display_known;
  return true;
}

void Display::remember_window_size_for_next_start() {
  flush_pending_preferences(true);
  if (!remember_window_size_ || settings_store_ == nullptr || window_ == nullptr || settings_store_->window_size_mode() != WindowSizeMode::Last) {
    return;
  }
  const Uint32 flags = SDL_GetWindowFlags(window_);
  if ((flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) != 0) {
    return;  // not a size the user chose: keep the previous one
  }
  int width = 0;
  int height = 0;
  int x = 0;
  int y = 0;
  window_position_setting::Rect display_rect;
  bool display_known = false;
  if (!capture_window_placement(&width, &height, &x, &y, &display_rect, &display_known)) {
    return;
  }
  const bool position_valid = std::abs(x) <= window_position_setting::kMaxCoordinate && std::abs(y) <= window_position_setting::kMaxCoordinate;

  bool changed = settings_store_->set_last_window_size(width, height, high_dpi_allowed_);
  if (position_valid && display_known) {
    changed = settings_store_->set_last_window_position(x, y, display_rect) || changed;
  }
  if (changed && !settings_store_->save()) {
    std::cerr << "Warning: could not save the window size and position: " << settings_store_->last_error() << std::endl;
  }
}

void Display::save_runtime_preference(const SettingId id, const std::string& value) {
  // A Restart setting changed by a key while the program runs (the bit depth): the session runs with the new value now.
  const auto session = session_restart_values_.find(id);
  if (session != session_restart_values_.end()) {
    const SettingDescriptor* d = find_setting_descriptor(id);
    session->second = d != nullptr ? normalized_setting_text(*d, value) : value;
  }
  if (!remember_preferences_ || settings_store_ == nullptr || settings_store_->path().empty() || !is_runtime_persisted_setting(id)) {
    return;
  }
  const SettingDescriptor* descriptor = find_setting_descriptor(id);
  if (descriptor == nullptr || descriptor->key.empty()) {
    return;
  }
  if (settings_store_->set_preference(descriptor->key, value, descriptor->default_value)) {
    // Written when the value stays put for a moment: a held key changes it many times a second.
    preferences_save_pending_ = true;
    preferences_save_due_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  }
}

void Display::flush_pending_preferences(const bool force) {
  if (!preferences_save_pending_ || (!force && std::chrono::steady_clock::now() < preferences_save_due_)) {
    return;
  }
  preferences_save_pending_ = false;
  if (settings_store_ != nullptr && !settings_store_->save()) {
    notify_user("Could not save the settings: " + settings_store_->last_error());
  }
}

void Display::set_settings_snapshot(const SettingsSnapshot& snapshot) {
  external_settings_snapshot_ = snapshot;
}

std::vector<SettingChange> Display::take_pending_setting_changes() {
  std::vector<SettingChange> result;
  result.swap(pending_setting_changes_);
  return result;
}

bool Display::is_settings_dialog_open() const {
  return settings_dialog_ != nullptr && settings_dialog_->is_open();
}

bool Display::is_quick_settings_open() const {
  return settings_dialog_ != nullptr && settings_dialog_->is_popover_open();
}

SettingsDialog& Display::ensure_settings_dialog() {
  if (settings_dialog_ == nullptr) {
    settings_dialog_ = std::make_unique<SettingsDialog>(renderer_, font_selection_);
  }
  settings_dialog_->set_scale(std::max(1.0F, font_scale_ * ui_scale_));
  return *settings_dialog_;
}

void Display::toggle_settings_dialog() {
  SettingsDialog& dialog = ensure_settings_dialog();
  if (dialog.is_open()) {
    dialog.close();
    return;
  }
  open_settings_dialog(SettingsTab::Display, true);
}

// Opens the full dialog (closing the popover). keep_tab: show the tab that was last open instead of tab.
void Display::open_settings_dialog(const SettingsTab tab, const bool keep_tab) {
  SettingsDialog& dialog = ensure_settings_dialog();
  dialog.close_popover();
  transport_timeline_dragging_ = false;
  transport_button_pressed_ = false;
  explorer_status_valid_ = false;  // the menu may have been changed since the dialog was last open
  dialog.set_snapshot(build_settings_snapshot());
  dialog.open();
  if (!keep_tab) {
    dialog.select_tab(tab);
  }
}

bool Display::settings_gear_rect(SDL_Rect* rect) const {
  std::vector<TransportButton> buttons;
  layout_transport_buttons(buttons);
  for (const TransportButton& button : buttons) {
    if (button.command == TransportCommand::Settings) {
      if (rect != nullptr) {
        *rect = button.rect;
      }
      return true;
    }
  }
  return false;
}

// The gear button: the quick settings popover above it (a second click on the gear, a click elsewhere or Escape closes it). When the
// button is not shown or the window is too small for a readable popover, the full dialog opens instead.
void Display::toggle_quick_settings() {
  SettingsDialog& dialog = ensure_settings_dialog();
  if (dialog.is_popover_open()) {
    dialog.close_popover();
    return;
  }
  if (dialog.is_open()) {
    dialog.close();
    return;
  }
  SDL_Rect gear{0, 0, 0, 0};
  if (!settings_gear_rect(&gear)) {
    open_settings_dialog(SettingsTab::Display, true);
    return;
  }
  transport_timeline_dragging_ = false;
  explorer_status_valid_ = false;
  dialog.set_snapshot(build_settings_snapshot());
  if (!dialog.open_popover(gear)) {
    open_settings_dialog(SettingsTab::Display, true);
  }
}

SettingsSnapshot Display::build_settings_snapshot() const {
  // Values owned by VideoCompare come from its once-per-loop snapshot; the ones Display owns are read here, so a shortcut
  // that changed them is shown at once.
  SettingsSnapshot snapshot = external_settings_snapshot_;
  snapshot.set(SettingId::DisplayMode, mode_to_string(mode_));
  snapshot.set(SettingId::AspectLock, aspect_lock_mode_to_string(aspect_lock_mode_));
  snapshot.set(SettingId::UiScale, string_sprintf("%.2f", ui_scale_));  // the effective value, also in automatic mode
  snapshot.set_automatic(SettingId::UiScale, ui_scale_auto_);
  snapshot.set(SettingId::InterfaceFont, interface_font_choice_name(font_selection_));
  if (font_selection_.mode == FontMode::CustomFile) {
    snapshot.set_hint(SettingId::InterfaceFont, "Used for all text: " + get_file_name_and_extension(font_selection_.custom_file_path));
  }
  snapshot.set(SettingId::AppIcon, app_icon_name(app_icon_));
  snapshot.set(SettingId::TextureFiltering, bilinear_texture_filtering_ ? "on" : "off");
  snapshot.set(SettingId::InputAlignment, fast_input_alignment_ ? "on" : "off");
  snapshot.set(SettingId::WheelSensitivity, string_sprintf("%.1f", wheel_sensitivity_));
  snapshot.set(SettingId::ShowRates, fps_pinned_ ? "on" : "off");
  snapshot.set(SettingId::LoopNow, buffer_play_loop_mode_ == Loop::ForwardOnly ? "fw" : (buffer_play_loop_mode_ == Loop::ReverseOnly ? "bw" : (buffer_play_loop_mode_ == Loop::PingPong ? "pp" : "off")));

  // Restart settings show the value this session runs with until the user changes them in the dialog; then what is saved (what a
  // restart or the next launch uses). The launch-only ones always show what is saved. A row whose value differs from the session's is
  // pending: it gets a badge, and "Restart now" appears for the ones a restart applies.
  for (const SettingDescriptor& d : settings_descriptors()) {
    if (!d.live && d.kind != SettingKind::Button) {
      const auto session = session_restart_values_.find(d.id);
      const bool shows_session = session != session_restart_values_.end() && !is_launch_only_setting(d.id) && restart_touched_.count(d.id) == 0;
      snapshot.set(d.id, shows_session ? session->second : saved_setting_value(d));
    }
  }
  snapshot.pending = pending_restart_settings(snapshot.values, session_restart_values_);

  // Auto-loop and the on-demand history exclude each other: whichever is on (saved, or running for on-demand) greys the other.
  const auto saved = [&](SettingId id) {
    const SettingDescriptor* d = find_setting_descriptor(id);
    return d != nullptr ? saved_setting_value(*d) : std::string();
  };
  if (saved(SettingId::FrameBufferOnDemand) == "on" && snapshot.disabled.count(SettingId::AutoLoop) == 0) {
    snapshot.set_disabled(SettingId::AutoLoop, "Not available with 'Rebuild history on demand' (Performance tab)");
  }
  if (saved(SettingId::FrameBufferOnDemand) != "on" && saved(SettingId::AutoLoop) != "off") {
    snapshot.set_disabled(SettingId::FrameBufferOnDemand, "Not available while Auto-loop is on (Playback & seek tab)");
  }

  // Windows integration tab: the saved choices, and the registration status (read from the registry while that tab is shown).
  {
    ExplorerMenuSettings menu;
    if (settings_store_ != nullptr) {
      menu = explorer_settings_from_store(*settings_store_);
    }
    const auto on_off = [](const bool on) { return on ? "on" : "off"; };
    snapshot.set(SettingId::ExplorerEntryCompare, on_off(menu.entry(ExplorerEntry::Compare)));
    snapshot.set(SettingId::ExplorerEntryLeftRef, on_off(menu.entry(ExplorerEntry::SetLeft) || menu.entry(ExplorerEntry::CompareWithLeft)));
    snapshot.set(SettingId::ExplorerEntryCompareWith, on_off(menu.entry(ExplorerEntry::CompareWith)));
    snapshot.set(SettingId::ExplorerPlacement, menu.top_level ? "top" : "submenu");
    for (size_t i = 0; i < explorer_all_extensions().size(); ++i) {
      snapshot.set(static_cast<SettingId>(static_cast<int>(SettingId::ExplorerExtMkv) + static_cast<int>(i)), on_off(menu.has_extension(explorer_all_extensions()[i])));
    }
    const ExplorerStatus& status = current_explorer_status();
    set_explorer_registration_snapshot(&snapshot, status.state == ExplorerState::Registered ? "registered" : (status.state == ExplorerState::RegisteredOther ? "other" : "none"), status.command_exe);
  }

  // About tab texts.
  fill_update_snapshot(&snapshot);
  const std::vector<std::string> about = about_lines();
  snapshot.set_label(SettingId::AboutCopyVersion, about.empty() ? std::string("video-compare") : about.front());
  std::string details;
  for (size_t i = 1; i < about.size(); ++i) {
    details += (i > 1 ? "\n" : "") + about[i];
  }
  snapshot.set_hint(SettingId::AboutCopyVersion, details);
  snapshot.set_hint(SettingId::AboutSettingsFolder, settings_store_ != nullptr && !settings_store_->path().empty() ? settings_store_->path() : std::string("No settings folder available"));
  return snapshot;
}

std::string Display::saved_setting_value(const SettingDescriptor& descriptor) const {
  if (descriptor.id == SettingId::WindowSizeAtStart) {
    // window-size-at-start, or the window-fit-display flag of a file written by an older build
    return settings_store_ != nullptr ? window_size_mode_text(settings_store_->window_size_mode()) : descriptor.default_value;
  }
  std::string text;
  if (settings_store_ == nullptr || !settings_store_->get(descriptor.key, &text)) {
    return descriptor.default_value;
  }
  return normalized_setting_text(descriptor, text);
}

std::string Display::normalized_setting_text(const SettingDescriptor& descriptor, std::string text) {
  size_t begin = text.find_first_not_of(" \t");
  size_t end = text.find_last_not_of(" \t");
  text = begin == std::string::npos ? std::string() : text.substr(begin, end - begin + 1);
  for (char& ch : text) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  switch (descriptor.kind) {
    case SettingKind::Toggle:
    case SettingKind::Choice:
      if (descriptor.kind == SettingKind::Toggle || (descriptor.choice_values.size() == 2 && descriptor.choice_values[0] == "off")) {
        if (text == "on" || text == "true" || text == "1" || text == "yes") {
          return "on";
        }
        if (text == "off" || text == "false" || text == "0" || text == "no") {
          return "off";
        }
        return descriptor.default_value;
      }
      return text.empty() ? descriptor.default_value : text;
    case SettingKind::Stepper: {
      char* parse_end = nullptr;
      const double number = std::strtod(text.c_str(), &parse_end);
      if (text.empty() || parse_end == text.c_str()) {
        return descriptor.default_value;
      }
      return format_stepper_value(descriptor, std::max(descriptor.min_value, std::min(descriptor.max_value, number)));
    }
    default:
      return descriptor.default_value;
  }
}

std::vector<std::string> Display::about_lines() const {
  std::vector<std::string> lines;
  lines.push_back("video-compare " + version_with_mod());
  lines.push_back(std::string("FFmpeg ") + av_version_info());
  SDL_version sdl_version;
  SDL_GetVersion(&sdl_version);
  const SDL_version* ttf_version = TTF_Linked_Version();
  lines.push_back(string_sprintf("SDL %u.%u.%u, SDL_ttf %u.%u.%u", sdl_version.major, sdl_version.minor, sdl_version.patch, ttf_version->major, ttf_version->minor, ttf_version->patch));
  return lines;
}

// ---- Built-in updater ----
// The check runs in a background thread of UpdateChecker; this code only reads its status once per frame, on the main thread. The install is
// done by video-compare-update.exe, which is started when the user clicks Install in the About tab (or the chip, which opens that tab).

void Display::init_updater() {
  update_checker_.reset();
  update_seen_generation_ = 0;
  if (settings_store_ == nullptr) {
    return;
  }
  const UpdateEnvironment environment = detect_update_environment();
  update_checker_ = std::make_unique<UpdateChecker>(environment, VersionInfo::mod_version, av_version_info());
  if (!environment.active) {
    return;
  }
  delete_old_update_files(environment);
  std::string value;
  const bool enabled = !(settings_store_->get("check-updates", &value) && value == "off");
  long long last_check = 0;
  if (settings_store_->get("last-update-check", &value)) {
    last_check = std::strtoll(value.c_str(), nullptr, 10);
  }
  // With --no-settings-file (remember_preferences_ is off) the time of the check is not saved, so there is no automatic check.
  if (enabled && remember_preferences_ && !settings_store_->path().empty() && update_check_due(last_check, static_cast<long long>(std::time(nullptr)))) {
    update_checker_->start_check(false);
  }
}

void Display::poll_update_status() {
  if (update_checker_ == nullptr) {
    return;
  }
  const UpdateStatus status = update_checker_->status();
  if (status.generation == update_seen_generation_) {
    return;
  }
  update_seen_generation_ = status.generation;
  if ((status.state == UpdateState::UpToDate || status.state == UpdateState::Available) && remember_preferences_ && settings_store_ != nullptr && !settings_store_->path().empty()) {
    settings_store_->set("last-update-check", std::to_string(status.checked_at));
    if (!settings_store_->save()) {
      std::cerr << "Warning: could not save the time of the update check: " << settings_store_->last_error() << std::endl;
    }
  }
  switch (status.state) {
    case UpdateState::Available:
      notify_user("Update available: " + status.new_version + " (click Update available, or open Settings, About)");
      break;
    case UpdateState::UpToDate:
      if (status.manual) {
        notify_user("video-compare is up to date (" + VersionInfo::mod_version + ")");
      }
      break;
    case UpdateState::Failed:
      if (status.manual) {
        notify_user("Update check failed: " + status.error);
      } else {
        std::cerr << "Update check failed: " << status.error << std::endl;
      }
      break;
    default:
      break;
  }
}

void Display::start_update_check_now() {
  if (update_checker_ == nullptr || !update_checker_->active()) {
    notify_user("Updates are not available for this copy");
    return;
  }
  update_checker_->start_check(true);
  notify_user("Checking for updates...");
}

void Display::install_update() {
  std::string error;
  if (update_checker_ != nullptr && update_checker_->launch_install(&error)) {
    notify_user("Starting the update: video-compare closes and starts again when it is done");
    quit_ = true;
  } else {
    notify_user("Could not start the update: " + error);
  }
}

void Display::fill_update_snapshot(SettingsSnapshot* snapshot) const {
  std::string saved;
  snapshot->set(SettingId::UpdateAuto, settings_store_ != nullptr && settings_store_->get("check-updates", &saved) && saved == "off" ? "off" : "on");
  if (update_checker_ == nullptr || !update_checker_->active()) {
    snapshot->set_label(SettingId::AboutUpdateCheck, "Updates are not available for this copy");
    snapshot->set_status(SettingId::AboutUpdateCheck, "off");
    snapshot->set_hint(SettingId::AboutUpdateCheck, update_checker_ != nullptr ? update_checker_->environment().reason : std::string("Updates are available on Windows only."));
    snapshot->set_button(SettingId::AboutUpdateCheck, "");
    snapshot->set_button(SettingId::AboutUpdateInstall, "");
    snapshot->set_disabled(SettingId::UpdateAuto, "Updates are not available for this copy");
    return;
  }
  const UpdateStatus status = update_checker_->status();
  std::string checked = "Not checked yet";
  if (status.checked_at > 0) {
    const std::time_t when = static_cast<std::time_t>(status.checked_at);
    char text[64];
    if (std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", std::localtime(&when)) > 0) {
      checked = std::string("Last check: ") + text;
    }
  } else if (settings_store_ != nullptr && settings_store_->get("last-update-check", &saved)) {
    const std::time_t when = static_cast<std::time_t>(std::strtoll(saved.c_str(), nullptr, 10));
    char text[64];
    if (when > 0 && std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", std::localtime(&when)) > 0) {
      checked = std::string("Last check: ") + text;
    }
  }
  snapshot->set_button(SettingId::AboutUpdateCheck, "Check now");
  snapshot->set_button(SettingId::AboutUpdateInstall, "");
  switch (status.state) {
    case UpdateState::Checking:
      snapshot->set_label(SettingId::AboutUpdateCheck, "Checking for updates...");
      snapshot->set_status(SettingId::AboutUpdateCheck, "warn");
      snapshot->set_hint(SettingId::AboutUpdateCheck, "Current version " + VersionInfo::mod_version);
      snapshot->set_button(SettingId::AboutUpdateCheck, "Checking...");
      break;
    case UpdateState::Available: {
      snapshot->set_label(SettingId::AboutUpdateCheck, "Update available: " + status.new_version);
      snapshot->set_status(SettingId::AboutUpdateCheck, "warn");
      std::string hint = "Current version " + VersionInfo::mod_version + ". Download: " + string_sprintf("%.1f MB", static_cast<double>(status.download_bytes) / (1024.0 * 1024.0)) + (status.ffmpeg_changes ? " (with the FFmpeg libraries)" : "");
      const std::string notes = summarize_release_notes(status.notes, 3, 90);
      if (!notes.empty()) {
        hint += "\n" + notes;
      }
      snapshot->set_hint(SettingId::AboutUpdateCheck, hint);
      snapshot->set_button(SettingId::AboutUpdateInstall, "Install");
      break;
    }
    case UpdateState::Failed:
      snapshot->set_label(SettingId::AboutUpdateCheck, "Update check failed");
      snapshot->set_status(SettingId::AboutUpdateCheck, "warn");
      snapshot->set_hint(SettingId::AboutUpdateCheck, status.error);
      break;
    case UpdateState::UpToDate:
      snapshot->set_label(SettingId::AboutUpdateCheck, "Up to date");
      snapshot->set_status(SettingId::AboutUpdateCheck, "ok");
      snapshot->set_hint(SettingId::AboutUpdateCheck, "Version " + VersionInfo::mod_version + ". " + checked);
      break;
    case UpdateState::Idle:
    default:
      snapshot->set_label(SettingId::AboutUpdateCheck, "Updates");
      snapshot->set_status(SettingId::AboutUpdateCheck, "off");
      snapshot->set_hint(SettingId::AboutUpdateCheck, "Version " + VersionInfo::mod_version + ". " + checked);
      break;
  }
}

void Display::toggle_help_panel() {
  if (help_panel_ == nullptr) {
    help_panel_ = std::make_unique<HelpPanel>(renderer_, font_selection_);
  }
  if (help_panel_->is_open()) {
    help_panel_->close();
    return;
  }
  if (settings_dialog_ != nullptr) {
    settings_dialog_->close_popover();  // the quick settings and the help do not share the screen
  }
  transport_timeline_dragging_ = false;
  transport_button_pressed_ = false;
  help_panel_->set_scale(std::max(1.0F, font_scale_ * ui_scale_));
  help_panel_->open();
}

// The help panel is modal: while it is open it takes every mouse, wheel and key press (see HelpPanel::handle_event).
bool Display::handle_help_panel_event(const SDL_Event& event) {
  if (help_panel_ == nullptr || !help_panel_->wants_events()) {
    return false;
  }

  SDL_Event local = event;
  switch (event.type) {
    case SDL_MOUSEMOTION:
      mouse_x_ = event.motion.x;
      mouse_y_ = event.motion.y;
      local.motion.x = static_cast<Sint32>(std::lround(static_cast<float>(event.motion.x) * drawable_to_window_width_factor_));
      local.motion.y = static_cast<Sint32>(std::lround(static_cast<float>(event.motion.y) * drawable_to_window_height_factor_));
      break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
      mouse_x_ = event.button.x;
      mouse_y_ = event.button.y;
      local.button.x = static_cast<Sint32>(std::lround(static_cast<float>(event.button.x) * drawable_to_window_width_factor_));
      local.button.y = static_cast<Sint32>(std::lround(static_cast<float>(event.button.y) * drawable_to_window_height_factor_));
      break;
    default:
      break;
  }

  help_panel_->set_scale(std::max(1.0F, font_scale_ * ui_scale_));
  return help_panel_->handle_event(local);
}

bool Display::handle_settings_dialog_event(const SDL_Event& event) {
  if (settings_dialog_ == nullptr || !settings_dialog_->wants_events()) {
    return false;
  }

  SDL_Event local = event;
  switch (event.type) {
    case SDL_MOUSEMOTION:
      mouse_x_ = event.motion.x;
      mouse_y_ = event.motion.y;
      local.motion.x = static_cast<Sint32>(std::lround(static_cast<float>(event.motion.x) * drawable_to_window_width_factor_));
      local.motion.y = static_cast<Sint32>(std::lround(static_cast<float>(event.motion.y) * drawable_to_window_height_factor_));
      break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
      mouse_x_ = event.button.x;
      mouse_y_ = event.button.y;
      local.button.x = static_cast<Sint32>(std::lround(static_cast<float>(event.button.x) * drawable_to_window_width_factor_));
      local.button.y = static_cast<Sint32>(std::lround(static_cast<float>(event.button.y) * drawable_to_window_height_factor_));
      break;
    case SDL_KEYDOWN:
      if ((event.key.keysym.mod & KMOD_CTRL) != 0 && (event.key.keysym.sym == SDLK_COMMA || event.key.keysym.sym == SDLK_KP_COMMA)) {
        if (settings_dialog_->is_popover_open()) {
          open_settings_dialog(SettingsTab::Display, true);  // Ctrl+, from the popover: the full dialog, on the tab last used
        } else {
          settings_dialog_->close();
        }
        return true;
      }
      break;
    default:
      break;
  }

  settings_dialog_->set_scale(std::max(1.0F, font_scale_ * ui_scale_));
  const bool consumed = settings_dialog_->handle_event(local);
  apply_settings_dialog_changes();
  if (settings_dialog_->take_all_settings_request()) {
    open_settings_dialog(SettingsTab::Display, false);  // "All settings..." of the popover
  }
  if (settings_dialog_->take_restart_request()) {
    request_restart();
  }
  return consumed;
}

void Display::apply_settings_dialog_changes() {
  if (settings_dialog_ == nullptr) {
    return;
  }
  std::vector<SettingChange> changes = settings_dialog_->take_changes();
  if (changes.empty()) {
    return;
  }

  // The buttons of the About tab are actions, not settings; Reset all turns into a reset of every setting.
  bool reset_all = false;
  for (auto it = changes.begin(); it != changes.end();) {
    if (is_session_setting(it->id)) {
      // The loop playing now: the same call as the Loop button, nothing is saved.
      if (it->id == SettingId::LoopNow) {
        const std::string& v = it->value;
        set_buffer_play_loop_mode(v == "fw" ? Loop::ForwardOnly : (v == "bw" ? Loop::ReverseOnly : (v == "pp" ? Loop::PingPong : Loop::Off)));
      }
      it = changes.erase(it);
    } else if (is_action_setting(it->id)) {
      reset_all = handle_settings_action(it->id) || reset_all;
      it = changes.erase(it);
    } else {
      ++it;
    }
  }
  if (reset_all) {
    changes.clear();
    for (const SettingDescriptor& d : settings_descriptors()) {
      if (d.kind != SettingKind::Button && d.tab != SettingsTab::Windows && !d.session) {  // Reset all does not touch the Explorer menu
        changes.push_back(SettingChange{d.id, d.key, d.default_value, true});
      }
    }
  }
  if (!changes.empty()) {
    apply_setting_changes(changes, reset_all);
  }
}

bool Display::handle_settings_action(SettingId id) {
  const std::vector<std::string> lines = about_lines();
  switch (id) {
    case SettingId::AboutCopyVersion: {
      std::string text;
      for (const std::string& line : lines) {
        text += line + "\n";
      }
      if (SDL_SetClipboardText(text.c_str()) == 0) {
        notify_user("Version information copied to the clipboard");
      } else {
        notify_user(string_sprintf("Could not copy to the clipboard: %s", SDL_GetError()));
      }
      return false;
    }
    case SettingId::AboutSettingsFolder:
      if (settings_store_ == nullptr || settings_store_->path().empty()) {
        notify_user("No settings folder available");
      } else if (!settings_store_->ensure_folder() || !open_folder_in_shell(settings_store_->folder())) {
        notify_user("Could not open the settings folder: " + settings_store_->folder());
      }
      return false;
    case SettingId::AboutExport: {
      if (settings_store_ == nullptr) {
        notify_user("No settings to export");
        return false;
      }
      const std::string default_name = "video-compare.opt";
      // Without a native picker (not Windows) the file goes into the current folder under the default name.
      const std::string path = native_shell_actions_available() ? pick_options_file_save_path(window_, default_name) : default_name;
      if (path.empty()) {
        return false;  // cancelled
      }
      int count = 0;
      std::string error;
      if (write_options_file(*settings_store_, path, &count, &error)) {
        notify_user(string_sprintf("Exported %d option(s) to %s", count, get_file_name_and_extension(path).c_str()));
      } else {
        notify_user("Could not export the settings: " + error);
      }
      return false;
    }
    case SettingId::AboutResetAll:
      return true;
    case SettingId::AboutUpdateCheck:
      start_update_check_now();
      return false;
    case SettingId::AboutUpdateInstall:
      install_update();
      return false;
    case SettingId::ExplorerRegister:
      register_explorer_menu();
      return false;
    case SettingId::ExplorerUnregister:
      unregister_explorer_menu();
      return false;
    default:
      return false;
  }
}

ExplorerRegistration Display::explorer_registration() const {
  ExplorerRegistration registration;
  registration.icon_exe = explorer_running_exe_path();
  registration.command_exe = explorer_launcher_path(registration.icon_exe);
  registration.icon_id = app_icon_resource_id(app_icon_);
  return registration;
}

const ExplorerStatus& Display::current_explorer_status() const {
  const bool tab_shown = settings_dialog_ != nullptr && ((settings_dialog_->is_open() && settings_dialog_->current_tab() == SettingsTab::Windows) || settings_dialog_->is_popover_open());
  const Uint32 now = SDL_GetTicks();
  if (!explorer_status_valid_ || (tab_shown && now - explorer_status_ticks_ >= 2000U)) {
    const ExplorerRegistration registration = explorer_registration();
    explorer_status_cache_ = explorer_status(EXPLORER_CLASSES_ROOT, {registration.command_exe});  // only the launcher: video-compare.exe itself no longer runs the commands
    explorer_status_ticks_ = now;
    explorer_status_valid_ = true;
  }
  return explorer_status_cache_;
}

void Display::register_explorer_menu() {
  const ExplorerMenuSettings menu = settings_store_ != nullptr ? explorer_settings_from_store(*settings_store_) : ExplorerMenuSettings();
  const ExplorerRegistration registration = explorer_registration();
  std::string error;
  if (!explorer_launcher_available(registration.command_exe, &error)) {
    notify_user("Could not register the Explorer menu: " + error);  // never register video-compare.exe itself: it has no --explorer-* options
  } else if (explorer_register(registration, menu, &error)) {
    notify_user(string_sprintf("Explorer menu registered for %d file type(s)", static_cast<int>(menu.extensions.size())));
  } else {
    notify_user("Could not register the Explorer menu: " + error);
  }
  explorer_status_valid_ = false;
}

void Display::unregister_explorer_menu() {
  std::string error;
  if (explorer_unregister(EXPLORER_CLASSES_ROOT, true, &error)) {
    notify_user("Explorer menu removed");
  } else {
    notify_user("Could not remove the Explorer menu: " + error);
  }
  explorer_status_valid_ = false;
}

// The registered entries carry the chosen icon: when the menu is registered for this copy, its Icon values follow the setting.
void Display::update_explorer_icon() {
  explorer_status_valid_ = false;
  if (current_explorer_status().state != ExplorerState::Registered) {
    return;
  }
  std::string error;
  explorer_set_icon(explorer_registration(), &error);
  explorer_status_valid_ = false;
}

// The entry switches and file type chips are lists in three settings keys, not one key each.
void Display::apply_explorer_list_changes(std::vector<SettingChange>& changes) {
  ExplorerMenuSettings menu = settings_store_ != nullptr ? explorer_settings_from_store(*settings_store_) : ExplorerMenuSettings();
  bool entries_changed = false;
  bool extensions_changed = false;
  bool entries_reset = false;
  bool extensions_reset = false;
  for (auto it = changes.begin(); it != changes.end();) {
    if (!is_explorer_list_setting(it->id)) {
      ++it;
      continue;
    }
    const bool is_entry = it->id == SettingId::ExplorerEntryCompare || it->id == SettingId::ExplorerEntryLeftRef || it->id == SettingId::ExplorerEntryCompareWith;
    const bool on = it->value == "on";
    if (it->reset) {
      (is_entry ? entries_reset : extensions_reset) = true;
    } else if (it->id == SettingId::ExplorerEntryCompare) {
      menu.entries[static_cast<int>(ExplorerEntry::Compare)] = on;
      entries_changed = true;
    } else if (it->id == SettingId::ExplorerEntryLeftRef) {
      menu.entries[static_cast<int>(ExplorerEntry::SetLeft)] = on;
      menu.entries[static_cast<int>(ExplorerEntry::CompareWithLeft)] = on;
      entries_changed = true;
    } else if (it->id == SettingId::ExplorerEntryCompareWith) {
      menu.entries[static_cast<int>(ExplorerEntry::CompareWith)] = on;
      entries_changed = true;
    } else {
      const size_t index = static_cast<size_t>(static_cast<int>(it->id) - static_cast<int>(SettingId::ExplorerExtMkv));
      if (index < explorer_all_extensions().size()) {
        menu.set_extension(explorer_all_extensions()[index], on);
        extensions_changed = true;
      }
    }
    it = changes.erase(it);
  }
  if (settings_store_ == nullptr) {
    return;
  }
  if (entries_reset) {
    settings_store_->erase("explorer-entries");
  } else if (entries_changed) {
    settings_store_->set("explorer-entries", explorer_entries_text(menu));
  }
  if (extensions_reset) {
    settings_store_->erase("explorer-extensions");
  } else if (extensions_changed) {
    settings_store_->set("explorer-extensions", explorer_extensions_text(menu));
  }
}

void Display::apply_setting_changes(std::vector<SettingChange>& changes, const bool reset_all) {
  // A setting the dialog shows greyed (Auto-loop with the on-demand history and the reverse) ignores a change that would break the pair.
  if (!reset_all) {
    const SettingsSnapshot current = build_settings_snapshot();
    for (auto it = changes.begin(); it != changes.end();) {
      if (!it->reset && current.disabled.count(it->id) != 0) {
        notify_user(current.disabled.at(it->id));
        it = changes.erase(it);
      } else {
        ++it;
      }
    }
  }

  // The Explorer menu lists are edited in the store here (they are not "key = value" changes); the common save below writes them.
  apply_explorer_list_changes(changes);

  // The font is applied before anything is saved: a cancelled picker or an unreadable file saves nothing.
  for (auto it = changes.begin(); it != changes.end();) {
    if (it->id == SettingId::InterfaceFont && !apply_interface_font_change(*it)) {
      it = changes.erase(it);
    } else {
      ++it;
    }
  }

  // The Restart rows the user changed show the saved value from now on (build_settings_snapshot).
  for (const SettingChange& change : changes) {
    if (is_restart_setting(change.id)) {
      restart_touched_.insert(change.id);
    }
  }
  if (reset_all) {
    for (const SettingDescriptor& d : settings_descriptors()) {
      if (is_restart_setting(d.id)) {
        restart_touched_.insert(d.id);
      }
    }
  }

  // A click in the dialog is a deliberate choice, so it is saved even when this run started with --no-settings-file.
  if (settings_store_ != nullptr) {
    if (reset_all) {
      settings_store_->clear_settings();
    }
    for (const SettingChange& change : changes) {
      if (change.id == SettingId::WindowSizeAtStart) {
        settings_store_->erase("window-fit-display");  // the new key replaces the flag of older builds
      }
      if (change.reset) {
        settings_store_->erase(change.key);
      } else {
        settings_store_->set(change.key, change.value);
      }
    }
    if (!settings_store_->save()) {
      notify_user("Could not save the settings: " + settings_store_->last_error());
    }
  }

  if (reset_all) {
    notify_user("All settings were reset to their defaults");
  }
  // A Restart setting changes nothing in this run: say when it will apply.
  if (!reset_all && changes.size() == 1 && !changes[0].reset) {
    const SettingDescriptor* d = find_setting_descriptor(changes[0].id);
    if (d != nullptr && !d->live && is_restart_setting(d->id)) {
      const std::string name = d->group.empty() ? d->label : d->group_label + ", " + d->button_label;
      const bool pending = build_settings_snapshot().pending.count(d->id) != 0;
      if (is_launch_only_setting(d->id)) {
        notify_user("Saved: " + name + " applies at the next launch");
      } else if (pending) {
        notify_user("Saved: " + name + " applies after Restart now");
      }
    }
  }

  for (const SettingChange& change : changes) {
    const bool on = change.value == "on";
    switch (change.id) {
      case SettingId::DisplayMode:
        if (change.value == "split") {
          set_display_mode(Mode::Split);
        } else if (change.value == "vstack") {
          set_display_mode(Mode::VStack);
        } else if (change.value == "hstack") {
          set_display_mode(Mode::HStack);
        }
        break;
      case SettingId::AspectLock:
        if (change.value == "content") {
          set_aspect_lock_mode(AspectLockMode::Content);
        } else if (change.value == "window") {
          set_aspect_lock_mode(AspectLockMode::Window);
        } else if (change.value == "off") {
          set_aspect_lock_mode(AspectLockMode::Off);
        }
        break;
      case SettingId::UiScale: {
        display_scale::UiScaleSetting setting;
        if (display_scale::parse_ui_scale(change.value, &setting)) {
          if (setting.automatic) {
            set_ui_scale_auto();
          } else {
            set_ui_scale(setting.value);
          }
        }
        break;
      }
      case SettingId::InterfaceFont:
        break;  // applied above
      case SettingId::AppIcon: {
        AppIcon icon = AppIcon::Split;
        if (parse_app_icon(change.value, &icon)) {
          set_app_icon(icon);
          update_explorer_icon();
        }
        break;
      }
      case SettingId::TextureFiltering:
        set_bilinear_texture_filtering(on);
        break;
      case SettingId::InputAlignment:
        set_fast_input_alignment(on);
        break;
      case SettingId::WheelSensitivity: {
        const double value = std::strtod(change.value.c_str(), nullptr);
        if (value != 0.0) {
          set_wheel_sensitivity(static_cast<float>(value));
        }
        break;
      }
      case SettingId::ShowRates:
        set_fps_pinned(on);
        break;
      case SettingId::HighDpi:
      case SettingId::WindowSizeAtStart:
      case SettingId::StartFullscreen:
      case SettingId::TenBpc:
      case SettingId::AutoCrop:
      case SettingId::FrameBufferSize:
      case SettingId::FrameBufferOnDemand:
      case SettingId::HwAccel:
      case SettingId::HistogramWindow:
      case SettingId::VectorscopeWindow:
      case SettingId::WaveformWindow:
        break;  // Restart settings: saved above, applied at the next launch, never in this run
      case SettingId::ExplorerPlacement:
        break;  // saved above; the registry follows at the next (re-)registration
      default:
        // Owned by VideoCompare: queued for it to apply (take_pending_setting_changes).
        pending_setting_changes_.push_back(change);
        break;
    }
  }
}

bool Display::get_quit() const {
  return quit_;
}

bool Display::get_play() const {
  return play_;
}

void Display::pause_playback() {
  play_ = false;
  tick_playback_ = false;
}

void Display::request_automatic_video_sync() {
  const bool was_playing = play_;
  handle_transport_command(TransportCommand::AutoVideoSync);
  resume_after_auto_sync_ = was_playing;
  input_received_ = true;
}

bool Display::resume_playback_after_auto_sync() {
  const bool resume = resume_after_auto_sync_ && !play_ && buffer_play_loop_mode_ == Loop::Off;
  resume_after_auto_sync_ = false;
  if (resume) {
    play_ = true;
    tick_playback_ = true;
    input_received_ = true;
  }
  return resume;
}

Display::Loop Display::get_buffer_play_loop_mode() const {
  return buffer_play_loop_mode_;
}

void Display::set_buffer_play_loop_mode(const Display::Loop& mode) {
  buffer_play_loop_mode_ = mode;
  play_ = false;
  tick_playback_ = true;

  if (mode == Loop::ForwardOnly) {
    buffer_play_forward_ = true;
  } else if (mode == Loop::ReverseOnly) {
    buffer_play_forward_ = false;
  }
}

bool Display::get_buffer_play_forward() const {
  return buffer_play_forward_;
}

void Display::toggle_buffer_play_direction() {
  buffer_play_forward_ = !buffer_play_forward_;
}

bool Display::get_fast_input_alignment() const {
  return fast_input_alignment_;
}

bool Display::get_swap_left_right() const {
  return swap_left_right_;
}

float Display::get_seek_relative() const {
  return seek_relative_;
}

bool Display::get_seek_from_start() const {
  return seek_from_start_;
}

bool Display::get_seek_exact_requested() const {
  return seek_exact_requested_;
}

int Display::get_frame_buffer_offset_delta() const {
  return frame_buffer_offset_delta_;
}

int Display::get_frame_navigation_delta() const {
  return frame_navigation_delta_;
}

bool Display::get_frame_step_forward_requested() const {
  return frame_step_forward_requested_;
}

int Display::get_keyframe_navigation_delta() const {
  return keyframe_navigation_delta_;
}

int Display::get_shift_right_frames() const {
  return shift_right_frames_;
}

int Display::get_seek_accuracy_delta() const {
  return seek_accuracy_delta_;
}

bool Display::get_toggle_seek_mode_requested() const {
  return toggle_seek_mode_requested_;
}

bool Display::get_auto_video_sync_requested() const {
  return auto_video_sync_requested_;
}

int Display::get_tone_mapping_delta() const {
  return tone_mapping_delta_;
}

int Display::get_tone_exposure_delta() const {
  return tone_exposure_delta_;
}

bool Display::get_bit_depth_toggle_requested() const {
  return bit_depth_toggle_requested_;
}

bool Display::get_dither_toggle_requested() const {
  return dither_toggle_requested_;
}

float Display::get_playback_speed_factor() const {
  return playback_speed_factor_;
}

bool Display::get_tick_playback() const {
  return tick_playback_;
}

bool Display::get_possibly_tick_playback() const {
  return possibly_tick_playback_;
}

bool Display::get_show_fps() const {
  return show_fps_ || fps_pinned_;
}

bool Display::get_toggle_scope_window_requested(const ScopeWindow::Type type) const {
  return toggle_scope_window_requested_[ScopeWindow::index(type)];
}

PendingCropRequest Display::get_and_clear_pending_crop_request() {
  const PendingCropRequest request = pending_crop_request_;
  pending_crop_request_ = PendingCropRequest{};
  return request;
}

PendingCropCopy Display::get_and_clear_pending_crop_copy() {
  const PendingCropCopy pending = pending_crop_copy_;
  pending_crop_copy_ = PendingCropCopy{};
  return pending;
}

PendingCropClear Display::get_and_clear_pending_crop_clear() {
  const PendingCropClear pending = pending_crop_clear_;
  pending_crop_clear_ = PendingCropClear{};
  return pending;
}

void Display::set_num_right_videos(const size_t num_right_videos) {
  num_right_videos_ = num_right_videos;
}

size_t Display::get_num_right_videos() const {
  return num_right_videos_;
}

size_t Display::get_active_right_index() const {
  return active_right_index_;
}

void Display::set_active_right_index(const size_t index) {
  active_right_index_ = std::min(index, num_right_videos_ > 0 ? num_right_videos_ - 1 : 0UL);
}

// ---- "Restart now" (docs/restart-settings-plan.md) ----

void Display::set_session_setting_values(const std::map<std::string, std::string>& values) {
  session_restart_values_.clear();
  for (const SettingDescriptor& d : settings_descriptors()) {
    if (!is_restart_setting(d.id)) {
      continue;
    }
    if (is_launch_only_setting(d.id)) {
      // Compared with what is saved now: they only apply at a real launch.
      session_restart_values_[d.id] = saved_setting_value(d);
      continue;
    }
    const auto it = values.find(d.key);
    if (it != values.end()) {
      session_restart_values_[d.id] = normalized_setting_text(d, it->second);
    }
  }
}

std::set<std::string> Display::pending_restart_keys() const {
  std::set<std::string> keys;
  for (const SettingId id : build_settings_snapshot().pending) {
    const SettingDescriptor* d = find_setting_descriptor(id);
    if (d != nullptr && !is_launch_only_setting(id)) {
      keys.insert(d->key);
    }
  }
  return keys;
}

void Display::request_restart() {
  restart_requested_ = true;
  quit_ = true;
  if (settings_dialog_ != nullptr) {
    settings_dialog_->close();
    settings_dialog_->close_popover();
  }
}

void Display::request_exact_seek_seconds(const double seconds) {
  if (!(duration_ > 0.0)) {
    return;
  }
  // The same request as a pasted timestamp: a seek from the start that lands on the exact frame.
  seek_relative_ = static_cast<float>(seconds / duration_);
  seek_from_start_ = true;
  seek_exact_requested_ = true;
  input_received_ = true;
}

Display::RestartView Display::capture_restart_view() const {
  RestartView view;
  view.valid = true;
  view.diff_mode = diff_mode_;
  view.diff_luma_only = diff_luma_only_;
  view.subtraction = subtraction_mode_;
  view.swap = swap_left_right_;
  view.show_hud = show_hud_;
  view.show_metadata = show_metadata_;
  view.show_left = show_left_;
  view.show_right = show_right_;
  view.zoom_level = global_zoom_level_;
  view.zoom_factor = global_zoom_factor_;
  view.move_x = move_offset_.x();
  view.move_y = move_offset_.y();
  view.center_x = global_center_.x();
  view.center_y = global_center_.y();
  view.mouse_x = mouse_x_;
  view.mouse_y = mouse_y_;
  view.speed_level = playback_speed_level_;
  view.speed_factor = playback_speed_factor_;
  view.playing = play_;
  view.mode = mode_;
  view.aspect_lock = aspect_lock_mode_;
  view.aspect_view = aspect_view_mode_;
  view.ui_scale = ui_scale_;
  view.ui_scale_auto = ui_scale_auto_;
  view.font = font_selection_;
  view.icon = app_icon_;
  view.bilinear = bilinear_texture_filtering_;
  view.fast_alignment = fast_input_alignment_;
  view.wheel_sensitivity = wheel_sensitivity_;
  view.fps_pinned = fps_pinned_;
  if (window_ != nullptr) {
    const Uint32 flags = SDL_GetWindowFlags(window_);
    view.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    view.fullscreen = is_fullscreen_ || (flags & SDL_WINDOW_FULLSCREEN) != 0;
    view.window_known = capture_window_placement(&view.window_w, &view.window_h, &view.window_x, &view.window_y, &view.display, &view.display_known);
  }
  return view;
}

void Display::apply_restart_view(const RestartView& view) {
  if (!view.valid) {
    return;
  }
  diff_mode_ = view.diff_mode;
  diff_luma_only_ = view.diff_luma_only;
  subtraction_mode_ = view.subtraction;
  swap_left_right_ = view.swap;
  show_hud_ = view.show_hud;
  show_metadata_ = view.show_metadata;
  show_left_ = view.show_left;
  show_right_ = view.show_right;
  global_zoom_level_ = view.zoom_level;
  global_zoom_factor_ = view.zoom_factor;
  move_offset_ = Vector2D(view.move_x, view.move_y);
  global_center_ = Vector2D(view.center_x, view.center_y);
  mouse_x_ = view.mouse_x;
  mouse_y_ = view.mouse_y;
  playback_speed_level_ = view.speed_level;
  playback_speed_factor_ = view.speed_factor;
  // Paused or playing is restored by VideoCompare once the restored frame is requested: the pipeline fills the first frames while playing.
  if (view.maximized && !view.fullscreen && window_ != nullptr) {
    SDL_MaximizeWindow(window_);
  }
  metadata_dirty_ = true;
  input_received_ = true;
}

// Test hook: see the members perf_restart_*. Runs on the main thread, once per loop.
void Display::maybe_perf_restart() {
  if (perf_restart_after_ms_ <= 0 || restart_requested_ || quit_) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (perf_restart_start_.time_since_epoch().count() == 0) {
    perf_restart_start_ = now;
    return;
  }
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - perf_restart_start_).count();
  const auto split = [](const std::string& text, const char separator) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= text.size()) {
      const size_t end = text.find(separator, start);
      parts.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
      if (end == std::string::npos) {
        break;
      }
      start = end + 1;
    }
    return parts;
  };
  if (restart_generation_ == 0 && !perf_restart_prep_done_ && !perf_restart_prep_.empty() && elapsed_ms >= perf_restart_after_ms_ / 2) {
    perf_restart_prep_done_ = true;
    for (const std::string& step : split(perf_restart_prep_, ';')) {
      const size_t eq = step.find('=');
      const std::string name = step.substr(0, eq);
      const std::string value = eq == std::string::npos ? std::string() : step.substr(eq + 1);
      if (name == "seek") {
        request_exact_seek_seconds(std::strtod(value.c_str(), nullptr));
      } else if (name == "right") {
        set_active_right_index(static_cast<size_t>(std::max(1L, std::strtol(value.c_str(), nullptr, 10)) - 1));
      } else if (name == "shift") {
        shift_right_frames_ += static_cast<int>(std::strtol(value.c_str(), nullptr, 10));
      } else if (name == "pause") {
        pause_playback();
      } else if (name == "mode") {
        set_display_mode(value == "vstack" ? Mode::VStack : (value == "hstack" ? Mode::HStack : Mode::Split));
      } else if (name == "subtraction") {
        subtraction_mode_ = true;
      } else if (name == "swap") {
        swap_left_right_ = !swap_left_right_;
      }
    }
    std::cout << "Restart test hook: prepared " << perf_restart_prep_ << std::endl;
    input_received_ = true;
    return;
  }
  if (elapsed_ms < perf_restart_after_ms_) {
    return;
  }
  if (restart_generation_ >= perf_restart_count_) {
    // After the last restart: quit when VIDEO_COMPARE_PERF_RESTART_QUIT is set, else keep running.
    if (perf_restart_quit_) {
      std::cout << "Restart test hook: quit after " << restart_generation_ << " restart(s)" << std::endl;
      quit_ = true;
    }
    perf_restart_after_ms_ = perf_restart_quit_ ? perf_restart_after_ms_ : 0;
    return;
  }
  // The changes of this restart, applied as the settings dialog applies a click (saved, marked as changed in this session).
  const std::vector<std::string> groups = split(perf_restart_changes_, '|');
  std::vector<SettingChange> changes;
  if (static_cast<size_t>(restart_generation_) < groups.size()) {
    for (const std::string& assignment : split(groups[static_cast<size_t>(restart_generation_)], ';')) {
      const size_t eq = assignment.find('=');
      if (eq == std::string::npos) {
        continue;
      }
      const std::string key = assignment.substr(0, eq);
      for (const SettingDescriptor& d : settings_descriptors()) {
        if (d.key == key && is_restart_setting(d.id)) {
          changes.push_back(SettingChange{d.id, d.key, assignment.substr(eq + 1), false});
        }
      }
    }
  }
  if (!changes.empty()) {
    apply_setting_changes(changes, false);
  }
  std::cout << "Restart test hook: restart " << (restart_generation_ + 1) << " with " << (changes.empty() ? std::string("no change") : groups[static_cast<size_t>(restart_generation_)]) << std::endl;
  request_restart();
}
