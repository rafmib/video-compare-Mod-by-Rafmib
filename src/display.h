#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include "app_icon.h"
#include "conversion_geometry.h"
#include "core_types.h"
#include "display_scale.h"
#include "explorer_menu.h"
#include "font_selection.h"
#include "hud_text_cache.h"
#include "row_workers.h"
#include "scope_window.h"
#include "help_panel.h"
#include "settings_dialog.h"
#include "settings_store.h"
#include "update_check.h"
#include "split_texture_upload_cache.h"
#include "string_utils.h"
#include "transport_button_art.h"
#include "video_filter_state.h"
extern "C" {
#include <libavutil/frame.h>
}

namespace MetadataProperties {
constexpr const char* RESOLUTION = "Resolution";
constexpr const char* SAMPLE_ASPECT_RATIO = "Sample Aspect Ratio";
constexpr const char* DISPLAY_ASPECT_RATIO = "Display Aspect Ratio";
constexpr const char* DURATION = "Duration";
constexpr const char* FRAME_RATE = "Frame Rate";
constexpr const char* FIELD_ORDER = "Field Order";
constexpr const char* CODEC = "Codec";
constexpr const char* HARDWARE_ACCELERATION = "Hardware Acceleration";
constexpr const char* PIXEL_FORMAT = "Pixel Format";
constexpr const char* COLOR_SPACE = "Color Space";
constexpr const char* COLOR_PRIMARIES = "Color Primaries";
constexpr const char* TRANSFER_CURVE = "Transfer Curve";
constexpr const char* COLOR_RANGE = "Color Range";
constexpr const char* MAX_CLL = "MaxCLL";
constexpr const char* MAX_FALL = "MaxFALL";
constexpr const char* CONTAINER = "Container";
constexpr const char* FILE_SIZE = "File Size";
constexpr const char* BIT_RATE = "Bit Rate";
constexpr const char* FILTERS = "Filters";

constexpr const char* const ALL[] = {RESOLUTION,      SAMPLE_ASPECT_RATIO, DISPLAY_ASPECT_RATIO, DURATION,  FRAME_RATE, FIELD_ORDER, CODEC,  HARDWARE_ACCELERATION, PIXEL_FORMAT, COLOR_SPACE,
                                     COLOR_PRIMARIES, TRANSFER_CURVE,      COLOR_RANGE,          MAX_CLL,   MAX_FALL,   CONTAINER,   FILE_SIZE, BIT_RATE, FILTERS};

constexpr size_t COUNT = sizeof(ALL) / sizeof(ALL[0]);

const size_t LONGEST = ConstexprStringUtils::longest_string_length<COUNT>(ALL);
}  // namespace MetadataProperties

struct VideoMetadata {
  std::map<std::string, std::string> properties;

  std::string get(const std::string& key, const std::string& default_value = "N/A") const {
    auto it = properties.find(key);
    return it != properties.end() ? it->second : default_value;
  }

  void set(const std::string& key, const std::string& value) { properties[key] = value; }
};

template <int Bpc>
struct BitDepthTraits;

struct SDL {
  explicit SDL(bool high_dpi_allowed);
  ~SDL();
};

class Vector2D {
 public:
  Vector2D(float px, float py) : x_(px), y_(py) {}

  float x() const { return x_; }
  float y() const { return y_; }

  Vector2D operator+(const Vector2D& v) const { return Vector2D(x_ + v.x_, y_ + v.y_); }

  Vector2D operator-(const Vector2D& v) const { return Vector2D(x_ - v.x_, y_ - v.y_); }

  Vector2D operator*(const Vector2D& v) const { return Vector2D(x_ * v.x_, y_ * v.y_); }

  Vector2D operator/(const Vector2D& v) const { return Vector2D(x_ / v.x_, y_ / v.y_); }

  Vector2D operator+(const float scalar) const { return Vector2D(x_ + scalar, y_ + scalar); }

  Vector2D operator-(const float scalar) const { return Vector2D(x_ - scalar, y_ - scalar); }

  Vector2D operator*(const float scalar) const { return Vector2D(x_ * scalar, y_ * scalar); }

  Vector2D operator/(const float scalar) const { return Vector2D(x_ / scalar, y_ / scalar); }

  friend std::ostream& operator<<(std::ostream& os, const Vector2D& v) { return os << "(" << v.x_ << ", " << v.y_ << ")"; }

 private:
  float x_, y_;
};

struct PendingCropRequest {
  SDL_Rect rect{0, 0, 0, 0};
  bool valid{false};
  bool clear_requested{false};
  bool apply_left{false};
  bool apply_right{false};
  size_t right_target_index{0};
  bool swap_left_right{false};
};

class Display {
 public:
  enum class Mode { Split, VStack, HStack };
  enum class Loop { Off, ForwardOnly, ReverseOnly, PingPong };
  enum class AspectLockMode { Off, Window, Content };
  enum class AspectViewMode { Stretch, Original, Dynamic, Preset16x9, Preset4x3, Preset1x1, Count };
  enum class DiffMode { LegacyAbs, AbsLinear, AbsSqrt, SignedDiverging };
  enum class TransportCommand { PlayPause, Play, PlayBackward, Pause, PreviousFrame, SeekBackward10, SeekBackward1, SeekForward1, SeekForward10, NextFrame, CycleLoop, AutoVideoSync, NextRightVideo, Settings };
  enum class TransportButtonIcon { SkipBackward, StepBackward, Pause, Play, StepForward, SkipForward, FrameBackward, FrameForward, Loop, AutoSync, Settings };
  enum class AutoSyncUiState { Idle, Searching, Applied, NoMatch };
  // Height of the transport panel at the bottom of the window at UI density 1 (window pixels); the video content
  // area is the window minus this panel while the HUD is shown.
  static constexpr int TRANSPORT_PANEL_BASE_HEIGHT = 92;
  enum class TransportChipCommand {
    None,
    ToggleSeekMode,
    CycleSeekAccuracy,
    CycleToneMapping,
    CycleToneExposure,
    ToggleBitDepth,
    ToggleDither,
    CycleLoop,
    OpenUpdate  // the "Update available" chip: opens the About tab
  };

