#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <map>
#include <string>
#include <vector>
#include "core_types.h"

// The help panel (the H key): a modal panel in the style of the settings dialog, with one tab per group of controls (controls.h) on the
// left and, on the right, a table of keycaps and descriptions. HelpPanel knows nothing about video: it draws on an SDL renderer and
// reports through handle_event() whether it consumed an event.

constexpr int HELP_PANEL_MAX_TABS = 12;

class HelpPanel {
 public:
  HelpPanel(SDL_Renderer* renderer, const FontSelection& font_selection);
  HelpPanel(const HelpPanel&) = delete;
  HelpPanel& operator=(const HelpPanel&) = delete;
  ~HelpPanel();

  // Opens on the tab that was last shown (the first time, the first tab).
  void open();
  void close();
  bool is_open() const { return open_; }
  // True while handle_event() wants to see events: the panel is open, or the release of a click it consumed is still to come.
  bool wants_events() const { return open_ || swallow_release_; }

  // font_scale * ui_scale of the window (1.0 and up). The panel is drawn at this scale, or smaller when the window is too small.
  void set_scale(float scale);
  // Interface font of the panel; the fonts are reopened at the next layout and the text caches dropped.
  void set_font_selection(const FontSelection& font_selection);
  // Drops every texture (after a render device reset).
  void release_textures();

  // Draws the overlay and the panel over what is already on the renderer. Coordinates are renderer output pixels.
  void render();

  // Mouse coordinates of the event must be in renderer output pixels. While the panel is open it consumes every mouse event, the wheel
  // and every key press (the keys of its own do their work; Escape or H closes it). A click outside the panel closes it and is consumed,
  // and so is the release that follows. Key releases are never consumed.
  bool handle_event(const SDL_Event& event);

  int tab() const { return tab_; }
  int tab_count() const;
  void select_tab(int index);

  // Geometry of the last layout (recomputed when the window, the scale, the tab or the fonts changed), for hit-testing in tests.
  SDL_Rect panel_rect();
  SDL_Rect content_rect();
  SDL_Rect tab_rect(int index);
  SDL_Rect close_cross_rect();
  SDL_Rect close_button_rect();
  int scroll_offset() const { return scroll_; }
  int max_scroll();  // 0 when the table of the tab fits in the content area
  float effective_scale();

 private:
  enum class Role { Title, Label, Body, Hint, Tiny, Key, Count };

  struct Keycap {
    std::string text;  // a key, or the separator drawn between keys ("+") and between alternatives ("/")
    bool is_separator{false};
    SDL_Rect rect{0, 0, 0, 0};  // relative to the row
  };
  struct Row {
    int y{0};  // relative to the top of the scrolled content
    int h{0};
    std::vector<Keycap> keys;
    std::vector<std::string> lines;  // the wrapped description
    int text_y{0};                   // relative to the row: the top of the first line of the description
  };
  struct Layout {
    int window_w{0};
    int window_h{0};
    float scale{1.0F};
    SDL_Rect panel{0, 0, 0, 0};
    SDL_Rect header{0, 0, 0, 0};
    SDL_Rect close_cross{0, 0, 0, 0};
    SDL_Rect tab_column{0, 0, 0, 0};
    SDL_Rect tabs[HELP_PANEL_MAX_TABS];
    SDL_Rect content{0, 0, 0, 0};
    SDL_Rect footer{0, 0, 0, 0};
    SDL_Rect close_button{0, 0, 0, 0};
    int content_height{0};
    int keys_x{0};  // x of the key column and of the description column
    int desc_x{0};
    int desc_w{0};
    int title_y{0};
    int line_step{0};  // distance between two lines of a description
    std::vector<std::string> note_lines;
    int note_y{0};
    std::vector<Row> rows;
  };
  struct CachedText {
    SDL_Texture* texture{nullptr};
    int w{0};
    int h{0};
  };

  void compute_layout();
  void layout_row(Row* row, const std::string& key, const std::string& description, int key_column_w);
  int px(double logical) const;
  void rebuild_fonts(float scale);
  TTF_Font* font(Role role) const { return fonts_[static_cast<size_t>(role)]; }
  int text_width(Role role, const std::string& text);
  std::vector<std::string> wrap_text(Role role, const std::string& text, int max_width);
  int draw_text(Role role, const std::string& text, int x, int y, SDL_Color color, int max_width = 0);
  void draw_text_centered(Role role, const std::string& text, const SDL_Rect& rect, SDL_Color color);
  std::string fit_text(Role role, const std::string& text, int max_width);
  void clear_text_cache();
  void fill(const SDL_Rect& rect, SDL_Color color);
  void outline(const SDL_Rect& rect, SDL_Color color);
  void draw_keycap(const SDL_Rect& rect, const std::string& text);
  void scroll_by(int pixels);
  void clamp_scroll();
  bool handle_click(int x, int y);
  bool handle_key(const SDL_Keysym& keysym);

  SDL_Renderer* renderer_;
  FontSelection font_selection_;
  TTF_Font* fonts_[static_cast<size_t>(Role::Count)];
  float font_scale_built_{0.0F};
  unsigned long long font_generation_{0};  // changes whenever the fonts are reopened, so a cached layout is dropped
  float scale_{1.0F};
  bool open_{false};
  bool swallow_release_{false};  // the left press was consumed: its release is too
  int tab_{0};
  int scroll_{0};
  int mouse_x_{-1};
  int mouse_y_{-1};
  Layout layout_;
  bool layout_valid_{false};
  unsigned long long layout_key_{0};
  std::map<std::string, CachedText> text_cache_;
};
