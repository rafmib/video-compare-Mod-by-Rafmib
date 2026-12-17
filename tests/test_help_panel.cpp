// Tests of the control groups (controls.cpp) and of the help panel: the key parsing, the keyboard and mouse handling, and that every
// group fits in the panel in every window and scale we support.
//
// Run with a folder argument (or the environment variable HELP_PANEL_PNG_DIR) to also write one PNG per tab and window configuration
// into that folder, for a visual review.
#define SDL_MAIN_HANDLED
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>
#include "controls.h"
#include "font_selection.h"
#include "help_panel.h"
#include "stb_image_write.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
  }
}

typedef std::vector<std::vector<std::string>> Chips;

struct Canvas {
  SDL_Surface* surface{nullptr};
  SDL_Renderer* renderer{nullptr};
  int w{0};
  int h{0};

  Canvas(int width, int height) : w{width}, h{height} {
    surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    renderer = surface != nullptr ? SDL_CreateSoftwareRenderer(surface) : nullptr;
  }
  ~Canvas() {
    if (renderer != nullptr) {
      SDL_DestroyRenderer(renderer);
    }
    if (surface != nullptr) {
      SDL_FreeSurface(surface);
    }
  }
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;
};

// A stand-in for the video behind the panel.
void paint_background(Canvas& canvas) {
  SDL_SetRenderDrawBlendMode(canvas.renderer, SDL_BLENDMODE_NONE);
  for (int y = 0; y < canvas.h; y += 4) {
    const Uint8 v = static_cast<Uint8>(40 + (y * 120) / canvas.h);
    SDL_SetRenderDrawColor(canvas.renderer, v, static_cast<Uint8>(v / 2 + 30), static_cast<Uint8>(200 - v), 255);
    const SDL_Rect band{0, y, canvas.w, 4};
    SDL_RenderFillRect(canvas.renderer, &band);
  }
}

bool write_png(Canvas& canvas, const std::string& path) {
  std::vector<unsigned char> pixels(static_cast<size_t>(canvas.w) * static_cast<size_t>(canvas.h) * 4);
  if (SDL_RenderReadPixels(canvas.renderer, nullptr, SDL_PIXELFORMAT_ABGR8888, pixels.data(), canvas.w * 4) != 0) {
    return false;
  }
  return stbi_write_png(path.c_str(), canvas.w, canvas.h, 4, pixels.data(), canvas.w * 4) != 0;
}

SDL_Event mouse_down(int x, int y, Uint8 button = SDL_BUTTON_LEFT) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_MOUSEBUTTONDOWN;
  e.button.button = button;
  e.button.x = x;
  e.button.y = y;
  return e;
}

SDL_Event mouse_up(int x, int y) {
  SDL_Event e = mouse_down(x, y);
  e.type = SDL_MOUSEBUTTONUP;
  return e;
}

SDL_Event wheel(int y) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_MOUSEWHEEL;
  e.wheel.y = y;
  e.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
  return e;
}

SDL_Event key_down(SDL_Keycode key, Uint16 mod = 0) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_KEYDOWN;
  e.key.keysym.sym = key;
  e.key.keysym.mod = mod;
  return e;
}

SDL_Event key_up(SDL_Keycode key) {
  SDL_Event e = key_down(key);
  e.type = SDL_KEYUP;
  return e;
}

