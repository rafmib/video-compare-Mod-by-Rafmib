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
  HistogramWindow,
  VectorscopeWindow,
  WaveformWindow,
  // Actions of the About tab: buttons, not settings (they have no key)
  AboutCopyVersion,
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

// True for the buttons (About tab, Explorer menu registration); their SettingChange has an empty key and value.
bool is_action_setting(SettingId id);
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
  bool live{true};                        // true: "Live" badge; false: "Restart" badge
  std::string default_value;              // built-in default, in the spelling of the settings file
  std::string reselect_value;             // Choice: a value that emits even when it is already the current one ("custom": pick another file)
  // Toggle only: consecutive descriptors of one tab with the same non-empty group are drawn as one row of joined buttons, each of
  // them switching its own key on or off. The row shows group_label and group_hint of the first one; button_label names each button.
  std::string group;
  std::string group_label;
  std::string group_hint;
  std::string button_label;               // Toggle in a group: the button text; Button: the text of the button
  bool hint_is_path{false};               // the hint is a file path: it is shortened in the middle, not at the end
  bool no_badge{false};                   // no Live or Restart badge (the settings of the Explorer menu apply when it is registered again)
  int label_max_width{0};                 // logical pixels; 0: the label may use all the room left of the control
  // Where the control of the row starts, in logical pixels from the left edge of the row: > 0 a fixed column (the control sits next to
  // its label instead of at the right edge), -1 right after the label and hint text; 0 right-aligned. A control wider than the room
  // left is moved left to fit.
  int control_column{0};
  // Toggle only: the button is drawn at the end of the row of the Choice descriptor just before it (button_label names it) and has
  // no row of its own; it keeps its own id and key.
  bool joins_previous_row{false};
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

// Fills the snapshot rows of the registration status (label, dot, button texts, hint) for the Windows integration tab.
// state: "registered" (for this copy), "other" (for another copy, at other_path) or anything else for "not registered".
void set_explorer_registration_snapshot(SettingsSnapshot* snapshot, const std::string& state, const std::string& other_path);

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

  // font_scale * ui_scale of the window (1.0 and up). The dialog is drawn at this scale, or smaller when the window is too small.
  void set_scale(float scale);

  // Interface font of the dialog; the fonts are reopened at the next layout and the text caches dropped.
  void set_font_selection(const FontSelection& font_selection);

  // Draws the overlay and the dialog over what is already on the renderer. Coordinates are renderer output pixels.
  void render(const SettingsSnapshot& snapshot);

  // Mouse coordinates of the event must be in renderer output pixels. Returns true when the event was consumed.
  // Mouse motion, button presses, the wheel and key presses are consumed while the dialog is open; button releases and key releases are not.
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
    SDL_Rect badge{0, 0, 0, 0};
    std::vector<SDL_Rect> parts;  // Choice/IconChoice: options; Toggle: [0] switch; Stepper: [0] minus, [1] value, [2] plus; Button: [0]; group: one per member
    std::vector<const SettingDescriptor*> members;  // a row of joined toggle buttons: the settings of its buttons, in order
    const SettingDescriptor* companion{nullptr};    // a Choice row with a toggle button at its end (Window at start + Fullscreen)
    SDL_Rect companion_part{0, 0, 0, 0};
    bool has_auto_button{false};  // a Stepper row with an auto button at its end (its rectangle is companion_part)
    std::string label;
    std::vector<std::string> hint_lines;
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
    SDL_Rect legend_live{0, 0, 0, 0};
    SDL_Rect legend_restart{0, 0, 0, 0};
    SDL_Rect reset_button{0, 0, 0, 0};
    SDL_Rect close_button{0, 0, 0, 0};
    int content_height{0};
    std::vector<Item> items;
  };

  struct CachedText {
    SDL_Texture* texture{nullptr};
    int w{0};
    int h{0};
  };

  void compute_layout();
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
  void draw_badge(const SDL_Rect& rect, bool live);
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
