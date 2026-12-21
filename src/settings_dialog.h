#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "app_icon.h"
#include "core_types.h"

// The settings dialog SettingsDialog knows nothing about video: it draws
// descriptors with the values of a snapshot on an SDL renderer, and reports what the user changed as SettingChange records.

enum class SettingsTab { Display, ToneColor, Playback, Performance, Windows, About };
constexpr int SETTINGS_TAB_COUNT = 6;

enum class SettingId {
  DisplayMode,
  AspectLock,
  UiScale,
  InterfaceFont,
  AppIcon,
  TextureFiltering,
  InputAlignment,
  ToneMode,
  ToneExposure,
  TonePeakNits,
  ToneLook,
  Dither,
  SeekMode,
  SeekAccuracy,
  AutoLoop,
  LoopNow,  // session state, not a setting: the loop playing now (the transport bar's Loop button); popover only, never saved
  WheelSensitivity,
  ShowRates,
  // Restart settings (saved at once, applied at the next launch)
  HighDpi,            // Restart: high DPI rendering (key high-dpi; on by default on Windows, stored only when it differs from the default)
  WindowSizeAtStart,  // Default, Fit to display or Last size (key window-size-at-start; the old window-fit-display flag still reads as fit)
  StartFullscreen,    // drawn at the end of the Window at start row
  TenBpc,
  AutoCrop,
  FrameBufferSize,
  FrameBufferOnDemand,
  HwAccel,
  HwDecoderInUse,      // read-only status row under Hardware decoding: which decoder each side uses now (text and dot come from the snapshot)
  HistogramWindow,
  VectorscopeWindow,
  WaveformWindow,
  // Actions of the About tab: buttons, not settings (they have no key)
  AboutCopyVersion,
  UpdateAuto,          // toggle: check for updates automatically (key check-updates, on by default)
  AboutUpdateCheck,    // the update row: its text and status dot come from the snapshot; buttons Check now and Install
  AboutUpdateInstall,
  AboutSettingsFolder,
  AboutExport,
  AboutResetAll,
  // Windows integration tab (the Explorer menu). The entry and file type toggles have no key of their own: the three explorer-* keys
  // of the settings file hold lists, which Display edits. The two buttons are actions.
  ExplorerRegister,
  ExplorerUnregister,
  ExplorerEntryCompare,
  ExplorerEntryLeftRef,  // "Set as left reference" and "Compare with left reference" together
  ExplorerEntryCompareWith,
  ExplorerPlacement,
  ExplorerExtMkv,  // the file type toggles, in the order of explorer_all_extensions()
  ExplorerExtMp4,
  ExplorerExtM2ts,
  ExplorerExtTs,
  ExplorerExtMov,
  ExplorerExtWebm,
  ExplorerExtHevc,
  ExplorerExtAvi,
  ExplorerExtH264,
  ExplorerExtY4m,
};

// True for the session controls of the popover (the loop playing now): they have no key, are not shown in the dialog, are not saved
// and are not reset by "Reset this tab" or "Reset all".
bool is_session_setting(SettingId id);
// True for the settings that are also changed while the program runs, with a key, a chip of the status line or the transport bar, and
// that are saved at that moment: how the user likes to view things (display mode, texture filter, input alignment, tone mode and preview
// look, dither, bit depth, seek mode and accuracy). Not saved: the state of the comparison (zoom, pan, position, playback, the loop playing
// now, active right video, offsets, swap, subtraction view, crop, scopes) and the exposure, which depends on the content.
bool is_runtime_persisted_setting(SettingId id);
// True for the buttons (About tab, Explorer menu registration); their SettingChange has an empty key and value.
bool is_action_setting(SettingId id);
// True for the Restart-kind settings that only matter when the program really starts (Window at start, Fullscreen at start, High DPI
// rendering): "Restart now" keeps the window as it is and cannot change the DPI awareness of the process, so a change of one of them
// shows a "Next launch" badge and never the "Restart now" button.
bool is_launch_only_setting(SettingId id);
// True for the settings that can show a pending badge: Restart-kind (live false), with a key, not a button, not marked no_badge.
bool is_restart_setting(SettingId id);
// True for the settings of the Windows integration tab that Display stores in the explorer-* lists (entries and file types).
bool is_explorer_list_setting(SettingId id);