  std::string mode_to_string(const Mode& mode) const {
    switch (mode) {
      case Mode::Split:
        return "split";
      case Mode::VStack:
        return "vstack";
      case Mode::HStack:
        return "hstack";
      default:
        return "unknown";
    }
  }

  std::string aspect_lock_mode_to_string(const AspectLockMode& mode) const {
    switch (mode) {
      case AspectLockMode::Off:
        return "off";
      case AspectLockMode::Window:
        return "window";
      case AspectLockMode::Content:
        return "content";
      default:
        return "unknown";
    }
  }

  std::string aspect_view_mode_to_string(const AspectViewMode& mode) const {
    switch (mode) {
      case AspectViewMode::Stretch:
        return "stretch";
      case AspectViewMode::Original:
        return "original";
      case AspectViewMode::Dynamic:
        return "dynamic";
      case AspectViewMode::Preset16x9:
        return "16:9";
      case AspectViewMode::Preset4x3:
        return "4:3";
      case AspectViewMode::Preset1x1:
        return "1:1";
      case AspectViewMode::Count:
      default:
        return "unknown";
    }
  }

 private:
  int display_number_;  // the display the window opens on: resolved in the constructor (-n, or the display under the mouse cursor)
  bool display_chosen_by_cursor_{false};  // no -n was given: display_number_ is the display that held the mouse cursor
  Mode mode_;
  const bool fit_window_to_usable_bounds_;
  const bool high_dpi_allowed_;
  float ui_scale_;  // the effective multiplier: while ui_scale_auto_ it is the DPI scale of the display the window is on
  bool ui_scale_auto_;
  FontSelection font_selection_;
  AspectLockMode aspect_lock_mode_;
  AspectViewMode aspect_view_mode_;
  bool use_10_bpc_;
  bool fast_input_alignment_;
  bool bilinear_texture_filtering_;
  const ConversionFit conversion_fit_;
  int video_width_;
  int video_height_;
  const double timeline_start_;
  const double duration_;

  // SDL renderer drawable dimensions in physical pixels.
  // Can differ from window_width_/window_height_ on high-DPI displays.
  int drawable_width_;
  int drawable_height_;
  // Full SDL window dimensions (container area, including any letterbox/pillarbox margins).
  int window_width_;
  int window_height_;
  // Video content viewport inside the window in *window coordinates*.
  // In regular windowed mode this normally matches the full window.
  // In fullscreen-like states this can be centered and smaller than the full
  // window to preserve content aspect ratio without stretching.
  SDL_Rect content_window_{0, 0, 0, 0};

  // Scale from window coordinates to drawable pixel coordinates.
  float drawable_to_window_width_factor_;
  float drawable_to_window_height_factor_;
  // Scale from content-window coordinates to video-layout coordinates.
  // (layout is split/vstack/hstack space, not per-side source coordinates)
  float video_to_window_width_factor_;
  float video_to_window_height_factor_;
  // UI text scale derived from drawable/window density.
  float font_scale_;
  // Stored window aspect ratio used by AspectLockMode::Window.
  float window_aspect_ratio_{1.0F};
  // Last known effective DAR of the currently displayed reference (original left-input) frame.
  // Updated from possibly_refresh() even when AspectViewMode::Dynamic is inactive.
  bool has_reference_display_aspect_{false};
  AVRational reference_display_aspect_{1, 1};
  // Key of the reference frame whose DAR was last read: the per-refresh Dynamic DAR check only reads frame metadata
  // when the reference frame (or Swap) changes.
  std::string reference_display_aspect_frame_key_;
  // Last displayed visual-left/right pre-canvas (content) size. Visual order
  // follows Swap; ref_dar stays the original left-input (seek master).
  std::pair<int, int> visual_left_pre_canvas_size_{0, 0};
  std::pair<int, int> visual_right_pre_canvas_size_{0, 0};

  // Last size we programmatically forced (used to avoid resize feedback loops).
  std::array<int, 2> last_forced_window_size_{{-1, -1}};
  // Initial window size captured at startup (restore with Ctrl+W).
  std::array<int, 2> startup_window_size_{{-1, -1}};
  // User-saved window size snapshot (save: Ctrl+Shift+W, restore: Shift+W).
  std::array<int, 2> saved_window_size_{{-1, -1}};
  bool remember_window_size_{false};
  // Windowed size and position to restore when exiting fullscreen (and to save at quit when the program is closed in fullscreen).
  std::array<int, 2> windowed_size_before_fullscreen_{{-1, -1}};
  std::array<int, 2> windowed_position_before_fullscreen_{{0, 0}};
  bool windowed_position_before_fullscreen_known_{false};
  // Preferences changed with the keys, chips and transport bar are saved to the settings file (see save_runtime_preference).
  bool remember_preferences_{false};
  bool preferences_save_pending_{false};  // the store holds a change that is not written yet (a held key changes it many times a second)
  std::chrono::steady_clock::time_point preferences_save_due_;

