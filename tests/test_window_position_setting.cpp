// Tests of the saved "last window position": the text forms and the decision to reuse a saved position at the next start.
#include <iostream>
#include <string>
#include <vector>
#include "window_position_setting.h"

namespace {

using window_position_setting::Rect;
using window_position_setting::SavedPlacement;

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

void check_position(const std::string& text, const bool valid, const int x, const int y) {
  int px = -7;
  int py = -7;
  const bool ok = window_position_setting::parse_position(text, &px, &py);
  check(ok == valid, "parse_position [" + text + "] validity");
  if (valid && ok) {
    check(px == x && py == y, "parse_position [" + text + "] gives " + std::to_string(x) + "," + std::to_string(y));
  } else if (!valid) {
    check(px == -7 && py == -7, "a failed parse of [" + text + "] leaves the outputs alone");
  }
}

void test_text_forms() {
  check_position("100,200", true, 100, 200);
  check_position("  100,200  ", true, 100, 200);
  check_position("-1920,-10", true, -1920, -10);  // a display to the left of or above the primary one
  check_position("+5,0", true, 5, 0);
  check_position("0,0", true, 0, 0);
  check_position("100000,-100000", true, 100000, -100000);
  check_position("", false, 0, 0);
  check_position("100", false, 0, 0);
  check_position("100,", false, 0, 0);
  check_position(",200", false, 0, 0);
  check_position("100 200", false, 0, 0);
  check_position("100, 200", false, 0, 0);
  check_position("100,200,300", false, 0, 0);
  check_position("1.5,2", false, 0, 0);
  check_position("100001,0", false, 0, 0);  // damaged file
  check_position("9999999999,0", false, 0, 0);
  check_position("abc,def", false, 0, 0);
  check(window_position_setting::parse_position("5,6", nullptr, nullptr), "parse_position accepts null outputs");
  check(window_position_setting::format_position(-5, 12) == "-5,12", "format_position");
  int x = 0;
  int y = 0;
  check(window_position_setting::parse_position(window_position_setting::format_position(-1920, 45), &x, &y) && x == -1920 && y == 45, "position round trip");

  Rect r;
  check(window_position_setting::parse_display("0,0,1920x1080", &r) && r == Rect{0, 0, 1920, 1080}, "parse_display");
  check(window_position_setting::parse_display(" -1920,0,1920X1080 ", &r) && r == Rect{-1920, 0, 1920, 1080}, "parse_display with a negative origin and an upper-case X");
  check(!window_position_setting::parse_display("0,0,1920", &r), "a display needs its size");
  check(!window_position_setting::parse_display("0,0,0x1080", &r), "a display has a positive width");
  check(!window_position_setting::parse_display("0,0,1920x-1", &r), "a display has a positive height");
  check(!window_position_setting::parse_display("0,0", &r), "a position is not a display");
  check(!window_position_setting::parse_display("0,0,1920x1080x2", &r), "trailing text is refused");
  check(window_position_setting::format_display({-1920, 0, 1920, 1080}) == "-1920,0,1920x1080", "format_display");
  check(window_position_setting::parse_display(window_position_setting::format_display({10, -20, 800, 600}), &r) && r == Rect{10, -20, 800, 600}, "display round trip");
}

SavedPlacement placement(const int x, const int y, const bool with_display, const Rect& display) {
  SavedPlacement saved;
  saved.position_known = true;
  saved.x = x;
  saved.y = y;
  saved.display_known = with_display;
  saved.display = display;
  return saved;
}

void test_restore_decision() {
  const Rect main_full{0, 0, 1920, 1080};
  const Rect main_usable{0, 0, 1920, 1040};  // a taskbar at the bottom
  const Rect right_full{1920, 0, 1920, 1080};
  const Rect right_usable{1920, 0, 1920, 1080};
  const std::vector<Rect> full = {main_full, right_full};
  const std::vector<Rect> usable = {main_usable, right_usable};

  // A position inside a display is reused, on that display.
  window_position_setting::Restore r = window_position_setting::decide_restore(placement(200, 150, true, main_full), 1280, full, usable);
  check(r.use && r.x == 200 && r.y == 150 && r.display_index == 0, "a window on the first display opens there");
  r = window_position_setting::decide_restore(placement(2200, 100, true, right_full), 1280, full, usable);
  check(r.use && r.x == 2200 && r.y == 100 && r.display_index == 1, "a window on the second display opens there");

  // Nothing saved: not used.
  SavedPlacement none;
  check(!window_position_setting::decide_restore(none, 1280, full, usable).use, "no saved position: not used");
  check(!window_position_setting::decide_restore(placement(200, 150, false, Rect{}), 1280, {}, {}).use, "no display at all: not used");

  // The title bar must be reachable.
  check(!window_position_setting::decide_restore(placement(200, 5000, false, Rect{}), 1280, full, usable).use, "far below every display: not used");
  check(!window_position_setting::decide_restore(placement(200, 10, false, Rect{}), 1280, full, usable).use, "a title bar above the top edge of the display: not used");
  check(!window_position_setting::decide_restore(placement(-3000, 200, false, Rect{}), 1280, full, usable).use, "far to the left of every display: not used");
  check(!window_position_setting::decide_restore(placement(7000, 200, false, Rect{}), 1280, full, usable).use, "far to the right of every display: not used");
  check(window_position_setting::decide_restore(placement(200, window_position_setting::kTitleBarHeight, false, Rect{}), 1280, full, usable).use, "a title bar flush with the top edge is fully visible");
  // The title bar lies under the taskbar (usable bounds end at y = 1040): unreachable.
  check(!window_position_setting::decide_restore(placement(200, 1060, false, Rect{}), 1280, full, usable).use, "a title bar under the taskbar: not used");
  // Mostly off the left edge: 100 of the 128 columns that must show are missing.
  check(!window_position_setting::decide_restore(placement(-1200, 200, false, Rect{}), 1280, full, usable).use, "only 80 columns of the title bar on screen: not used");
  check(window_position_setting::decide_restore(placement(-1100, 200, false, Rect{}), 1280, full, usable).use, "180 columns of the title bar on screen: used");
  // A window narrower than the minimum visible width must show all of its width.
  check(window_position_setting::decide_restore(placement(1900, 200, false, Rect{}), 20, full, usable).use, "a narrow window fully on the first display: used");

  // A window straddling two displays belongs to the one that shows more of its title bar.
  r = window_position_setting::decide_restore(placement(1500, 200, false, Rect{}), 1280, full, usable);
  check(r.use && r.display_index == 1, "860 of 1280 columns on the second display: second display");
  r = window_position_setting::decide_restore(placement(1000, 200, false, Rect{}), 1280, full, usable);
  check(r.use && r.display_index == 0, "straddling, mostly on the first display");
  r = window_position_setting::decide_restore(placement(1700, 200, false, Rect{}), 1280, full, usable);
  check(r.use && r.display_index == 1, "straddling, mostly on the second display");

  // The saved display bounds: the monitor layout must still hold them.
  check(!window_position_setting::decide_restore(placement(200, 150, true, right_full), 1280, {main_full}, {main_usable}).use, "the saved display is gone (a single monitor now): not used");
  check(!window_position_setting::decide_restore(placement(200, 150, true, Rect{0, 0, 2560, 1440}), 1280, full, usable).use, "the saved display has other bounds now (resolution change): not used");
  check(window_position_setting::decide_restore(placement(2200, 150, true, right_full), 1280, full, usable).use, "the saved display is still there");
  // Without the display bounds (a file edited by hand), only the visibility counts.
  check(window_position_setting::decide_restore(placement(2200, 150, false, Rect{}), 1280, {main_full}, {main_usable}).use == false, "the position is not on the only display: not used");

  // A saved position on a display that is now at another place but holds the same bounds is judged by the title bar only.
  const std::vector<Rect> moved_full = {{0, 0, 1920, 1080}, {-1920, 0, 1920, 1080}};
  const std::vector<Rect> moved_usable = moved_full;
  check(!window_position_setting::decide_restore(placement(2200, 150, true, right_full), 1280, moved_full, moved_usable).use, "the second display moved to the left: the old place is not on any display");
}

void test_nudge() {
  const Rect usable{0, 0, 1920, 1040};
  int x = 100;
  int y = 100;
  check(!window_position_setting::nudge_into_bounds(&x, &y, 800, 600, usable) && x == 100 && y == 100, "a window inside the display stays");
  x = 1500;
  y = 800;
  check(window_position_setting::nudge_into_bounds(&x, &y, 800, 600, usable) && x == 1120 && y == 440, "a window sticking out at the bottom right is moved back in");
  x = -200;
  y = 3;
  check(window_position_setting::nudge_into_bounds(&x, &y, 800, 600, usable) && x == 0 && y == window_position_setting::kTitleBarHeight, "a window sticking out at the top left is moved in, its title bar included");
  x = 300;
  y = 300;
  check(window_position_setting::nudge_into_bounds(&x, &y, 3000, 2000, usable) && x == 0 && y == window_position_setting::kTitleBarHeight, "a window larger than the display is aligned to the top-left");
  const Rect second{1920, 100, 1280, 720};
  x = 1900;
  y = 150;
  check(window_position_setting::nudge_into_bounds(&x, &y, 600, 400, second) && x == 1920 && y == 150, "the bounds of another display are honoured");
}

}  // namespace

int main() {
  test_text_forms();
  test_restore_decision();
  test_nudge();
  if (failures != 0) {
    std::cerr << "test_window_position_setting: " << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_window_position_setting: all checks passed" << std::endl;
  return 0;
}
