// Tests of the display-dependent start-up defaults: the UI scale setting ("auto" or a number), the automatic scale from a display DPI,
// and the choice of the display the window opens on (the one under the mouse cursor).
#include <cmath>
#include <iostream>
#include <string>
#include <vector>
#include "display_scale.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

bool near(const float a, const float b) {
  return std::fabs(a - b) < 1e-4F;
}

void check_ui_scale_text(const std::string& text, const bool valid, const bool automatic, const float value) {
  display_scale::UiScaleSetting setting{false, -1.0F};
  const bool ok = display_scale::parse_ui_scale(text, &setting);
  check(ok == valid, "parse [" + text + "] validity");
  if (valid && ok) {
    check(setting.automatic == automatic, "parse [" + text + "] automatic flag");
    if (!automatic) {
      check(near(setting.value, value), "parse [" + text + "] value " + std::to_string(value) + ", got " + std::to_string(setting.value));
    }
  } else if (!valid) {
    check(!setting.automatic && near(setting.value, -1.0F), "a failed parse of [" + text + "] leaves the output alone");
  }
}

void test_ui_scale_text() {
  check_ui_scale_text("auto", true, true, 0.0F);
  check_ui_scale_text("AUTO", true, true, 0.0F);
  check_ui_scale_text("  Auto ", true, true, 0.0F);
  check_ui_scale_text("1", true, false, 1.0F);
  check_ui_scale_text("1.5", true, false, 1.5F);
  check_ui_scale_text("1.25", true, false, 1.25F);
  check_ui_scale_text(".75", true, false, 0.75F);
  check_ui_scale_text("2.00", true, false, 2.0F);
  check_ui_scale_text("0.1", true, false, 0.1F);
  check_ui_scale_text("10", true, false, 10.0F);
  check_ui_scale_text("", false, false, 0.0F);
  check_ui_scale_text(" ", false, false, 0.0F);
  check_ui_scale_text("auto2", false, false, 0.0F);
  check_ui_scale_text("0", false, false, 0.0F);
  check_ui_scale_text("0.05", false, false, 0.0F);
  check_ui_scale_text("10.5", false, false, 0.0F);
  check_ui_scale_text("-1", false, false, 0.0F);
  check_ui_scale_text("1.2.3", false, false, 0.0F);
  check_ui_scale_text("1e2", false, false, 0.0F);
  check_ui_scale_text("1.5x", false, false, 0.0F);
  check_ui_scale_text("nan", false, false, 0.0F);
  check_ui_scale_text(".", false, false, 0.0F);
  // A null output only validates.
  check(display_scale::parse_ui_scale("auto", nullptr) && display_scale::parse_ui_scale("1.5", nullptr) && !display_scale::parse_ui_scale("x", nullptr), "parsing without an output");
  // A default-constructed setting is automatic.
  const display_scale::UiScaleSetting fresh;
  check(fresh.automatic, "the UI scale is automatic by default");
}

void test_scale_from_dpi() {
  // Windows scaling steps: 100 %, 125 %, 150 %, 175 %, 200 %, 225 %, 250 %, 300 %.
  check(near(display_scale::ui_scale_from_dpi(96.0F), 1.0F), "96 dpi is 1.0");
  check(near(display_scale::ui_scale_from_dpi(120.0F), 1.25F), "120 dpi is 1.25");
  check(near(display_scale::ui_scale_from_dpi(144.0F), 1.5F), "144 dpi is 1.5");
  check(near(display_scale::ui_scale_from_dpi(168.0F), 1.75F), "168 dpi is 1.75");
  check(near(display_scale::ui_scale_from_dpi(192.0F), 2.0F), "192 dpi is 2.0");
  check(near(display_scale::ui_scale_from_dpi(288.0F), 3.0F), "288 dpi is 3.0");
  check(near(display_scale::ui_scale_from_dpi(480.0F), 4.0F), "500 % is capped at 4.0");
  check(near(display_scale::ui_scale_from_dpi(1000.0F), 4.0F), "a huge DPI is capped at 4.0");
  check(near(display_scale::ui_scale_from_dpi(72.0F), 1.0F), "a DPI below 96 gives 1.0");
  check(near(display_scale::ui_scale_from_dpi(0.0F), 1.0F), "an unknown DPI gives 1.0");
  check(near(display_scale::ui_scale_from_dpi(-5.0F), 1.0F), "a negative DPI gives 1.0");

  // Automatic: only a process that does its own DPI scaling follows the DPI.
  check(near(display_scale::auto_ui_scale(true, 144.0F), 1.5F), "auto follows the DPI of a DPI aware process");
  check(near(display_scale::auto_ui_scale(false, 144.0F), 1.0F), "auto stays 1.0 when the system scales the window");
  check(near(display_scale::auto_ui_scale(true, 0.0F), 1.0F), "auto is 1.0 when the DPI is unknown");

  // The three DPI values SDL reports.
  check(near(display_scale::effective_dpi(144.0F, 144.0F, 100.0F), 144.0F), "horizontal and vertical DPI win");
  check(near(display_scale::effective_dpi(140.0F, 148.0F, 0.0F), 144.0F), "horizontal and vertical DPI are averaged");
  check(near(display_scale::effective_dpi(0.0F, 144.0F, 120.0F), 120.0F), "the diagonal DPI is used when one axis is unknown");
  check(near(display_scale::effective_dpi(0.0F, 0.0F, 0.0F), 0.0F), "no DPI at all gives 0");
}