  bool show_metadata_{false};
  bool quit_{false};
  bool play_{true};
  Loop buffer_play_loop_mode_{Loop::Off};
  bool buffer_play_forward_{true};
  bool swap_left_right_{false};
  bool zoom_left_{false};
  bool zoom_right_{false};
  bool show_left_{true};
  bool show_right_{true};
  bool show_hud_{true};
  bool start_in_fullscreen_{false};
  bool is_fullscreen_{false};
  bool subtraction_mode_{false};
  bool pending_verbose_print_{false};
  float seek_relative_{0.0F};
  int frame_buffer_offset_delta_{0};
  int frame_navigation_delta_{0};
  bool frame_step_forward_requested_{false};
  int keyframe_navigation_delta_{0};
  int shift_right_frames_{0};
  bool seek_from_start_{false};
  bool seek_exact_requested_{false};
  bool has_deferred_seek_request_{false};
  float deferred_seek_relative_{0.0F};
  bool deferred_seek_from_start_{false};
  bool deferred_seek_exact_requested_{false};
  int deferred_frame_navigation_delta_{0};
  int deferred_shift_right_frames_{0};
  bool save_image_frames_{false};
  bool print_mouse_position_and_color_{false};
  bool print_image_similarity_metrics_{false};
  bool metrics_padding_warned_{false};
  bool mouse_is_inside_window_{false};
  float playback_speed_level_{0.0F};
  float playback_speed_factor_{1.0F};
  bool tick_playback_{false};
  bool possibly_tick_playback_{false};
  bool show_fps_{false};
  bool fps_pinned_{false};  // frame and UI rates kept on screen (--show-rates, or the settings dialog)
  int seek_accuracy_delta_{0};
  bool toggle_seek_mode_requested_{false};
  bool auto_video_sync_requested_{false};
  bool resume_after_auto_sync_{false};
  // Auto sync button feedback: Searching from the request until the result is known, then Applied/NoMatch until the
  // deadline (SDL_GetTicks ms), then back to Idle. Only touched from the main thread.
  AutoSyncUiState auto_sync_ui_state_{AutoSyncUiState::Idle};
  // Icon geometry of the Loop and Auto sync buttons, rebuilt only when their state, box or colour changes.
  transport_button_art::IconGeometryCache transport_loop_icon_cache_;
  transport_button_art::IconGeometryCache transport_sync_icon_cache_;
  // The same static icon states rendered once into textures (one SDL_RenderCopy per refresh); released on scale, font
  // and renderer changes and before the renderer is destroyed.
  transport_button_art::IconTextureCache transport_loop_icon_texture_;
  transport_button_art::IconTextureCache transport_sync_icon_texture_;
  bool transport_icon_textures_ready_{false};  // false after a release: rebuilt at the start of the next refresh
  Uint32 auto_sync_ui_expires_ms_{0};
  double auto_sync_ui_offset_seconds_{0.0};
  // Reserved label widths of the Loop and Auto sync buttons (kept stable so the other buttons do not shift).
  mutable TTF_Font* transport_label_width_font_{nullptr};
  mutable int transport_loop_label_width_{0};
  int tone_mapping_delta_{0};
  int tone_exposure_delta_{0};  // in 0.5 EV steps
  bool bit_depth_toggle_requested_{false};
  bool dither_toggle_requested_{false};
  bool disable_video_texture_upload_cache_{false};
  bool disable_text_texture_cache_{false};
  int perf_auto_right_switch_interval_ms_{0};
  std::chrono::steady_clock::time_point last_perf_auto_right_switch_time_{};
  int perf_auto_video_sync_after_ms_{0};
  bool perf_auto_video_sync_requested_{false};
  std::chrono::steady_clock::time_point first_perf_auto_video_sync_time_{};

  struct TransportStatus {
    std::string seek_mode{"RESPONSIVE"};
    std::string seek_accuracy{"KEYFRAME"};
    std::string tone_mapping{"SDR Mobius"};
    std::string tone_exposure;  // empty when the Expo chip is hidden (Raw HDR)
    std::string bit_depth{"8 bits"};
    std::string dither;
    std::string right_offset{"R offset +0fr +0.000s"};
    std::string loop_mode{"Loop OFF"};
  };
  TransportStatus transport_status_;
  bool transport_timeline_dragging_{false};
  bool transport_timeline_hovered_{false};
  bool transport_seek_preview_active_{false};
  float transport_pending_seek_fraction_{0.0F};
  bool transport_button_pressed_{false};
  TransportCommand transport_pressed_command_{TransportCommand::PlayPause};

  struct TransportButton {
    TransportCommand command;
    SDL_Rect rect{0, 0, 0, 0};
    TransportButtonIcon icon{TransportButtonIcon::Play};
    std::string label;
    bool enabled{true};
    std::string tooltip;
    bool highlighted{false};
  };

  struct TransportChip {
    TransportChipCommand command{TransportChipCommand::None};
    SDL_Rect rect{0, 0, 0, 0};
    std::string label;
    bool enabled{true};
    std::string tooltip;
    bool highlighted{false};
    bool fixed_width{false};  // drawn with the fixed-width font (digits that change, such as frame rates and offsets)
  };
  std::vector<TransportChip> transport_chips_;

  // Subtraction mode settings
  DiffMode diff_mode_{DiffMode::AbsLinear};
  bool diff_luma_only_{false};

  // Scope windows toggle requests
  std::array<bool, ScopeWindow::kNumScopes> toggle_scope_window_requested_{{false, false, false}};

  // Rectangle selection state
  enum class SelectionState { None, Started, Completed };
  enum class CropTargetSide { Undefined, Left, Right, Both };
  SelectionState selection_state_{SelectionState::None};
  Vector2D selection_start_{0.0F, 0.0F};
  Vector2D selection_end_{0.0F, 0.0F};
  bool selection_wrap_{false};
  bool save_selected_area_{false};
  bool crop_mode_{false};
  CropTargetSide crop_target_side_{CropTargetSide::Undefined};
  PendingCropRequest pending_crop_request_;
  PendingCropCopy pending_crop_copy_;
  PendingCropClear pending_crop_clear_;