enum class SettingKind { Choice, Toggle, Stepper, IconChoice, Button };

struct SettingDescriptor {
  SettingId id;
  SettingsTab tab;
  std::string section;  // small upper-case heading such as "LAYOUT"
  std::string label;
  std::string hint;  // one short sentence under the label
  SettingKind kind;
  std::string key;                        // key of the settings file
  std::vector<std::string> choices;       // Choice and IconChoice: shown labels, in order (IconChoice: icon names)
  std::vector<std::string> choice_values; // same order as choices: the value in the spelling of the settings file
  double step{0.0};                       // Stepper
  double min_value{0.0};
  double max_value{0.0};
  int decimals{0};                        // digits after the point of the shown and stored value
  std::string auto_button;                // Stepper: the text of an extra button after the stepper that sets the value "auto" (the stepper then shows the effective value)
  std::string unit;                       // text appended to the shown stepper value, such as " EV"
  bool skip_zero{false};                  // Stepper: stepping over 0 jumps from -step to +step
  bool live{true};                        // true: applies at once; false: a Restart setting (read when the comparison starts)
  std::string default_value;              // built-in default, in the spelling of the settings file
  std::string reselect_value;             // Choice: a value that emits even when it is already the current one ("custom": pick another file)
  // Toggle only: consecutive descriptors of one tab with the same non-empty group are drawn as one row of joined buttons, each of
  // them switching its own key on or off. The row shows group_label and group_hint of the first one; button_label names each button.
  std::string group;
  std::string group_label;
  std::string group_hint;
  std::string button_label;               // Toggle in a group: the button text; Button: the text of the button
  bool hint_is_path{false};               // the hint is a file path: it is shortened in the middle, not at the end
  bool no_badge{false};                   // never a pending badge, even when live is false (the Explorer menu applies when it is registered again)
  int label_max_width{0};                 // logical pixels; 0: the label may use all the room left of the control
  // Where the control of the row starts, in logical pixels from the left edge of the row: > 0 a fixed column (the control sits next to
  // its label instead of at the right edge), -1 right after the label and hint text; 0 right-aligned. A control wider than the room
  // left is moved left to fit.
  int control_column{0};
  // Toggle only: the button is drawn at the end of the row of the Choice descriptor just before it (button_label names it) and has
  // no row of its own; it keeps its own id and key.
  bool joins_previous_row{false};
  // Session state shown only in the popover (no key, not saved, no badge, never in the dialog tabs or in a reset).
  bool session{false};
};

// Every setting the dialog can show, ordered by tab and section.
const std::vector<SettingDescriptor>& settings_descriptors();
const SettingDescriptor* find_setting_descriptor(SettingId id);
const char* settings_tab_title(SettingsTab tab);
// Value of a Toggle setting is "on" or "off"; a Stepper value is the decimal number with the descriptor's decimals.
std::string format_stepper_value(const SettingDescriptor& descriptor, double value);

// The current values the dialog shows, in the spelling of the settings file. A missing entry shows the default.
struct SettingsSnapshot {
  std::map<SettingId, std::string> values;
  std::map<SettingId, std::string> hints;     // replaces the hint of a row (the name of the custom font file); a line feed starts a new line
  std::map<SettingId, std::string> labels;    // replaces the label of a row (the version line of the About tab)
  std::map<SettingId, std::string> disabled;  // the row is greyed and ignores clicks; the text replaces its hint and says why
  std::map<SettingId, std::string> buttons;   // replaces the text of a button; an empty text hides the button
  std::map<SettingId, std::string> status;    // the dot of a status row: "ok" (green), "warn" (amber) or anything else (grey)
  std::set<SettingId> automatic;              // Stepper with an auto button: the value is automatic now (the value is then the effective number)
  // Restart settings whose shown value differs from the one this session runs with: their row shows an amber "Restart" badge (or
  // "Next launch" for is_launch_only_setting()), and the footer shows "Restart now" while one of them is not launch-only.
  std::set<SettingId> pending;
  void set(SettingId id, const std::string& value) { values[id] = value; }
  void set_button(SettingId id, const std::string& text) { buttons[id] = text; }
  void set_status(SettingId id, const std::string& state) { status[id] = state; }
  void set_automatic(SettingId id, bool is_automatic) {
    if (is_automatic) {
      automatic.insert(id);
    } else {
      automatic.erase(id);
    }
  }
  bool is_automatic(SettingId id) const { return automatic.count(id) != 0; }
  void set_hint(SettingId id, const std::string& hint) { hints[id] = hint; }
  void set_label(SettingId id, const std::string& label) { labels[id] = label; }
  void set_disabled(SettingId id, const std::string& reason) { disabled[id] = reason; }
  std::string get(SettingId id) const;  // "" when missing
  bool has(SettingId id) const { return values.find(id) != values.end(); }
};

