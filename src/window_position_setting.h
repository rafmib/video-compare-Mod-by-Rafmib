#pragma once
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

// The "last window position" setting: where the window was when the program quit, kept in the settings file next to the last size, and
// the decision to reuse it at the next start. Pure functions, no SDL.
//
// Coordinates are the ones SDL uses for window positions and display bounds (SDL_GetWindowPosition, SDL_GetDisplayBounds): desktop
// coordinates, the same space for both, so no drawable-pixel conversion is involved (unlike the saved size, which counts drawable pixels
// with high-DPI mode). A position is the top-left corner of the client area, the point SDL_CreateWindow takes: the title bar lies above it.
namespace window_position_setting {

constexpr int kMaxCoordinate = 100000;        // anything farther from 0 is a damaged file
constexpr int kTitleBarHeight = 32;           // the band above the client area that has to stay reachable
constexpr int kMinVisibleWidth = 128;         // the title bar must show at least this much (or its whole width when the window is narrower)
constexpr int kMinVisibleHeight = 16;         // ... and at least this many rows of the title bar band

struct Rect {
  int x{0};
  int y{0};
  int w{0};
  int h{0};
};

inline bool operator==(const Rect& a, const Rect& b) {
  return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

// What the settings file holds. position_known: "last-window-position" is a valid "<X>,<Y>". display_known: "last-window-display" is a
// valid "<X>,<Y>,<W>x<H>", the bounds of the display the window was on.
struct SavedPlacement {
  bool position_known{false};
  int x{0};
  int y{0};
  bool display_known{false};
  Rect display;
};

namespace detail {

// Reads an optionally signed integer of at most 6 digits at text[*pos], then moves *pos after it.
inline bool read_int(const std::string& text, size_t* pos, int* value) {
  size_t i = *pos;
  bool negative = false;
  if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
    negative = text[i] == '-';
    ++i;
  }
  long number = 0;
  int digits = 0;
  while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
    number = number * 10 + (text[i] - '0');
    if (++digits > 6) {
      return false;
    }
    ++i;
  }
  if (digits == 0) {
    return false;
  }
  *value = static_cast<int>(negative ? -number : number);
  *pos = i;
  return true;
}

inline std::string trimmed(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  return text.substr(begin, end - begin);
}

inline bool expect(const std::string& text, size_t* pos, const char ch) {
  if (*pos < text.size() && text[*pos] == ch) {
    ++*pos;
    return true;
  }
  return false;
}

}  // namespace detail

// Strictly "<X>,<Y>" (signed integers; spaces around the whole text are ignored), both within +-kMaxCoordinate.
inline bool parse_position(const std::string& text, int* x, int* y) {
  const std::string t = detail::trimmed(text);
  size_t pos = 0;
  int px = 0;
  int py = 0;
  if (!detail::read_int(t, &pos, &px) || !detail::expect(t, &pos, ',') || !detail::read_int(t, &pos, &py) || pos != t.size()) {
    return false;
  }
  if (std::abs(px) > kMaxCoordinate || std::abs(py) > kMaxCoordinate) {
    return false;
  }
  if (x != nullptr) {
    *x = px;
  }
  if (y != nullptr) {
    *y = py;
  }
  return true;
}

inline std::string format_position(const int x, const int y) {
  return std::to_string(x) + "," + std::to_string(y);
}

// Strictly "<X>,<Y>,<W>x<H>" (the bounds of a display): W and H positive.
inline bool parse_display(const std::string& text, Rect* rect) {
  const std::string t = detail::trimmed(text);
  size_t pos = 0;
  Rect r;
  if (!detail::read_int(t, &pos, &r.x) || !detail::expect(t, &pos, ',') || !detail::read_int(t, &pos, &r.y) || !detail::expect(t, &pos, ',') || !detail::read_int(t, &pos, &r.w) ||
      !(detail::expect(t, &pos, 'x') || detail::expect(t, &pos, 'X')) || !detail::read_int(t, &pos, &r.h) || pos != t.size()) {
    return false;
  }
  if (r.w <= 0 || r.h <= 0 || std::abs(r.x) > kMaxCoordinate || std::abs(r.y) > kMaxCoordinate) {
    return false;
  }
  if (rect != nullptr) {
    *rect = r;
  }
  return true;
}