  bool input_received_{true};
  int64_t previous_left_frame_pts_;
  int64_t previous_right_frame_pts_;
  std::string previous_left_frame_key_;
  std::string previous_right_frame_key_;
  bool timer_based_update_performed_;

  float global_zoom_level_{0.0F};
  float global_zoom_factor_{1.0F};
  Vector2D move_offset_{0.0F, 0.0F};
  Vector2D global_center_{0.5F, 0.5F};

  SDL sdl_;
  // Fixed-width fonts (Source Code Pro, or the custom file): time, rates, HUD corner boxes, the V and H overlays.
  TTF_Font* small_font_{nullptr};
  TTF_Font* big_font_{nullptr};
  TTF_Font* transport_font_{nullptr};
  // Interface fonts (the chosen font; the same file as the fixed-width ones for a custom file): transport labels, chips,
  // tooltips, notifications.
  TTF_Font* ui_transport_font_{nullptr};
  TTF_Font* ui_big_font_{nullptr};
  SDL_Cursor* normal_mode_cursor_;
  SDL_Cursor* pan_mode_cursor_;
  SDL_Cursor* selection_mode_cursor_;
  uint8_t* diff_buffer_{nullptr};
  uint32_t* left_buffer_{nullptr};
  uint32_t* right_buffer_{nullptr};
  std::array<uint8_t*, 3> diff_planes_;
  std::array<uint32_t*, 3> left_planes_;
  std::array<uint32_t*, 3> right_planes_;
  std::array<size_t, 3> diff_pitches_;

  struct SideUIState {
    SDL_Texture* text_texture{nullptr};
    int text_width{0};
    int text_height{0};
    std::string file_stem;
  };
  std::array<SideUIState, 2> side_ui_;

  int border_extension_;
  int double_border_extension_;
  int line1_y_;
  int line2_y_;
  int middle_y_;
  int max_text_width_;

  std::string pending_message_;
  bool pending_message_fixed_width_{false};  // the message holds rates: drawn with the fixed-width font
  std::chrono::milliseconds message_shown_at_;
  SDL_Texture* message_texture_{nullptr};
  int message_width_;
  int message_height_;

  SDL_Window* window_;
  SDL_Renderer* renderer_;
  SDL_Texture* video_texture_linear_{nullptr};
  SDL_Texture* video_texture_nn_{nullptr};
  SDL_Texture* cached_split_texture_{nullptr};
  SplitTextureUploadCache split_texture_upload_cache_;
  std::vector<SDL_Rect> progress_bright_rects_;
  std::vector<SDL_Rect> progress_dark_rects_;
  bool batch_progress_dots_{false};

  enum class HudLabel : size_t { LeftPosition, RightPosition, SeekTarget, ZoomFactor, PlaybackSpeed, BufferCount, Count };
  std::array<HudTextCache, static_cast<size_t>(HudLabel::Count)> hud_text_caches_;

  struct VideoTextureUploadState {
    bool valid{false};
    Mode mode{Mode::Split};
    std::string left_key;
    std::string right_key;
    int split_x{0};
    bool left_region_uploaded{false};
    bool right_region_uploaded{false};
  };
  VideoTextureUploadState video_texture_upload_state_;

  struct CachedTextTexture {
    SDL_Texture* texture{nullptr};
    int width{0};
    int height{0};
    uint64_t last_used_generation{0};
    size_t approx_bytes{0};
  };
  std::map<std::string, CachedTextTexture> text_texture_cache_;
  uint64_t text_texture_cache_generation_{0};
  size_t text_texture_cache_bytes_{0};
  std::vector<SDL_Texture*> temporary_text_textures_;

  // Settings dialog (opened by the gear button or Ctrl+,). Created on first use.
  std::unique_ptr<SettingsDialog> settings_dialog_;
  // Help panel (the H key), created on first use. Modal like the settings dialog.
  std::unique_ptr<HelpPanel> help_panel_;
  std::shared_ptr<SettingsStore> settings_store_;
  SettingsSnapshot external_settings_snapshot_;  // values owned by VideoCompare, given once per loop
  std::vector<SettingChange> pending_setting_changes_;
  // Built-in updater (installed or portable copies on Windows only; the check runs in a background thread, the install in video-compare-update.exe).
  std::unique_ptr<UpdateChecker> update_checker_;
  unsigned update_seen_generation_{0};
  void init_updater();
  void poll_update_status();
  void fill_update_snapshot(SettingsSnapshot* snapshot) const;
  void start_update_check_now();
  void install_update();
  AppIcon app_icon_{AppIcon::Split};
  // The Explorer menu status (registry reads), refreshed at most every two seconds while the Windows integration tab is shown.
  mutable ExplorerStatus explorer_status_cache_;
  mutable Uint32 explorer_status_ticks_{0};
  mutable bool explorer_status_valid_{false};
  ExplorerRegistration explorer_registration() const;
  const ExplorerStatus& current_explorer_status() const;
  void register_explorer_menu();
  void unregister_explorer_menu();
  void update_explorer_icon();
  void apply_explorer_list_changes(std::vector<SettingChange>& changes);
  SettingsDialog& ensure_settings_dialog();
  SettingsSnapshot build_settings_snapshot() const;
  bool handle_settings_dialog_event(const SDL_Event& event);
  bool handle_help_panel_event(const SDL_Event& event);
  void toggle_help_panel();
  void apply_settings_dialog_changes();
  void apply_setting_changes(std::vector<SettingChange>& changes, bool reset_all);
  bool handle_settings_action(SettingId id);
  bool apply_interface_font_change(SettingChange& change);
  std::string saved_setting_value(const SettingDescriptor& descriptor) const;
  // A settings file text in the spelling the dialog compares (on/off for switches, lower case, steppers formatted); the default when empty.
  static std::string normalized_setting_text(const SettingDescriptor& descriptor, std::string text);
  std::vector<std::string> about_lines() const;
  void toggle_settings_dialog();  // Ctrl+, : the full dialog (closes the quick settings popover first)
  void toggle_quick_settings();   // the gear button: the popover above it, or the full dialog when the window is too small for it
  void open_settings_dialog(SettingsTab tab, bool keep_tab);
  bool settings_gear_rect(SDL_Rect* rect) const;  // the gear button in drawable pixels; false when the transport bar or the button is hidden