bool is_inside(const SDL_Rect& rect, int x, int y) {
  return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

void click(HelpPanel& panel, const SDL_Rect& rect) {
  const int x = rect.x + rect.w / 2;
  const int y = rect.y + rect.h / 2;
  panel.handle_event(mouse_down(x, y));
  panel.handle_event(mouse_up(x, y));
}

// ---- The control groups ----

void test_controls() {
  const std::vector<ControlSection>& sections = get_control_sections();
  check(sections.size() >= 5 && static_cast<int>(sections.size()) <= HELP_PANEL_MAX_TABS, "between 5 and the tab limit groups");
  std::set<std::string> titles;
  std::set<std::string> keys_seen;
  size_t entries = 0;
  for (const ControlSection& section : sections) {
    check(!section.title.empty(), "every group has a title");
    check(titles.insert(section.title).second, "group titles are unique: " + section.title);
    check(!section.entries.empty(), "the group has entries: " + section.title);
    check(section.entries.size() <= 12, "no group is too long for a tab: " + section.title);
    for (const ControlEntry& entry : section.entries) {
      ++entries;
      check(!entry.key.empty(), "every entry has keys: " + section.title);
      check(entry.description.size() > 3, "every entry has a description: " + entry.key);
      check(entry.description.find("  ") == std::string::npos && entry.description.back() != ' ', "no stray spaces in the description of " + entry.key);
      check(entry.key.find("Ctrl + ") == std::string::npos, "no spaced plus sign in " + entry.key);
      const Chips chips = parse_key_chips(entry.key);
      check(!chips.empty(), "the keys of an entry parse: " + entry.key);
      for (const auto& combination : chips) {
        check(!combination.empty(), "no empty combination in " + entry.key);
        for (const std::string& chip : combination) {
          check(!chip.empty() && chip.find(" / ") == std::string::npos, "a clean keycap in " + entry.key);
        }
      }
      // The same key is listed once in the whole list, unless a modifier changes it (the entry text is then different).
      check(keys_seen.insert(entry.key).second, "the keys are listed once: " + entry.key);
    }
  }
  check(entries >= 50, "the list covers the program (" + std::to_string(entries) + " entries)");
}

void test_key_chips() {
  check(parse_key_chips("Ctrl+Shift+T") == (Chips{{"Ctrl", "Shift", "T"}}), "Ctrl+Shift+T is three keycaps");
  check(parse_key_chips("Left arrow") == (Chips{{"Left arrow"}}), "Left arrow is one keycap");
  check(parse_key_chips("+") == (Chips{{"+"}}), "the plus key");
  check(parse_key_chips(",") == (Chips{{","}}), "the comma key");
  check(parse_key_chips("Ctrl+,") == (Chips{{"Ctrl", ","}}), "Ctrl and comma");
  check(parse_key_chips("Ctrl++") == (Chips{{"Ctrl", "+"}}), "Ctrl and the plus key");
  check(parse_key_chips("Ctrl+-") == (Chips{{"Ctrl", "-"}}), "Ctrl and the minus key");
  check(parse_key_chips("+ / -") == (Chips{{"+"}, {"-"}}), "plus or minus");
  check(parse_key_chips("F4 / Shift+F4") == (Chips{{"F4"}, {"Shift", "F4"}}), "two alternatives");
  check(parse_key_chips("Ctrl++ / Ctrl+-") == (Chips{{"Ctrl", "+"}, {"Ctrl", "-"}}), "alternatives with the plus key");
  check(parse_key_chips("Shift+4..9") == (Chips{{"Shift", "4..9"}}), "a range is one keycap");
  check(parse_key_chips("").empty(), "nothing gives no keycap");

  const std::string text = format_controls_text(100);
  for (const ControlSection& section : get_control_sections()) {
    check(text.find(section.title + ":") != std::string::npos, "the console text has the group " + section.title);
    for (const ControlEntry& entry : section.entries) {
      check(text.find(entry.key) != std::string::npos, "the console text has the keys " + entry.key);
    }
  }
  size_t line_start = 0;
  bool wrapped_at_width = true;
  while (line_start < text.size()) {
    size_t line_end = text.find('\n', line_start);
    if (line_end == std::string::npos) {
      line_end = text.size();
    }
    wrapped_at_width = wrapped_at_width && (line_end - line_start) <= 100;
    line_start = line_end + 1;
  }
  check(wrapped_at_width, "the console text is wrapped at the width");
}

// ---- The panel ----

struct Config {
  const char* name;
  int w;
  int h;
  float scale;
};

const Config CONFIGS[] = {
    {"1024x600_ui1.0", 1024, 600, 1.0F},   {"1024x600_ui2.0", 1024, 600, 2.0F},   {"1280x720_ui1.0", 1280, 720, 1.0F},
    {"1920x1080_ui1.0", 1920, 1080, 1.0F}, {"1920x1080_ui2.0", 1920, 1080, 2.0F}, {"3840x2160_ui2.0", 3840, 2160, 2.0F},
    {"3840x2160_ui3.0", 3840, 2160, 3.0F},
};

struct FontCase {
  const char* name;
  FontSelection selection;
};

std::vector<FontCase> font_cases() {
  std::vector<FontCase> fonts = {
      {"scp", FontSelection{FontMode::SourceCodePro, {}}},
      {"inter", FontSelection{FontMode::Inter, {}}},
  };
  if (segoe_ui_available()) {
    fonts.insert(fonts.begin(), FontCase{"segoe", FontSelection{FontMode::SegoeUI, {}}});
  }
  return fonts;
}

void test_behaviour() {
  Canvas canvas(1280, 720);
  HelpPanel panel(canvas.renderer, FontSelection{FontMode::SourceCodePro, {}});
  panel.set_scale(1.0F);

  check(!panel.is_open() && !panel.wants_events(), "closed at first");
  check(!panel.handle_event(key_down(SDLK_SPACE)), "a closed panel takes no event");
  check(panel.tab_count() == static_cast<int>(get_control_sections().size()), "one tab per group");

  panel.open();
  check(panel.is_open() && panel.wants_events() && panel.tab() == 0, "opens on the first tab");
  check(panel.handle_event(key_down(SDLK_SPACE)) && panel.handle_event(key_down(SDLK_z)) && panel.handle_event(key_down(SDLK_c, KMOD_CTRL)), "player keys are consumed while it is open");
  check(!panel.handle_event(key_up(SDLK_z)), "key releases are not consumed");
  check(panel.is_open(), "player keys leave it open");

  panel.handle_event(key_down(SDLK_DOWN));
  check(panel.tab() == 1, "Down selects the next tab");
  panel.handle_event(key_down(SDLK_TAB));
  check(panel.tab() == 2, "Tab selects the next tab");
  panel.handle_event(key_down(SDLK_TAB, KMOD_SHIFT));
  check(panel.tab() == 1, "Shift+Tab selects the previous tab");
  panel.handle_event(key_down(SDLK_UP));
  panel.handle_event(key_down(SDLK_UP));
  check(panel.tab() == panel.tab_count() - 1, "Up wraps from the first tab to the last");
  panel.handle_event(key_down(SDLK_RIGHT));
  check(panel.tab() == 0, "Right wraps from the last tab to the first");
  panel.handle_event(key_down(SDLK_3));
  check(panel.tab() == 2, "the digit 3 selects the third tab");
  panel.handle_event(key_down(SDLK_KP_4));
  check(panel.tab() == 3, "the keypad digit 4 selects the fourth tab");
  panel.handle_event(key_down(SDLK_0));
  check(panel.tab() == 9, "the digit 0 selects the tenth tab");
  panel.handle_event(key_down(SDLK_0));
  check(panel.tab() == 9, "a digit beyond the last tab is not an error");

  // Escape and H close; the tab is remembered.
  panel.select_tab(4);
  panel.handle_event(key_down(SDLK_ESCAPE));
  check(!panel.is_open(), "Escape closes");
  panel.open();
  check(panel.tab() == 4, "the last tab is remembered");
  panel.handle_event(key_down(SDLK_h));
  check(!panel.is_open(), "H closes");
  panel.open();

  // Mouse
  for (int i = 0; i < panel.tab_count(); ++i) {
    panel.select_tab(0);
    const SDL_Rect tab = panel.tab_rect(i);
    check(is_inside(panel.panel_rect(), tab.x + 2, tab.y + 2), "the tab is inside the panel");
    click(panel, tab);
    check(panel.tab() == i && panel.is_open(), "a click selects tab " + std::to_string(i));
  }
  const SDL_Rect content = panel.content_rect();
  check(panel.handle_event(mouse_down(content.x + 40, content.y + 40)) && panel.is_open(), "a click in the table is swallowed and keeps the panel");
  panel.handle_event(mouse_up(content.x + 40, content.y + 40));
  check(panel.is_open(), "...and so is its release");

  click(panel, panel.close_cross_rect());
  check(!panel.is_open(), "the close cross closes");
  panel.open();
  click(panel, panel.close_button_rect());
  check(!panel.is_open(), "the Close button closes");
  panel.open();

  // A click outside closes and is consumed, with its release.
  check(panel.handle_event(mouse_down(3, 3)), "a click outside is consumed");
  check(!panel.is_open(), "a click outside closes");
  check(panel.wants_events(), "the release of that click is still to come");
  check(panel.handle_event(mouse_up(3, 3)), "the release is consumed");
  check(!panel.wants_events(), "then the panel wants nothing");
  check(!panel.handle_event(mouse_up(3, 3)), "a second release passes");
  panel.open();
  check(panel.handle_event(mouse_down(3, 3, SDL_BUTTON_RIGHT)) && !panel.is_open(), "a right click outside closes it too");
  panel.open();

  // No overflow: the wheel is consumed and does not scroll.
  check(panel.handle_event(wheel(-1)), "the wheel is consumed");
  check(panel.scroll_offset() == 0 && panel.max_scroll() == 0, "no scrolling when the table fits");
  panel.close();
}

void test_scrolling() {
  // A very small window: the panel cannot shrink below half scale, so the longest group overflows.
  Canvas canvas(400, 260);
  HelpPanel panel(canvas.renderer, FontSelection{FontMode::SourceCodePro, {}});
  panel.set_scale(1.0F);
  panel.open();
  panel.select_tab(8);
  const int max_scroll = panel.max_scroll();
  check(max_scroll > 0, "the table overflows in a tiny window");
  panel.handle_event(wheel(-1));
  check(panel.scroll_offset() > 0, "the wheel scrolls down");
  panel.handle_event(wheel(1));
  check(panel.scroll_offset() == 0, "the wheel scrolls back up");
  for (int i = 0; i < 100; ++i) {
    panel.handle_event(wheel(-3));
  }
  check(panel.scroll_offset() == max_scroll, "the scroll position stops at the end");
  panel.handle_event(key_down(SDLK_HOME));
  check(panel.scroll_offset() == 0, "Home scrolls to the top");
  panel.handle_event(key_down(SDLK_END));
  check(panel.scroll_offset() == max_scroll, "End scrolls to the bottom");
  panel.handle_event(key_down(SDLK_PAGEUP));
  check(panel.scroll_offset() < max_scroll, "Page up scrolls up");
  panel.handle_event(key_down(SDLK_DOWN));
  check(panel.scroll_offset() == 0, "another tab starts at the top");
  panel.close();
}

// Every group fits without scrolling in every configuration and with every font; the pictures are written when png_dir is given.
void test_fit_and_rendering(const std::string& png_dir) {
  for (const FontCase& font_case : font_cases()) {
    for (const Config& config : CONFIGS) {
      const std::string label = std::string(font_case.name) + " " + config.name;
      Canvas canvas(config.w, config.h);
      check(canvas.renderer != nullptr, "software renderer");
      if (canvas.renderer == nullptr) {
        continue;
      }
      HelpPanel panel(canvas.renderer, font_case.selection);
      panel.set_scale(config.scale);
      panel.open();
      for (int t = 0; t < panel.tab_count(); ++t) {
        panel.select_tab(t);
        paint_background(canvas);
        panel.render();
        const std::string where = label + " tab " + std::to_string(t) + " (" + get_control_sections()[static_cast<size_t>(t)].title + ")";
        const SDL_Rect box = panel.panel_rect();
        check(box.x >= 24 && box.y >= 24 && box.x + box.w <= config.w - 24 && box.y + box.h <= config.h - 24, "panel inside the window margin: " + where);
        check(panel.max_scroll() == 0, "the group fits without scrolling: " + where);
        // The last tab rectangle is inside the tab column (ten tabs at the smallest scale).
        const SDL_Rect last_tab = panel.tab_rect(panel.tab_count() - 1);
        check(last_tab.y + last_tab.h <= box.y + box.h, "every tab is inside the panel: " + where);

        Uint32 pixel = 0;
        SDL_Rect one{box.x + box.w - 6, box.y + box.h / 2, 1, 1};
        SDL_RenderReadPixels(canvas.renderer, &one, SDL_PIXELFORMAT_ARGB8888, &pixel, 4);
        check((pixel & 0x00FFFFFF) == 0x20252b, "panel colour at the right edge: " + where);

        if (!png_dir.empty()) {
          const std::string path = png_dir + "/" + font_case.name + "_" + config.name + "_" + std::to_string(t + 1) + ".png";
          check(write_png(canvas, path), "write " + path);
        }
      }
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
  if (SDL_Init(SDL_INIT_VIDEO) != 0 || TTF_Init() != 0) {
    std::fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
    return EXIT_FAILURE;
  }
  std::string png_dir;
  if (argc > 1) {
    png_dir = argv[1];
  } else if (const char* env = std::getenv("HELP_PANEL_PNG_DIR")) {
    png_dir = env;
  }

  test_controls();
  test_key_chips();
  test_behaviour();
  test_scrolling();
  test_fit_and_rendering(png_dir);

  TTF_Quit();
  SDL_Quit();
  if (failures != 0) {
    std::fprintf(stderr, "test_help_panel: %d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("test_help_panel: all checks passed\n");
  return EXIT_SUCCESS;
}