// What the user changed. With reset set, the key goes back to its built-in default (the caller erases it from the settings file)
// and value holds that default.
struct SettingChange {
  SettingId id;
  std::string key;
  std::string value;
  bool reset{false};
};

// The Restart settings (is_restart_setting) whose shown value differs from the value this session runs with. A setting missing from
// session is never pending.
std::set<SettingId> pending_restart_settings(const std::map<SettingId, std::string>& shown, const std::map<SettingId, std::string>& session);
// True when the snapshot has a pending change that "Restart now" applies (a pending setting that is not launch-only).
bool restart_now_available(const SettingsSnapshot& snapshot);

// Fills the snapshot rows of the registration status (label, dot, button texts, hint) for the Windows integration tab.
// state: "registered" (for this copy), "other" (for another copy, at other_path) or anything else for "not registered".
void set_explorer_registration_snapshot(SettingsSnapshot* snapshot, const std::string& state, const std::string& other_path);

// Fills the read-only row under Hardware decoding with the decoder each side really uses in this session. left and right are the
// "Hardware Acceleration" values of the metadata overlay: the name of the hardware decoder, or "None" (or empty) for software.
// A value that is "N/A" (not known yet) leaves the row as it is.
void set_hw_decoder_snapshot(SettingsSnapshot* snapshot, const std::string& left, const std::string& right);
// The text of that row, such as "In use now: d3d11va on both sides" or "In use now: left d3d11va, right software".
std::string hw_decoder_in_use_text(const std::string& left, const std::string& right);

// A gear (a ring with eight spokes) of the given outer radius, drawn with plain renderer calls in the current draw colour mode.
void draw_gear_icon(SDL_Renderer* renderer, int center_x, int center_y, int outer_radius, SDL_Color color);

class SettingsDialog {
 public:
  SettingsDialog(SDL_Renderer* renderer, const FontSelection& font_selection);
  SettingsDialog(const SettingsDialog&) = delete;
  SettingsDialog& operator=(const SettingsDialog&) = delete;
  ~SettingsDialog();

  void open();
  void close();
  bool is_open() const { return open_; }

  // Quick settings popover: a second layout of this class. It shows a handful of the descriptors of the dialog (Tone, Exposure,
  // 8-bit dither, Texture, Layout, Seek accuracy, Loop) with their keyboard shortcuts, the Explorer menu status with its
  // Register / Unregister buttons, and a link to the full dialog. It does not dim anything and never takes the keyboard except Escape.
  // anchor: the gear button, in renderer output pixels; the popover opens above it with a pointer at its centre and stays inside the
  // window. open_popover() returns false (and stays closed) when the window is too small for a readable popover; the caller then
  // opens the full dialog. Set the snapshot first: a greyed row changes the height. Opening the popover closes the dialog and the reverse.
  bool open_popover(const SDL_Rect& anchor);
  void close_popover();
  bool is_popover_open() const { return popover_open_; }
  void set_popover_anchor(const SDL_Rect& anchor) { popover_anchor_ = anchor; }
  // True once after the "All settings..." link was clicked (the popover is closed by then); the caller opens the dialog on the Display tab.
  bool take_all_settings_request();
  // True once after "Restart now" was clicked in the footer (the dialog stays open; the caller restarts the comparison).
  bool take_restart_request();
  // True while handle_event() wants to see events: the dialog or the popover is open, or the release of a click it consumed is still to come.
  bool wants_events() const { return open_ || popover_open_ || swallow_release_; }
  SDL_Rect popover_rect();
  SDL_Rect popover_link_rect();

  // font_scale * ui_scale of the window (1.0 and up). The dialog is drawn at this scale, or smaller when the window is too small.
  void set_scale(float scale);

  // Interface font of the dialog; the fonts are reopened at the next layout and the text caches dropped.
  void set_font_selection(const FontSelection& font_selection);