  SDL_Event event_;
  int mouse_x_{0};
  int mouse_y_{0};
  float wheel_sensitivity_;

  int saved_image_number_{1};
  int saved_selected_image_number_{1};

  std::vector<SDL_Texture*> metadata_textures_;
  int metadata_total_height_{0};
  int metadata_y_offset_{0};
  VideoMetadata left_metadata_;
  VideoMetadata right_metadata_;
  bool last_swap_left_right_state_{false};
  bool metadata_dirty_{true};
  Side displayed_left_side_{LEFT};
  double left_frame_rate_{0.0};
  double right_frame_rate_{0.0};
  Side displayed_right_side_{RIGHT};
  size_t num_right_videos_{1};
  size_t active_right_index_{0};
  std::string left_file_name_;
  std::string right_file_name_;
  std::string last_window_title_;

  // Thread pool for parallel processing
  RowWorkers row_workers_;

  void print_verbose_info();

  void clear_hud_text_caches();
  const HudTextCache& cached_hud_text(HudLabel label, const std::string& text, SDL_Color color);
  void rebuild_fonts();
  void rebuild_font_dependent_ui();
  void warn_if_labels_not_drawable();
  void release_transport_icon_textures();
  void update_hud_text_layout();
  void rebuild_side_ui_textures();
  void clamp_overlay_offsets();
  bool detect_fullscreen_like_state() const;
  void query_render_output_size(int& drawable_w, int& drawable_h) const;
  float compute_ui_density_scale() const;
  float window_dpi_scale() const;
  float compute_auto_ui_scale() const;
  float compute_content_aspect_ratio() const;
  float compute_active_content_aspect_ratio() const;
  float compute_aspect_lock_content_aspect_ratio() const;
  int compute_window_height_for_content_width(int content_width, float content_aspect_ratio) const;
  int compute_window_width_for_content_height(int window_height, float content_aspect_ratio) const;
  float compute_window_content_aspect_ratio(int window_width, int window_height) const;
  Vector2D video_layout_size() const;
  std::array<int, 2> compute_mode_switch_target_window_size() const;
  void update_content_window_layout();
  void apply_window_size_and_relayout(int target_w, int target_h, bool force_layout_refresh);
  void fit_window_to_current_video_view();
  void set_fullscreen(bool fullscreen);
  void resize_window_for_mode_switch();
  void handle_window_resize(bool reset_forced_size_guard = false, bool force_layout_refresh = false);
  void recreate_video_textures_for_current_mode();
  bool is_transport_visible() const;
  int transport_panel_height_window() const;
  SDL_Rect transport_panel_rect_drawable() const;
  SDL_Rect transport_timeline_rect_drawable() const;
  SDL_Rect transport_timeline_hit_rect_drawable() const;
  int transport_content_bottom_drawable() const;
  bool window_point_in_drawable_rect(int window_x, int window_y, const SDL_Rect& rect) const;
  float transport_seek_fraction_from_window_x(int window_x) const;
  void layout_transport_buttons(std::vector<TransportButton>& buttons) const;
  void layout_transport_chips(std::vector<TransportChip>& chips, int status_y, int status_right, int& status_x) const;
  SDL_Texture* get_cached_text_texture(TTF_Font* font, const std::string& text, const SDL_Color& color, bool wrapped, Uint32 wrap_width, int& width, int& height);
  void maybe_auto_switch_right_video();
  void maybe_perf_restart();
  // The window as it is now: size in the units of --window-size, client-area position and display bounds (see
  // remember_window_size_for_next_start). False when there is nothing usable (a window that started in fullscreen and never was windowed).
  bool capture_window_placement(int* width, int* height, int* x, int* y, window_position_setting::Rect* display, bool* display_known) const;
  // Restart settings: the value of this session (from main.cpp), and the ones the user changed in the dialog (they show the saved value).
  std::map<SettingId, std::string> session_restart_values_;
  std::set<SettingId> restart_touched_;
  bool restart_requested_{false};
  int restart_generation_{0};
  // Test hook: restart VIDEO_COMPARE_PERF_RESTART_AFTER_MS after the first frame, up to VIDEO_COMPARE_PERF_RESTART_COUNT times, applying
  // the n-th '|'-separated group of VIDEO_COMPARE_PERF_RESTART_CHANGES ("key=value;key=value") as dialog changes; the first session first
  // runs VIDEO_COMPARE_PERF_RESTART_PREP ("seek=12.5;right=2;shift=3;pause;mode=vstack;subtraction;swap") halfway.
  int perf_restart_after_ms_{0};
  int perf_restart_count_{0};
  std::string perf_restart_changes_;
  std::string perf_restart_prep_;
  bool perf_restart_prep_done_{false};
  bool perf_restart_quit_{false};  // VIDEO_COMPARE_PERF_RESTART_QUIT: quit once the last restart had its delay
  std::chrono::steady_clock::time_point perf_restart_start_{};
  void maybe_auto_request_video_sync();
  bool auto_sync_ui_needs_redraw();
  std::string auto_sync_ui_label() const;
  void update_transport_label_widths() const;
  // The status row mixes interface-font chips with fixed-width time text: they share one baseline and one block height.
  int transport_text_block_height() const;
  int transport_text_baseline_shift(TTF_Font* font) const;
  void record_active_right_video_switch() const;
  void clear_temporary_text_textures();
  void clear_text_texture_cache();
  void trim_text_texture_cache();
  void render_transport_text(TTF_Font* font, const std::string& text, int x, int y, const SDL_Color& color, bool right_aligned = false, int max_width = -1);
  void render_transport_bar(float left_position, float right_position);
  struct TransportArtState {
    transport_button_art::LoopIconKind loop_kind;
    transport_button_art::SyncIconKind sync_kind;
    transport_button_art::ButtonStyle style;
  };
  TransportArtState transport_art_state(const TransportButton& button) const;
  void warm_transport_icon_textures();
  void draw_transport_labeled_button(const TransportButton& button, int press_offset, float scale);
  bool handle_transport_command(TransportCommand command);
  bool handle_transport_chip_command(TransportChipCommand command, int direction = 1);
  bool handle_transport_chip_right_click(int window_x, int window_y);
  bool handle_transport_mouse_down(int window_x, int window_y);
  bool is_mouse_in_transport_panel() const;

