// Tests of the saved "last window size": the "<W>x<H>" text and the clamping of a size to a display.
#include <iostream>
#include <string>
#include "window_size_setting.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

void check_parse(const std::string& text, const bool valid, const int width, const int height) {
  int w = -1;
  int h = -1;
  const bool ok = window_size_setting::parse(text, &w, &h);
  check(ok == valid, "parse [" + text + "] validity");
  if (valid && ok) {
    check(w == width && h == height, "parse [" + text + "] gives " + std::to_string(width) + "x" + std::to_string(height) + ", got " + std::to_string(w) + "x" + std::to_string(h));
  } else if (!valid) {
    check(w == -1 && h == -1, "a failed parse of [" + text + "] leaves the outputs alone");
  }
}

void test_parse() {
  check_parse("1280x720", true, 1280, 720);
  check_parse("  1280x720  ", true, 1280, 720);
  check_parse("1280X720", true, 1280, 720);
  check_parse("4x4", true, 4, 4);
  check_parse("32768x32768", true, 32768, 32768);
  check_parse("007x0010", true, 7, 10);
  check_parse("", false, 0, 0);
  check_parse("x", false, 0, 0);
  check_parse("1280x", false, 0, 0);
  check_parse("x720", false, 0, 0);
  check_parse("1280", false, 0, 0);
  check_parse("1280 x 720", false, 0, 0);
  check_parse("1280x720x2", false, 0, 0);
  check_parse("-1280x720", false, 0, 0);
  check_parse("1280x-720", false, 0, 0);
  check_parse("12.5x720", false, 0, 0);
  check_parse("abcxdef", false, 0, 0);
  check_parse("1280x720px", false, 0, 0);
  check_parse("3x720", false, 0, 0);      // below the smallest window
  check_parse("1280x3", false, 0, 0);
  check_parse("0x0", false, 0, 0);
  check_parse("32769x720", false, 0, 0);  // damaged file
  check_parse("99999999999x720", false, 0, 0);

  check(window_size_setting::parse("640x480", nullptr, nullptr), "parse accepts null outputs");
  check(window_size_setting::format(1920, 1080) == "1920x1080", "format");
  int w = 0;
  int h = 0;
  check(window_size_setting::parse(window_size_setting::format(1366, 768), &w, &h) && w == 1366 && h == 768, "format then parse round trip");
}

void check_clamp(int w, int h, const int max_w, const int max_h, const bool changed, const int expect_w, const int expect_h, const std::string& what) {
  const bool result = window_size_setting::clamp_to_bounds(&w, &h, max_w, max_h, 4, 4);
  check(result == changed, what + ": changed flag");
  check(w == expect_w && h == expect_h, what + ": expected " + std::to_string(expect_w) + "x" + std::to_string(expect_h) + ", got " + std::to_string(w) + "x" + std::to_string(h));
}

void test_clamp() {
  check_clamp(1280, 720, 1910, 1040, false, 1280, 720, "a size that fits stays");
  check_clamp(1910, 1040, 1910, 1040, false, 1910, 1040, "a size equal to the limit stays");
  check_clamp(3840, 2160, 1910, 1040, true, 1848, 1040, "4K shrinks to the height limit, keeping its ratio");
  check_clamp(2560, 1440, 2560, 1000, true, 1777, 1000, "only the height too large: the width follows");
  check_clamp(4000, 600, 1910, 1040, true, 1910, 286, "only the width too large: the height follows");
  check_clamp(1500, 1500, 1000, 800, true, 800, 800, "a square size limited by the height");
  check_clamp(10, 10, 1910, 1040, false, 10, 10, "a small size stays");
  check_clamp(1280, 720, 2, 2, true, 4, 4, "a display smaller than the minimum gives the minimum");
  check_clamp(1280, 720, 1000, 3, true, 7, 4, "never below the minimum height (the ratio is kept as far as the minimum allows)");
  check_clamp(30000, 8, 1000, 1000, true, 1000, 4, "a very wide size keeps at least the minimum height");

  // The shrunk size always fits the limits, for a sweep of sizes.
  bool all_fit = true;
  for (int w = 100; w <= 7680; w += 137) {
    for (int h = 100; h <= 4320; h += 211) {
      int cw = w;
      int ch = h;
      window_size_setting::clamp_to_bounds(&cw, &ch, 1910, 1040, 4, 4);
      all_fit = all_fit && cw <= 1910 && ch <= 1040 && cw >= 4 && ch >= 4;
    }
  }
  check(all_fit, "every clamped size fits in the limits");
}

}  // namespace

int main() {
  test_parse();
  test_clamp();
  if (failures != 0) {
    std::cerr << "test_window_size_setting: " << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_window_size_setting: all checks passed" << std::endl;
  return 0;
}