inline std::string format_display(const Rect& rect) {
  return std::to_string(rect.x) + "," + std::to_string(rect.y) + "," + std::to_string(rect.w) + "x" + std::to_string(rect.h);
}

inline long long overlap_area(const Rect& a, const Rect& b) {
  const int left = std::max(a.x, b.x);
  const int top = std::max(a.y, b.y);
  const int right = std::min(a.x + a.w, b.x + b.w);
  const int bottom = std::min(a.y + a.h, b.y + b.h);
  if (right <= left || bottom <= top) {
    return 0;
  }
  return static_cast<long long>(right - left) * static_cast<long long>(bottom - top);
}

// The display of the list the saved window belongs to: the one that shows most of the title bar band. -1 when no display shows enough of
// it for the window to be grabbed: at least min(window_width, kMinVisibleWidth) columns and kMinVisibleHeight rows of the band, inside
// one display. usable holds the usable bounds of each connected display (the taskbar excluded), in the order of SDL's display indices.
inline int visible_display_index(const int x, const int y, const int window_width, const std::vector<Rect>& usable) {
  const Rect band{x, y - kTitleBarHeight, std::max(1, window_width), kTitleBarHeight};
  const int need_w = std::min(std::max(1, window_width), kMinVisibleWidth);
  int best = -1;
  long long best_area = 0;
  for (size_t i = 0; i < usable.size(); ++i) {
    const int left = std::max(band.x, usable[i].x);
    const int right = std::min(band.x + band.w, usable[i].x + usable[i].w);
    const int top = std::max(band.y, usable[i].y);
    const int bottom = std::min(band.y + band.h, usable[i].y + usable[i].h);
    if (right - left < need_w || bottom - top < kMinVisibleHeight) {
      continue;
    }
    const long long area = overlap_area(band, usable[i]);
    if (area > best_area) {
      best_area = area;
      best = static_cast<int>(i);
    }
  }
  return best;
}

struct Restore {
  bool use{false};     // open the window at (x, y) on display display_index
  int x{0};
  int y{0};
  int display_index{-1};
};

// Whether the saved position is reused at start. The window_width is the saved width (only used to size the visible part test).
//  - no saved position: not used;
//  - the saved display bounds (when present) are not among the connected displays any more: the monitor layout changed, not used;
//  - the title bar band is not visible enough on any display: not used (the caller falls back to the display under the cursor, centred).
// full_bounds: bounds of each connected display; usable: their usable bounds (same order).
inline Restore decide_restore(const SavedPlacement& saved, const int window_width, const std::vector<Rect>& full_bounds, const std::vector<Rect>& usable) {
  Restore result;
  if (!saved.position_known || usable.empty()) {
    return result;
  }
  if (saved.display_known && std::find(full_bounds.begin(), full_bounds.end(), saved.display) == full_bounds.end()) {
    return result;
  }
  const int index = visible_display_index(saved.x, saved.y, window_width, usable);
  if (index < 0) {
    return result;
  }
  result.use = true;
  result.x = saved.x;
  result.y = saved.y;
  result.display_index = index;
  return result;
}

// Moves a window (client area x, y, size w x h, title bar above) that sticks out of the usable bounds back inside, when it fits; a window
// larger than the bounds on an axis is aligned to the top-left on that axis. Returns true when the position changed.
inline bool nudge_into_bounds(int* x, int* y, const int w, const int h, const Rect& usable) {
  const int old_x = *x;
  const int old_y = *y;
  if (w >= usable.w || *x < usable.x) {
    *x = usable.x;
  } else if (*x + w > usable.x + usable.w) {
    *x = usable.x + usable.w - w;
  }
  const int min_y = usable.y + kTitleBarHeight;
  if (h + kTitleBarHeight >= usable.h || *y < min_y) {
    *y = min_y;
  } else if (*y + h > usable.y + usable.h) {
    *y = usable.y + usable.h - h;
  }
  return *x != old_x || *y != old_y;
}

}  // namespace window_position_setting