  void convert_to_packed_10_bpc(std::array<uint8_t*, 3> in_planes, std::array<size_t, 3> in_pitches, std::array<uint32_t*, 3> out_planes, std::array<size_t, 3> out_pitches, const SDL_Rect& roi, const bool input_is_packed_10 = false);

  void update_difference(std::array<uint8_t*, 3> planes_left, std::array<size_t, 3> pitches_left, std::array<uint8_t*, 3> planes_right, std::array<size_t, 3> pitches_right, int split_x);

  template <int Bpc>
  float calculate_frame_p99(const typename BitDepthTraits<Bpc>::P* plane_left, const typename BitDepthTraits<Bpc>::P* plane_right, const size_t pitch_left, const size_t pitch_right, const int width_right) const;

  template <int Bpc>
  void process_difference_planes(const typename BitDepthTraits<Bpc>::P* plane_left0,
                                 const typename BitDepthTraits<Bpc>::P* plane_right0,
                                 typename BitDepthTraits<Bpc>::P* plane_difference0,
                                 const size_t pitch_left,
                                 const size_t pitch_right,
                                 const size_t pitch_difference,
                                 const int width_right,
                                 const float diff_max) const;

  void save_image_frames(const AVFrame* left_frame, const AVFrame* right_frame);

  inline int static round(const float value) { return static_cast<int>(std::round(value)); }

  SDL_FRect video_rect_to_drawable_transform(const SDL_FRect& rect) const {
    const float width_scale = drawable_to_window_width_factor_ / video_to_window_width_factor_;
    const float height_scale = drawable_to_window_height_factor_ / video_to_window_height_factor_;
    const float x_offset = static_cast<float>(content_window_.x) * drawable_to_window_width_factor_;
    const float y_offset = static_cast<float>(content_window_.y) * drawable_to_window_height_factor_;

    return {x_offset + rect.x * width_scale, y_offset + rect.y * height_scale, rect.w * width_scale, rect.h * height_scale};
  }

  void render_text(int x, int y, SDL_Texture* texture, int texture_width, int texture_height, int border_extension, bool left_adjust);

  void render_progress_dots(const float position, const float progress, const bool is_top);

  SDL_Surface* render_text_with_fallback(const std::string& text);

  SDL_Texture* get_video_texture() const;
  void invalidate_video_texture_upload_state();
  void update_texture(const SDL_Rect* rect, const void* pixels, int pitch, const std::string& message);

  int round_and_clamp(const float value);

  const std::array<int, 3> get_rgb_pixel(uint8_t* rgb_plane, const size_t pitch, const int x, const int y);
  const std::array<int, 3> convert_rgb_to_yuv(const std::array<int, 3> rgb, const AVPixelFormat rgb_format, const AVColorSpace color_space, const AVColorRange color_range);

  std::string format_pixel(const std::array<int, 3>& rgb);
  std::string get_and_format_rgb_yuv_pixel(uint8_t* rgb_plane, const size_t pitch, const AVFrame* frame, const int x, const int y);

  float* rgb_to_grayscale(const uint8_t* plane, const size_t pitch, const int width, const int height);

  float compute_ssim_block(const float* left_plane, const float* right_plane, const int width, const int x_offset, const int y_offset, const int block_size);
  std::string compute_ssim(const float* left_plane, const float* right_plane, const int width, const int height);

  std::string compute_psnr(const float* left_plane, const float* right_plane, const int width, const int height);

  void render_content_light_osd(const AVFrame* left_frame, const AVFrame* right_frame);
  void render_metadata_overlay();
  void refresh_display_side_mapping();
  void build_metadata_textures(const VideoMetadata& left, const VideoMetadata& right);
  void update_window_title_with_current_roi();
  void ensure_metadata_textures_current();

  SDL_Rect get_left_selection_rect() const;
  Vector2D wrap_to_left_frame(const Vector2D& video_position) const;
  void refresh_selection_end_from_mouse();
  void on_view_transform_changed();
  void draw_selection_rect();
  void possibly_save_selected_area(const AVFrame* left_frame, const AVFrame* right_frame);
  void possibly_apply_crop();
  void commit_crop_selection_for_copy();
  void save_selected_area(const AVFrame* left_frame, const AVFrame* right_frame, const SDL_Rect& selection_rect);

