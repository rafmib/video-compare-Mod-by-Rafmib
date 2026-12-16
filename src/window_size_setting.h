#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

// The "last window size" setting: the text "<W>x<H>" kept in the settings file, in the same units as --window-size, and the clamping of
// a saved size to the display it opens on. Pure functions, no SDL.
namespace window_size_setting {

constexpr int kMinDimension = 4;       // the smallest window dimension the program accepts
constexpr int kMaxDimension = 32768;   // anything larger is a damaged file, not a window

// Strictly "<digits>x<digits>" (an upper-case X is accepted, spaces around the whole text are ignored), both dimensions between
// kMinDimension and kMaxDimension. Returns false and leaves the outputs alone otherwise.
inline bool parse(const std::string& text, int* width, int* height) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  long values[2] = {0, 0};
  int index = 0;
  int digits = 0;
  for (size_t i = begin; i < end; ++i) {
    const char ch = text[i];
    if (ch >= '0' && ch <= '9') {
      values[index] = values[index] * 10 + (ch - '0');
      if (++digits > 6) {
        return false;
      }
    } else if ((ch == 'x' || ch == 'X') && index == 0 && digits > 0) {
      index = 1;
      digits = 0;
    } else {
      return false;
    }
  }
  if (index != 1 || digits == 0) {
    return false;
  }
  if (values[0] < kMinDimension || values[0] > kMaxDimension || values[1] < kMinDimension || values[1] > kMaxDimension) {
    return false;
  }
  if (width != nullptr) {
    *width = static_cast<int>(values[0]);
  }
  if (height != nullptr) {
    *height = static_cast<int>(values[1]);
  }
  return true;
}

inline std::string format(const int width, const int height) {
  return std::to_string(width) + "x" + std::to_string(height);
}

// Shrinks a size that does not fit in max_width x max_height, keeping its aspect ratio, and never below min_width x min_height.
// A size that already fits is left alone. Returns true when the size was changed.
inline bool clamp_to_bounds(int* width, int* height, const int max_width, const int max_height, const int min_width, const int min_height) {
  const int original_width = *width;
  const int original_height = *height;
  const int limit_w = std::max(max_width, min_width);
  const int limit_h = std::max(max_height, min_height);
  if (*width > limit_w || *height > limit_h) {
    const double factor = std::min(static_cast<double>(limit_w) / static_cast<double>(*width), static_cast<double>(limit_h) / static_cast<double>(*height));
    *width = std::min(limit_w, static_cast<int>(std::floor(static_cast<double>(*width) * factor)));
    *height = std::min(limit_h, static_cast<int>(std::floor(static_cast<double>(*height) * factor)));
  }
  *width = std::max(*width, min_width);
  *height = std::max(*height, min_height);
  return *width != original_width || *height != original_height;
}

}  // namespace window_size_setting
