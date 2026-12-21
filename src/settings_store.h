#pragma once
#include <set>
#include <string>
#include <vector>
#include "window_position_setting.h"

// How a key of the settings file becomes command-line tokens.
enum class SettingsKeyKind {
  Value,         // "key = value" becomes "--option value"
  Flag,          // on becomes "--option", off becomes nothing
  NegativeFlag,  // stored positively: on becomes nothing, off becomes "--option" (a flag such as --no-dither)
};

struct SettingsKeySpec {
  const char* key;            // spelling in the settings file (lower case)
  const char* option;         // long option it maps to, with the leading "--"
  SettingsKeyKind kind;
  const char* ignored_value;  // Value kind only: this value writes no tokens (for example "none" for hwaccel); may be nullptr
};

// The table of every key that becomes command-line tokens, in the order the tokens are produced.
// Keys that are not in it (for example the explorer-* keys of the Explorer menu) are kept in the file but never turned into tokens.
const std::vector<SettingsKeySpec>& settings_keys();

// Quotes one token so tokenize_command_line_options() reads it back unchanged (used when the settings are written as an options file).
std::string quote_options_file_token(const std::string& token);

// The folder that holds a settings file path (its text up to the last separator); empty when the path has no folder part.
std::string settings_parent_folder(const std::string& path);

// How the window size is chosen at start. Keys: "window-size-at-start" (default, fit or last); a file written by an older build has
// only the flag "window-fit-display", which still reads as fit. With neither key the choice is Last (the size and position of the previous
// run; a first run has none saved and opens like Default). "last-window-size" ("<W>x<H>", the units of --window-size) holds the
// size saved when the program quit, and is used only in the last mode. "last-window-size-high-dpi" (on or off) says which units that
// size is in: drawable pixels with high-DPI mode, window units without it. A size saved without the tag (an older build) counts as off.
// "last-window-position" ("<X>,<Y>", SDL desktop coordinates of the window's client area) and "last-window-display" ("<X>,<Y>,<W>x<H>", the
// bounds of the display it was on) are saved with the size and used in the same last mode; see window_position_setting.h.
enum class WindowSizeMode { Default, Fit, Last };
const char* window_size_mode_text(WindowSizeMode mode);  // "default", "fit" or "last"

// The settings file: a list of "key = value" lines; blank lines and lines starting with '#' are ignored when reading.
// The store keeps every line it read, so saving preserves comments and unknown keys.
class SettingsStore {
 public:
  // %APPDATA%\video-compare\settings.ini on Windows, $XDG_CONFIG_HOME/video-compare/settings.ini or ~/.config/video-compare/settings.ini elsewhere.
  // Empty when no folder can be found. The environment variable VIDEO_COMPARE_SETTINGS_PATH, when set, replaces it (tests).
  static std::string default_path();

  // Reads the file and remembers the path for save(). A missing file is not an error (returns true, loaded() stays false);
  // false means the file exists but cannot be read (see last_error()).
  bool load(const std::string& path);

  bool get(const std::string& key, std::string* value) const;  // the last line with that key wins
  void set(const std::string& key, const std::string& value);  // updates that line or appends a new one; keys are lower-cased
  void erase(const std::string& key);                          // removes every line with that key (back to the built-in default)

  // Removes every setting (every "key = value" line, and any malformed line) and keeps the comments and blank lines. The keys that start
  // with "explorer-" stay: they describe the Explorer menu registration, which "reset all settings" must not touch.
  void clear_settings();

  // The window size choice: window-size-at-start when it holds a known value, else the old window-fit-display flag, else Default.
  WindowSizeMode window_size_mode() const;
  // The saved last-window-size; false when the key is missing or is not a valid "<W>x<H>".
  bool last_window_size(int* width, int* height) const;
  // True when to_command_line_tokens(skip_keys) will write --window-size from the saved last size (Last mode, valid size, not skipped).
  bool last_window_size_applies(const std::set<std::string>& skip_keys = {}) const;
  // True when the saved last-window-size was counted in drawable pixels (saved by a run with high-DPI mode); false when it was counted in
  // window units, or has no tag.
  bool last_window_size_high_dpi() const;
  // Whether the saved high-dpi setting (or the built-in default) turns high-DPI mode on for a run without -d or --no-high-dpi.
  bool high_dpi_enabled() const;
  // Stores the size and its units in memory; false (and nothing changed) when both are already the saved values. The caller saves the file.
  bool set_last_window_size(int width, int height, bool high_dpi);

  // The saved window position and the bounds of the display it was on (each part may be missing or invalid).
  window_position_setting::SavedPlacement last_window_placement() const;
  // Stores the position and the display bounds in memory; false (and nothing changed) when both are already the saved values.
  bool set_last_window_position(int x, int y, const window_position_setting::Rect& display);

  // Stores a preference the user changed while the program runs. Returns false (nothing changed, nothing to save) when the value is already
  // the effective saved one: the saved text, with on/off synonyms and case ignored, or default_value when the key is not in the file.
  // Otherwise writes the key and returns true; the caller saves the file.
  bool set_preference(const std::string& key, const std::string& value, const std::string& default_value);

  // Creates the folder, writes <path>.tmp, then replaces <path> with it. The previous file stays intact when anything fails.
  bool save() const;

  // Tokens for the merged argument list, in settings_keys() order. Keys named in skip_keys write nothing
  // (the caller uses it to drop a setting that would conflict with an option given elsewhere). "window-size-at-start" in skip_keys drops
  // the fit and last window size tokens of that key; "window-fit-display" drops the old flag.
  std::vector<std::string> to_command_line_tokens(const std::set<std::string>& skip_keys = {}) const;

  // The same options as to_command_line_tokens(), one option per line, quoted for --options-file.
  std::string to_options_file_text() const;

  // Creates the folder that holds the settings file (for "Open folder" before the first save). False when it cannot be created.
  bool ensure_folder() const;
  // The folder that holds the settings file; empty when there is no path.
  std::string folder() const;

  const std::string& path() const { return path_; }
  bool loaded() const { return loaded_; }                  // the file existed and was read
  const std::string& last_error() const { return error_; }  // text of the last failed load() or save()

 private:
  struct Line {
    std::string text;   // the line as it will be written, without the line ending
    std::string key;    // lower case; empty for blank, comment and malformed lines
    std::string value;
  };

  std::vector<std::vector<std::string>> option_groups(const std::set<std::string>& skip_keys) const;

  std::string path_;
  std::vector<Line> lines_;
  bool loaded_{false};
  mutable std::string error_;
};

// Writes the settings of the store as an options file (one option per line, no comments) that --options-file reads back to the
// same command-line options. *option_count receives the number of option lines written. Returns false with *error set when the file
// cannot be written. The file is UTF-8 with the platform line ending.
bool write_options_file(const SettingsStore& store, const std::string& path, int* option_count, std::string* error);