  // Draws the overlay and the dialog over what is already on the renderer. Coordinates are renderer output pixels.
  void render(const SettingsSnapshot& snapshot);

  // Mouse coordinates of the event must be in renderer output pixels. Returns true when the event was consumed.
  // Mouse motion, button presses, the wheel and key presses are consumed while the dialog is open; button releases and key releases are not.
  // With the popover open: motion, the wheel and releases are consumed over the popover only; a left click inside is consumed; a left
  // click outside closes it and is consumed too (it does not reach the video controls, nor the gear button, which would reopen it), and the
  // release that follows is consumed; a right or middle click outside closes it and passes through; Escape closes it; other keys pass through.
  bool handle_event(const SDL_Event& event);

  std::vector<SettingChange> take_changes();

  // Drops every texture (after a render device reset or a font change).
  void release_textures();

  // The values the next click is computed from. render() stores its snapshot; tests that never render call this.
  void set_snapshot(const SettingsSnapshot& snapshot) { snapshot_ = snapshot; }

  SettingsTab current_tab() const { return tab_; }
  void select_tab(SettingsTab tab);

  // True while the first click on "Reset all" waits for the confirming second click.
  bool reset_all_armed() const { return reset_all_armed_; }

  // Geometry of the last layout (recomputed on every call), for hit-testing in tests. Returns false when the control is not
  // shown (other tab, or scrolled out of the content area).
  // index: Choice and IconChoice: the option; Toggle: 0; Stepper: 0 minus, 2 plus, 3 the auto button. The toggle button at the end of a Choice row has its own id.
  bool control_rect(SettingId id, int index, SDL_Rect* rect);
  SDL_Rect dialog_rect();
  SDL_Rect content_rect();
  SDL_Rect tab_rect(SettingsTab tab);
  SDL_Rect close_cross_rect();
  SDL_Rect reset_button_rect();
  SDL_Rect close_button_rect();
  SDL_Rect restart_button_rect();  // empty (w 0) when the button is not shown
  // The pending badge of the row that shows the setting (a row of joined toggles or the Window at start row also for its members);
  // false when the row has no badge now or is not shown.
  bool badge_rect(SettingId id, SDL_Rect* rect);
  int scroll_offset() const { return scroll_; }
  int max_scroll();  // 0 when the rows of the tab fit in the content area
  float effective_scale();

 private:
  // Title, Label and Tiny (section headings, badges) use the semibold face of the interface font where it has one.
  enum class Role { Title, Label, Control, Hint, Tiny, Count };

  struct Item {
    enum class Type { Section, Row, Note, Preview };
    Type type{Type::Row};
    const SettingDescriptor* descriptor{nullptr};
    std::string text;  // section title or note text
    SDL_Rect rect{0, 0, 0, 0};
    SDL_Rect label_area{0, 0, 0, 0};
    SDL_Rect badge{0, 0, 0, 0};  // the pending badge after the label; w 0 when the row has none
    bool badge_next_launch{false};  // "Next launch" instead of "Restart"
    std::vector<SDL_Rect> parts;  // Choice/IconChoice: options; Toggle: [0] switch; Stepper: [0] minus, [1] value, [2] plus; Button: [0]; group: one per member
    std::vector<const SettingDescriptor*> members;  // a row of joined toggle buttons: the settings of its buttons, in order
    const SettingDescriptor* companion{nullptr};    // a Choice row with a toggle button at its end (Window at start + Fullscreen)
    SDL_Rect companion_part{0, 0, 0, 0};
    bool has_auto_button{false};  // a Stepper row with an auto button at its end (its rectangle is companion_part)
    std::string label;
    std::vector<std::string> choice_labels;  // Choice: the shown text of each option (the popover shortens some)
    std::string shortcut;                    // popover rows: the keyboard shortcut drawn after the label
    std::vector<std::string> hint_lines;
    int main_h{0};                           // popover rows: height of the label and control part; the note lines (the reason of a greyed row) follow it. 0: the whole rectangle
    std::vector<std::string> note_lines;
    bool disabled{false};
    SDL_Rect dot{0, 0, 0, 0};  // status dot of a registration row; empty when the row has none
  };