void test_display_choice() {
  using display_scale::DisplayRect;
  // The owner's layout: a 4K monitor at the left, the primary 1080p monitor on the right, a third monitor above the primary.
  const std::vector<DisplayRect> displays = {{0, 0, 3840, 2160}, {3840, 0, 1920, 1080}, {3840, -1080, 1920, 1080}};

  check(display_scale::display_at_point(displays, 100, 100) == 0, "a point inside the first display");
  check(display_scale::display_at_point(displays, 3839, 2159) == 0, "the last pixel of the first display");
  check(display_scale::display_at_point(displays, 3840, 0) == 1, "the first pixel of the second display");
  check(display_scale::display_at_point(displays, 4000, -10) == 2, "a point above the second display is in the third");
  check(display_scale::display_at_point(displays, 5760, 0) == -1, "just beyond the right edge is on no display");
  check(display_scale::display_at_point(displays, -1, 0) == -1, "left of the first display is on no display");
  check(display_scale::display_at_point(displays, 3000, 2160) == -1, "below the first display is on no display");
  check(display_scale::display_at_point({}, 0, 0) == -1, "no displays");
  check(display_scale::display_at_point({{0, 0, 0, 0}}, 0, 0) == -1, "a display with no size never matches");

  // No -n: the display under the cursor.
  check(display_scale::choose_display_number(-1, displays, true, 200, 300) == 0, "the cursor on the 4K monitor opens there");
  check(display_scale::choose_display_number(-1, displays, true, 4500, 500) == 1, "the cursor on the primary monitor opens there");
  check(display_scale::choose_display_number(-1, displays, true, 4500, -500) == 2, "the cursor on the third monitor opens there");
  // The primary display (index 0 in SDL) when the cursor is nowhere or unknown.
  check(display_scale::choose_display_number(-1, displays, true, 9999, 9999) == 0, "a cursor on no display falls back to the primary display");
  check(display_scale::choose_display_number(-1, displays, false, 4500, 500) == 0, "an unknown cursor falls back to the primary display");
  check(display_scale::choose_display_number(-1, {}, true, 10, 10) == 0, "no display list falls back to the primary display");
  // An explicit -n always wins, wherever the cursor is, and is not validated here (SDL reports a bad number later).
  check(display_scale::choose_display_number(0, displays, true, 4500, 500) == 0, "-n 0 wins over the cursor");
  check(display_scale::choose_display_number(2, displays, true, 200, 300) == 2, "-n 2 wins over the cursor");
  check(display_scale::choose_display_number(7, displays, true, 200, 300) == 7, "an out of range -n is passed through");
}

void test_defaults() {
#ifdef _WIN32
  check(display_scale::kHighDpiByDefault, "high DPI mode is on by default on Windows");
#else
  check(!display_scale::kHighDpiByDefault, "high DPI mode is off by default elsewhere");
#endif
}

}  // namespace

int main() {
  test_ui_scale_text();
  test_scale_from_dpi();
  test_display_choice();
  test_defaults();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_display_scale: all checks passed" << std::endl;
  return 0;
}