  float compute_zoom_factor(const float zoom_level) const;
  Vector2D compute_relative_move_offset(const Vector2D& zoom_point, const float zoom_factor) const;
  void update_zoom_factor_and_move_offset(const float zoom_factor);
  void update_zoom_factor(const float zoom_factor);
  void update_move_offset(const Vector2D& move_offset);

  struct ZoomRect {
    Vector2D start;
    Vector2D end;
    Vector2D size;
    float zoom_factor;
  };
  ZoomRect compute_zoom_rect() const;
  Vector2D window_to_video_position(const int window_x_position, const int window_y_position, const ZoomRect& zoom_rect, const bool floor_result = true) const;
  SDL_FRect video_to_zoom_space(const SDL_Rect& video_rect, const ZoomRect& zoom_rect) const;

  void update_playback_speed(const float playback_speed_level_delta);

 public:
  Display(const int requested_display_number,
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
          const std::string& right_file_name);
  ~Display();

  // Sets the window icon (and the taskbar button icon of the running window).
  void set_app_icon(const AppIcon icon);

  // Settings dialog. Every setter applies the value at once (the same code as the matching shortcut).
  void set_display_mode(const Mode mode);
  void set_bilinear_texture_filtering(const bool enabled);
  void set_fast_input_alignment(const bool enabled);
  void set_aspect_lock_mode(const AspectLockMode mode);
  void set_ui_scale(const float ui_scale);  // a fixed value: leaves automatic mode
  void set_ui_scale_auto();                 // follow the DPI scale of the display the window is on
  bool ui_scale_is_auto() const { return ui_scale_auto_; }
  float ui_scale() const { return ui_scale_; }
  int display_number() const { return display_number_; }
  // Applies a new interface font at once (fonts, text caches and the layout are rebuilt like for set_ui_scale). Returns false and
  // keeps the current font, after a notification, when the font cannot be opened.
  bool set_font_selection(const FontSelection& selection);
  void set_wheel_sensitivity(const float wheel_sensitivity);
  void set_fps_pinned(const bool pinned);
  // The settings file the dialog saves to (kept even when the run used --no-settings-file).
  void set_settings_store(std::shared_ptr<SettingsStore> store);
  // "Last size" at start: the window size is saved when the program quits, if the saved choice is Last and this run allows it.
  void set_remember_window_size(const bool remember) { remember_window_size_ = remember; }
  // Saves the size (in the units of --window-size) and the position of the main window as the last window size and position in the
  // settings file. Nothing is written when the choice is not Last, the window is maximised or minimised (the previous values stay), or
  // nothing changed. A window closed in fullscreen saves the windowed size and position it had before.
  void remember_window_size_for_next_start();
  // Runtime preferences: a setting the user changed with a key, a chip or the transport bar (not in the settings dialog, which saves by
  // itself) is written to the settings file once the value has been steady for a moment. Off with --no-settings-file.
  void set_remember_preferences(const bool remember) { remember_preferences_ = remember; }
  // Records the new value of a setting that is_runtime_persisted_setting() lists; value is in the spelling of the settings file. Nothing
  // happens when the value is already the saved one. The file is written by flush_pending_preferences().
  void save_runtime_preference(SettingId id, const std::string& value);
  // Writes a recorded preference change when it is due (or at once with force), before quitting for example.
  void flush_pending_preferences(bool force);
  // Values of the settings owned by VideoCompare (tone, dither, seek, auto-loop), refreshed once per loop for the dialog to show.
  void set_settings_snapshot(const SettingsSnapshot& snapshot);
  // Changes made in the dialog to settings owned by VideoCompare; moved out and cleared.
  std::vector<SettingChange> take_pending_setting_changes();
  bool is_settings_dialog_open() const;
  bool is_quick_settings_open() const;

  // Reinitialize size-dependent rendering resources while preserving the SDL window.
  void reinitialize_video_dimensions(unsigned width, unsigned height);

  // Copy frame to display
  // False when the frame was converted for another canvas size or bit depth than the current one. Reading it would run past its buffer: a
  // right video that is not shown keeps such a frame after a crop of another video changes the canvas, until it is selected and decoded again.
  bool frame_matches_canvas(const AVFrame* frame) const;

  // Returns false when nothing was drawn (no change, or a frame that does not match the canvas).
  bool possibly_refresh(const AVFrame* left_frame, const AVFrame* right_frame);

  // Set a pending message to be displayed
  // fixed_width: draw the notification with the fixed-width font (messages that hold rates), otherwise with the interface font.
  void set_pending_message(const std::string& message, bool fixed_width = false);
  void clear_pending_message();

  // Notify the user with a message
  void notify_user(const std::string& message);
  void update_transport_status(const std::string& seek_mode, const std::string& seek_accuracy, const std::string& tone_mapping, const std::string& tone_exposure, const std::string& bit_depth, const std::string& dither, const std::string& right_offset);
  void clear_transport_seek_preview();
  bool set_use_10_bpc(bool use_10_bpc);

  // Bring focus back to the main window (avoid scope windows stealing keyboard focus)
  void focus_main_window();

  // Input model:
  // - The main loop centrally pumps SDL events (single SDL_PollEvent loop).
  // - The main loop calls begin_input_frame(), then dispatches each event via handle_event().
  void begin_input_frame();
  // True when the events handled this frame requested a seek (relative/absolute seek, Shift+A, right time shift).
  bool has_pending_seek_request() const;
  // Moves the pending seek request out of this frame so the next begin_input_frame() restores it instead of
  // dropping it (used when a seek arrives while a cancellable decode-ahead seek is running).
  void defer_seek_request();
  // Forgets the seek request of this frame once the main loop has read it.
  void clear_seek_request();
  void handle_event(const SDL_Event& event);