  struct Layout {
    int window_w{0};
    int window_h{0};
    float scale{1.0F};
    SDL_Rect dialog{0, 0, 0, 0};
    SDL_Rect header{0, 0, 0, 0};
    SDL_Rect close_cross{0, 0, 0, 0};
    SDL_Rect tab_column{0, 0, 0, 0};
    SDL_Rect tabs[SETTINGS_TAB_COUNT];
    SDL_Rect content{0, 0, 0, 0};
    SDL_Rect footer{0, 0, 0, 0};
    SDL_Rect restart_button{0, 0, 0, 0};  // w 0 while no change waits for a restart
    SDL_Rect reset_button{0, 0, 0, 0};
    SDL_Rect close_button{0, 0, 0, 0};
    int content_height{0};
    // Popover layout (dialog = the popover panel, content = the same rectangle, items = rows and the registration footer)
    SDL_Rect popover_header{0, 0, 0, 0};
    SDL_Rect popover_link{0, 0, 0, 0};
    SDL_Rect popover_footer{0, 0, 0, 0};
    int pointer_x{0};  // x of the pointer tip, at the bottom edge of the panel plus the pointer height
    int pointer_h{0};
    bool popover_fits{true};  // the panel needs no shrinking below the readable limit
    std::vector<Item> items;
  };

  struct CachedText {
    SDL_Texture* texture{nullptr};
    int w{0};
    int h{0};
  };

  void compute_layout();
  void compute_popover_layout();
  void place_controls(Item& item, const SettingDescriptor& d, bool grouped, int row_mid, int control_right, int* control_left);
  bool handle_popover_event(const SDL_Event& event);
  void render_popover();
  void draw_popover_footer(const Item& item);
  void draw_shortcut_chip(const Item& item, int x, int center_y);
  std::vector<std::string> wrap_text(Role role, const std::string& text, int max_width, size_t max_lines);
  int px(double logical) const;
  void rebuild_fonts(float scale);
  TTF_Font* font(Role role) const { return fonts_[static_cast<size_t>(role)]; }
  std::string shown_text(Role role, const std::string& text);
  int text_width(Role role, const std::string& text);
  int draw_text(Role role, const std::string& text, int x, int y, SDL_Color color, int max_width = 0, bool middle = false);
  void draw_text_centered(Role role, const std::string& text, const SDL_Rect& rect, SDL_Color color);
  std::string fit_text(Role role, const std::string& text, int max_width);
  std::string fit_text_middle(Role role, const std::string& text, int max_width);
  void clear_text_cache();
  SDL_Texture* icon_texture(int index);

  void fill(const SDL_Rect& rect, SDL_Color color);
  void outline(const SDL_Rect& rect, SDL_Color color);
  void draw_badge(const SDL_Rect& rect, bool next_launch);
  bool item_shows(const Item& item, SettingId id) const;
  void draw_item(const Item& item);
  void draw_explorer_preview(const SDL_Rect& rect);
  std::string button_text(const SettingDescriptor& descriptor) const;

  std::string current_value(const SettingDescriptor& descriptor) const;
  void clamp_scroll();
  void scroll_by(int pixels);
  void emit(const SettingDescriptor& descriptor, const std::string& value, bool reset = false);
  void reset_current_tab();
  bool handle_click(int x, int y);
  bool click_item(const Item& item, int x, int y, bool reset_all_was_armed);

  SDL_Renderer* renderer_;
  FontSelection font_selection_;
  TTF_Font* fonts_[static_cast<size_t>(Role::Count)];
  float font_scale_built_{0.0F};
  float scale_{1.0F};
  bool open_{false};
  bool popover_open_{false};
  SDL_Rect popover_anchor_{0, 0, 0, 0};
  bool all_settings_requested_{false};
  bool restart_requested_{false};
  float popover_scale_{0.0F};  // the scale the popover layout settled at, and the window/anchor it was for
  unsigned long long popover_scale_key_{0};
  bool swallow_release_{false};  // the left press was consumed: its release is too
  bool reset_all_armed_{false};
  SettingsTab tab_{SettingsTab::Display};
  int scroll_{0};
  int mouse_x_{-1};
  int mouse_y_{-1};
  SettingsSnapshot snapshot_;
  std::vector<SettingChange> changes_;
  Layout layout_;
  std::map<std::string, CachedText> text_cache_;
  SDL_Texture* icon_textures_[4]{nullptr, nullptr, nullptr, nullptr};
};
