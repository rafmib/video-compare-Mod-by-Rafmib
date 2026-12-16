#pragma once
#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

// Pure helpers for the three start-up defaults that depend on the display: high-DPI mode, the UI scale ("auto" follows the display
// DPI) and the display the window opens on (the one under the mouse cursor). No SDL here, so the rules are unit-tested with plain numbers.
namespace display_scale {

// Windows needs the process to declare itself per-monitor DPI aware, or the system bitmap-stretches the window (blurry text) and every
// monitor looks like 100 %. Elsewhere the DPI estimate used for the first window size is a guess, so high-DPI mode stays opt-in (-d).
#ifdef _WIN32
constexpr bool kHighDpiByDefault = true;
#else
constexpr bool kHighDpiByDefault = false;
#endif

constexpr float kReferenceDpi = 96.0F;
constexpr float kMinAutoUiScale = 1.0F;
constexpr float kMaxAutoUiScale = 4.0F;
constexpr float kMinFixedUiScale = 0.1F;
constexpr float kMaxFixedUiScale = 10.0F;

// --ui-scale and the "ui-scale" key: "auto" (follow the display DPI) or a fixed multiplier.
struct UiScaleSetting {
  bool automatic{true};
  float value{1.0F};  // the multiplier when not automatic
};

inline std::string trimmed_lower(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  std::string result = text.substr(begin, end - begin);
  for (char& ch : result) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return result;
}

// "auto" in any case, or a whole decimal number in [0.1, 10] ("1.5", ".75", "2"). Nothing else (no exponent, no trailing text).
inline bool parse_ui_scale(const std::string& text, UiScaleSetting* out) {
  const std::string t = trimmed_lower(text);
  if (t.empty()) {
    return false;
  }
  if (t == "auto") {
    if (out != nullptr) {
      *out = UiScaleSetting{true, 1.0F};
    }
    return true;
  }
  int digits = 0;
  int dots = 0;
  for (const char ch : t) {
    if (ch == '.') {
      ++dots;
    } else if (std::isdigit(static_cast<unsigned char>(ch)) != 0) {
      ++digits;
    } else {
      return false;
    }
  }
  if (digits == 0 || dots > 1) {
    return false;
  }
  const double value = std::strtod(t.c_str(), nullptr);
  if (!(value >= static_cast<double>(kMinFixedUiScale) - 1e-6 && value <= static_cast<double>(kMaxFixedUiScale) + 1e-6)) {
    return false;
  }
  if (out != nullptr) {
    *out = UiScaleSetting{false, static_cast<float>(value)};
  }
  return true;
}

// The UI scale for a display whose effective DPI is dpi (Windows: 96 at 100 %, 144 at 150 %, 192 at 200 %). Unknown or below 96 gives 1.
inline float ui_scale_from_dpi(const float dpi) {
  if (!(dpi > 0.0F)) {
    return 1.0F;
  }
  return std::min(kMaxAutoUiScale, std::max(kMinAutoUiScale, dpi / kReferenceDpi));
}

// What "auto" means. dpi_aware: the process does its own DPI scaling (Windows with high-DPI mode on, other desktops that report a
// DPI); a process the system scales for (Windows without high-DPI mode, macOS points) already looks right at 1.0.
inline float auto_ui_scale(const bool dpi_aware, const float dpi) {
  return dpi_aware ? ui_scale_from_dpi(dpi) : 1.0F;
}

// The effective DPI from the three values SDL reports; horizontal and vertical are averaged when both are known. 0 when none is.
inline float effective_dpi(const float horizontal, const float vertical, const float diagonal) {
  if (horizontal > 0.0F && vertical > 0.0F) {
    return (horizontal + vertical) * 0.5F;
  }
  if (diagonal > 0.0F) {
    return diagonal;
  }
  return 0.0F;
}

struct DisplayRect {
  int x{0};
  int y{0};
  int w{0};
  int h{0};
};

// The index of the display that contains the point; -1 when none does.
inline int display_at_point(const std::vector<DisplayRect>& displays, const int x, const int y) {
  for (size_t i = 0; i < displays.size(); ++i) {
    const DisplayRect& r = displays[i];
    if (r.w > 0 && r.h > 0 && x >= r.x && y >= r.y && static_cast<long long>(x) < static_cast<long long>(r.x) + r.w && static_cast<long long>(y) < static_cast<long long>(r.y) + r.h) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

// The display the main window opens on. An explicit number (-n, 0 or more) always wins and is not checked here. Without one, the display
// under the mouse cursor; the primary display (index 0) when the cursor position is unknown or lies on no display.
inline int choose_display_number(const int requested, const std::vector<DisplayRect>& displays, const bool cursor_known, const int cursor_x, const int cursor_y) {
  if (requested >= 0) {
    return requested;
  }
  if (cursor_known) {
    const int found = display_at_point(displays, cursor_x, cursor_y);
    if (found >= 0) {
      return found;
    }
  }
  return 0;
}

}  // namespace display_scale