  // Mark that *some* input/event occurred this frame (even if consumed by a scope window),
  // so the display refresh logic can behave the same as when Display used to poll events itself.
  void mark_input_received();

  bool get_quit() const;
  bool get_play() const;
  void pause_playback();
  // Auto video sync started by the program, not by the button: playback resumes after the search if it was running.
  void request_automatic_video_sync();
  // Returns true when playback was resumed. Does nothing if the user changed play/pause during the search.
  bool resume_playback_after_auto_sync();
  Loop get_buffer_play_loop_mode() const;
  void set_buffer_play_loop_mode(const Loop& mode);
  bool get_buffer_play_forward() const;
  void toggle_buffer_play_direction();
  bool get_fast_input_alignment() const;
  bool get_swap_left_right() const;
  float get_seek_relative() const;
  bool get_seek_from_start() const;
  bool get_seek_exact_requested() const;
  int get_frame_buffer_offset_delta() const;
  int get_frame_navigation_delta() const;
  bool get_frame_step_forward_requested() const;
  int get_keyframe_navigation_delta() const;
  int get_shift_right_frames() const;
  int get_seek_accuracy_delta() const;
  bool get_toggle_seek_mode_requested() const;
  bool get_auto_video_sync_requested() const;
  // Result of the Auto sync search, shown on the transport button for a few seconds.
  void set_auto_sync_ui_result(bool applied, double offset_seconds);
  void clear_auto_sync_ui();
  int get_tone_mapping_delta() const;
  int get_tone_exposure_delta() const;  // in 0.5 EV steps
  bool get_bit_depth_toggle_requested() const;
  bool get_dither_toggle_requested() const;
  float get_playback_speed_factor() const;
  bool get_tick_playback() const;
  bool get_possibly_tick_playback() const;
  bool get_show_fps() const;

  void update_metadata(const VideoMetadata left_metadata, const VideoMetadata right_metadata);
  void set_frame_rates(const double left_frame_rate, const double right_frame_rate);
  void update_right_video(const std::string& right_file_name, const VideoMetadata right_metadata);

  std::pair<SDL_Rect, SDL_Rect> get_visible_rois_in_single_frame_coordinates() const;
  SDL_Rect get_visible_roi_in_single_frame_coordinates() const;

  bool get_toggle_scope_window_requested(const ScopeWindow::Type type) const;

  PendingCropRequest get_and_clear_pending_crop_request();
  PendingCropCopy get_and_clear_pending_crop_copy();
  PendingCropClear get_and_clear_pending_crop_clear();

  // Multiple right video support
  void set_num_right_videos(const size_t num_right_videos);
  size_t get_num_right_videos() const;
  size_t get_active_right_index() const;
  void set_active_right_index(size_t index);

  // ---- "Restart now" in the settings dialog (docs/restart-settings-plan.md) ----
  // What the user was looking at, carried from one session to the next one in the same process.
  struct RestartView {
    bool valid{false};
    DiffMode diff_mode{DiffMode::AbsLinear};
    bool diff_luma_only{false};
    bool subtraction{false};
    bool swap{false};
    bool show_hud{true};
    bool show_metadata{false};
    bool show_left{true};
    bool show_right{true};
    float zoom_level{0.0F};
    float zoom_factor{1.0F};
    float move_x{0.0F};
    float move_y{0.0F};
    float center_x{0.5F};
    float center_y{0.5F};
    int mouse_x{0};
    int mouse_y{0};
    float speed_level{0.0F};
    float speed_factor{1.0F};
    bool playing{true};
    // The live settings as they are now (the next session starts with them).
    Mode mode{Mode::Split};
    AspectLockMode aspect_lock{AspectLockMode::Content};
    AspectViewMode aspect_view{AspectViewMode::Stretch};
    float ui_scale{1.0F};
    bool ui_scale_auto{true};
    FontSelection font{};
    AppIcon icon{AppIcon::Split};
    bool bilinear{false};
    bool fast_alignment{false};
    float wheel_sensitivity{1.0F};
    bool fps_pinned{false};
    // The window: size in the units of --window-size (drawable pixels with high DPI), the client-area position, its display.
    bool window_known{false};
    int window_w{0};
    int window_h{0};
    int window_x{0};
    int window_y{0};
    bool display_known{false};
    window_position_setting::Rect display;
    bool maximized{false};
    bool fullscreen{false};
  };
  // The value each Restart setting has in this session, by settings key, in the spelling of the settings file (main.cpp computes them
  // from the final options). A Restart row shows this value until the user changes it in the dialog.
  void set_session_setting_values(const std::map<std::string, std::string>& values);
  // The settings keys whose value differs from this session's (the changes "Restart now" applies; launch-only ones excluded).
  std::set<std::string> pending_restart_keys() const;
  // Ends the main loop like a quit, for a restart (the "Restart now" button, or the test hook).
  void request_restart();
  bool restart_requested() const { return restart_requested_; }
  RestartView capture_restart_view() const;
  // Restores the view state of the previous session (called once, after construction).
  void apply_restart_view(const RestartView& view);
  // An absolute seek that lands on the exact frame, like a pasted timestamp; seconds on the timeline of the time display.
  void request_exact_seek_seconds(double seconds);
  // Test hook (VIDEO_COMPARE_PERF_RESTART_*): how many restarts this process already did, set by VideoCompare from its config.
  void set_restart_generation(int generation) { restart_generation_ = generation; }
};
