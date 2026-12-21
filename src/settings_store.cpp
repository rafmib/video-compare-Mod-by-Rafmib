#include "settings_store.h"
#include "display_scale.h"
#include "window_size_setting.h"
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstddef>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// shlobj.h comes after windows.h; knownfolders.h supplies FOLDERID_RoamingAppData (its GUID lives in libuuid).
#include <knownfolders.h>
#include <shlobj.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

// Every key that becomes command-line tokens: the settings of the dialog.
// Token order follows this table. The option names are the long flags of the parser table in main.cpp.
const std::vector<SettingsKeySpec> SETTINGS_KEYS = {
    // Display tab
    {"display-mode", "--mode", SettingsKeyKind::Value, nullptr},               // split, vstack, hstack
    {"aspect-lock", "--aspect-lock", SettingsKeyKind::Value, nullptr},         // content, window, off
    {"ui-scale", "--ui-scale", SettingsKeyKind::Value, nullptr},               // auto (follows the display DPI) or 0.5 to 3.0
#ifdef _WIN32
    {"high-dpi", "--no-high-dpi", SettingsKeyKind::NegativeFlag, nullptr},      // restart needed; on by default, stored as "high-dpi = off"
#else
    {"high-dpi", "--high-dpi", SettingsKeyKind::Flag, nullptr},                // restart needed; off by default
#endif
    {"app-icon", "--app-icon", SettingsKeyKind::Value, nullptr},               // split, loupe, pixels, diagonal
    {"bilinear-texture", "--bilinear-texture", SettingsKeyKind::Flag, nullptr},
    {"fast-alignment", "--fast-alignment", SettingsKeyKind::Flag, nullptr},
    {"window-fit-display", "--window-fit-display", SettingsKeyKind::Flag, nullptr},  // restart needed; also the window size tokens (see option_groups)
    {"fullscreen", "--fullscreen", SettingsKeyKind::Flag, nullptr},                  // restart needed
    {"font", "--font", SettingsKeyKind::Value, nullptr},                             // live: auto, segoe, inter, scp or the path of a font file

    // Tone & color tab
    {"tone-map-mode", "--tone-map-mode", SettingsKeyKind::Value, nullptr},  // mobius, bt2390, off
    {"tone-exposure", "--tone-exposure", SettingsKeyKind::Value, nullptr},  // -3 to 3 in 0.5 steps
    {"tone-peak-nits", "--tone-peak-nits", SettingsKeyKind::Value, nullptr},
    {"tone-look", "--tone-look", SettingsKeyKind::Value, nullptr},  // the option takes on or off itself
    {"dither", "--no-dither", SettingsKeyKind::NegativeFlag, nullptr},                    // stored positively: "dither = off" gives --no-dither
    {"10-bpc", "--10-bpc", SettingsKeyKind::Flag, nullptr},                               // restart needed

    // Playback & seek tab
    {"seek-mode", "--seek-mode", SettingsKeyKind::Value, nullptr},            // responsive, legacy
    {"seek-accuracy", "--seek-accuracy", SettingsKeyKind::Value, nullptr},    // keyframe, hybrid, exact
    {"auto-loop-mode", "--auto-loop-mode", SettingsKeyKind::Value, nullptr},  // off, on, pp
    {"wheel-sensitivity", "--wheel-sensitivity", SettingsKeyKind::Value, nullptr},
    {"auto-crop", "--auto-crop", SettingsKeyKind::Value, nullptr},  // restart needed: auto, dimension, off

    // Performance tab
    {"show-rates", "--show-rates", SettingsKeyKind::Flag, nullptr},
    {"frame-buffer-size", "--frame-buffer-size", SettingsKeyKind::Value, nullptr},         // restart needed
    {"frame-buffer-on-demand", "--frame-buffer-on-demand", SettingsKeyKind::Flag, nullptr},  // restart needed
    {"hwaccel", "--hwaccel", SettingsKeyKind::Value, "auto"},                              // restart needed: auto writes nothing; none writes --hwaccel none
    {"histogram-window", "--histogram-window", SettingsKeyKind::Flag, nullptr},            // restart needed
    {"vectorscope-window", "--vectorscope-window", SettingsKeyKind::Flag, nullptr},        // restart needed
    {"waveform-window", "--waveform-window", SettingsKeyKind::Flag, nullptr},              // restart needed
};

std::string trim(const std::string& text) {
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

std::string to_lower(std::string text) {
  for (char& ch : text) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return text;
}

// 1 for on/true/1/yes, 0 for off/false/0/no (any case), -1 for anything else.
int parse_switch(const std::string& value) {
  const std::string v = to_lower(trim(value));
  if (v == "on" || v == "true" || v == "1" || v == "yes") {
    return 1;
  }
  if (v == "off" || v == "false" || v == "0" || v == "no") {
    return 0;
  }
  return -1;
}

#ifdef _WIN32
const char* const LINE_ENDING = "\r\n";

std::wstring widen(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &result[0], count);
  return result;
}

std::string narrow(const std::wstring& text) {
  if (text.empty()) {
    return std::string();
  }
  const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &result[0], count, nullptr, nullptr);
  return result;
}

FILE* open_file(const std::string& path, const char* mode) {
  return _wfopen(widen(path).c_str(), widen(mode).c_str());
}

bool is_directory(const std::string& path) {
  const DWORD attributes = GetFileAttributesW(widen(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void make_one_directory(const std::string& path) {
  CreateDirectoryW(widen(path).c_str(), nullptr);  // failure (already there, drive root) is judged by is_directory() at the end
}

bool replace_file(const std::string& from, const std::string& to) {
  return MoveFileExW(widen(from).c_str(), widen(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

void remove_file(const std::string& path) {
  DeleteFileW(widen(path).c_str());
}
#else
const char* const LINE_ENDING = "\n";

FILE* open_file(const std::string& path, const char* mode) {
  return std::fopen(path.c_str(), mode);
}

bool is_directory(const std::string& path) {
  struct stat info;
  return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

void make_one_directory(const std::string& path) {
  mkdir(path.c_str(), 0777);
}

bool replace_file(const std::string& from, const std::string& to) {
  return std::rename(from.c_str(), to.c_str()) == 0;
}

void remove_file(const std::string& path) {
  std::remove(path.c_str());
}
#endif

bool make_directories(const std::string& directory) {
  if (directory.empty()) {
    return true;
  }
  for (size_t i = 1; i < directory.size(); ++i) {
    if (directory[i] == '/' || directory[i] == '\\') {
      make_one_directory(directory.substr(0, i));
    }
  }
  make_one_directory(directory);
  return is_directory(directory);
}

std::string parent_directory(const std::string& path) {
  const size_t pos = path.find_last_of("/\\");
  return pos == std::string::npos ? std::string() : path.substr(0, pos);
}

// A file name that the options-file tokenizer reads back as one token without quoting.
bool is_plain_token_char(const char ch) {
  const unsigned char c = static_cast<unsigned char>(ch);
  return std::isalnum(c) != 0 || ch == '.' || ch == '_' || ch == ':' || ch == '/' || ch == '+' || ch == '=' || ch == ',' || ch == '-' || ch == '%' || ch == '@';
}

}  // namespace

const std::vector<SettingsKeySpec>& settings_keys() {
  return SETTINGS_KEYS;
}

std::string quote_options_file_token(const std::string& token) {
  bool plain = !token.empty();
  bool has_single_quote = false;
  for (const char ch : token) {
    if (!is_plain_token_char(ch)) {
      plain = false;
    }
    if (ch == '\'') {
      has_single_quote = true;
    }
  }
  if (plain) {
    return token;
  }

  // Inside single quotes the tokenizer keeps every character (backslashes included) literally, which suits Windows paths.
  if (!has_single_quote) {
    return "'" + token + "'";
  }

  // A value holding a single quote goes in double quotes, where '\' and '"' must be escaped with a backslash.
  std::string quoted = "\"";
  for (const char ch : token) {
    if (ch == '"' || ch == '\\') {
      quoted.push_back('\\');
    }
    quoted.push_back(ch);
  }
  quoted.push_back('"');
  return quoted;
}

const char* window_size_mode_text(const WindowSizeMode mode) {
  switch (mode) {
    case WindowSizeMode::Fit:
      return "fit";
    case WindowSizeMode::Last:
      return "last";
    case WindowSizeMode::Default:
      break;
  }
  return "default";
}

std::string SettingsStore::default_path() {
  // Tests and test hooks point the program at a settings file of their own, never at the user's.
  const char* override_path = std::getenv("VIDEO_COMPARE_SETTINGS_PATH");
  if (override_path != nullptr && override_path[0] != '\0') {
    return override_path;
  }
#ifdef _WIN32
  std::string folder;
  PWSTR known_folder = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &known_folder)) && known_folder != nullptr) {
    folder = narrow(known_folder);
  }
  if (known_folder != nullptr) {
    CoTaskMemFree(known_folder);
  }
  if (folder.empty()) {
    const char* appdata = std::getenv("APPDATA");
    if (appdata != nullptr) {
      folder = appdata;
    }
  }
  if (folder.empty()) {
    return std::string();
  }
  return folder + "\\video-compare\\settings.ini";
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg != nullptr && xdg[0] != '\0') {
    return std::string(xdg) + "/video-compare/settings.ini";
  }
  const char* home = std::getenv("HOME");
  if (home != nullptr && home[0] != '\0') {
    return std::string(home) + "/.config/video-compare/settings.ini";
  }
  return std::string();
#endif
}

bool SettingsStore::load(const std::string& path) {
  path_ = path;
  lines_.clear();
  loaded_ = false;
  error_.clear();

  FILE* file = open_file(path, "rb");
  if (file == nullptr) {
    if (errno == ENOENT || errno == ENOTDIR) {
      return true;  // no settings saved yet
    }
    error_ = "Cannot open settings file: " + path;
    return false;
  }

  std::string contents;
  char buffer[4096];
  size_t count;
  while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    contents.append(buffer, count);
  }
  const bool read_error = std::ferror(file) != 0;
  std::fclose(file);
  if (read_error) {
    error_ = "Cannot read settings file: " + path;
    return false;
  }
  loaded_ = true;

  if (contents.compare(0, 3, "\xEF\xBB\xBF") == 0) {
    contents.erase(0, 3);  // UTF-8 byte order mark written by some editors
  }

  size_t start = 0;
  while (start < contents.size()) {
    size_t end = contents.find('\n', start);
    if (end == std::string::npos) {
      end = contents.size();
    }
    std::string text = contents.substr(start, end - start);
    start = end + 1;
    if (!text.empty() && text.back() == '\r') {
      text.pop_back();
    }

    Line line;
    line.text = text;
    const std::string trimmed = trim(text);
    if (!trimmed.empty() && trimmed[0] != '#') {
      const size_t equals = trimmed.find('=');
      if (equals != std::string::npos) {
        line.key = to_lower(trim(trimmed.substr(0, equals)));
        line.value = trim(trimmed.substr(equals + 1));
      }
    }
    lines_.push_back(line);
  }
  return true;
}

bool SettingsStore::get(const std::string& key, std::string* value) const {
  const std::string wanted = to_lower(trim(key));
  for (size_t i = lines_.size(); i > 0; --i) {
    if (!lines_[i - 1].key.empty() && lines_[i - 1].key == wanted) {
      if (value != nullptr) {
        *value = lines_[i - 1].value;
      }
      return true;
    }
  }
  return false;
}

void SettingsStore::set(const std::string& key, const std::string& value) {
  const std::string wanted = to_lower(trim(key));
  if (wanted.empty()) {
    return;
  }

  std::string clean;
  for (const char ch : value) {
    clean.push_back(ch == '\r' || ch == '\n' ? ' ' : ch);
  }
  clean = trim(clean);

  for (size_t i = lines_.size(); i > 0; --i) {
    Line& line = lines_[i - 1];
    if (!line.key.empty() && line.key == wanted) {
      line.value = clean;
      line.text = wanted + " = " + clean;
      return;
    }
  }

  Line line;
  line.key = wanted;
  line.value = clean;
  line.text = wanted + " = " + clean;
  lines_.push_back(line);
}

void SettingsStore::erase(const std::string& key) {
  const std::string wanted = to_lower(trim(key));
  for (size_t i = lines_.size(); i > 0; --i) {
    if (!lines_[i - 1].key.empty() && lines_[i - 1].key == wanted) {
      lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(i - 1));
    }
  }
}

void SettingsStore::clear_settings() {
  for (size_t i = lines_.size(); i > 0; --i) {
    const Line& line = lines_[i - 1];
    bool remove = false;
    if (!line.key.empty()) {
      remove = line.key.compare(0, 9, "explorer-") != 0;
    } else {
      const std::string trimmed = trim(line.text);
      remove = !trimmed.empty() && trimmed[0] != '#';  // a malformed line; comments and blank lines stay
    }
    if (remove) {
      lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(i - 1));
    }
  }
}

WindowSizeMode SettingsStore::window_size_mode() const {
  std::string value;
  if (get("window-size-at-start", &value)) {
    value = to_lower(trim(value));
    if (value == "default") {
      return WindowSizeMode::Default;
    }
    if (value == "fit") {
      return WindowSizeMode::Fit;
    }
    if (value == "last") {
      return WindowSizeMode::Last;
    }
  }
  if (get("window-fit-display", &value)) {
    return parse_switch(value) == 1 ? WindowSizeMode::Fit : WindowSizeMode::Default;  // a file written by an older build
  }
  return WindowSizeMode::Last;  // the choice was never made: remember the window, as a first run with nothing saved opens like Default
}

bool SettingsStore::last_window_size(int* width, int* height) const {
  std::string value;
  return get("last-window-size", &value) && window_size_setting::parse(value, width, height);
}

bool SettingsStore::last_window_size_applies(const std::set<std::string>& skip_keys) const {
  return skip_keys.count("window-size-at-start") == 0 && window_size_mode() == WindowSizeMode::Last && last_window_size(nullptr, nullptr);
}

bool SettingsStore::high_dpi_enabled() const {
  std::string value;
  if (get("high-dpi", &value)) {
    const int parsed = parse_switch(value);
    if (parsed >= 0) {
      return parsed == 1;
    }
  }
  return display_scale::kHighDpiByDefault;
}

window_position_setting::SavedPlacement SettingsStore::last_window_placement() const {
  window_position_setting::SavedPlacement placement;
  std::string value;
  placement.position_known = get("last-window-position", &value) && window_position_setting::parse_position(value, &placement.x, &placement.y);
  placement.display_known = get("last-window-display", &value) && window_position_setting::parse_display(value, &placement.display);
  return placement;
}

bool SettingsStore::set_last_window_position(const int x, const int y, const window_position_setting::Rect& display) {
  const window_position_setting::SavedPlacement saved = last_window_placement();
  if (saved.position_known && saved.x == x && saved.y == y && saved.display_known && saved.display == display) {
    return false;
  }
  set("last-window-position", window_position_setting::format_position(x, y));
  set("last-window-display", window_position_setting::format_display(display));
  return true;
}

bool SettingsStore::set_preference(const std::string& key, const std::string& value, const std::string& default_value) {
  std::string saved;
  const bool has_saved = get(key, &saved);
  const std::string current = to_lower(trim(has_saved ? saved : default_value));
  const std::string wanted = to_lower(trim(value));
  const int current_switch = parse_switch(current);
  const int wanted_switch = parse_switch(wanted);
  const bool same = current_switch >= 0 && wanted_switch >= 0 ? current_switch == wanted_switch : current == wanted;
  if (same) {
    return false;
  }
  set(key, value);
  return true;
}

bool SettingsStore::last_window_size_high_dpi() const {
  std::string value;
  return get("last-window-size-high-dpi", &value) && parse_switch(value) == 1;
}

bool SettingsStore::set_last_window_size(const int width, const int height, const bool high_dpi) {
  const std::string text = window_size_setting::format(width, height);
  std::string current;
  const bool same_size = get("last-window-size", &current) && trim(current) == text;
  if (same_size && last_window_size_high_dpi() == high_dpi && get("last-window-size-high-dpi", &current)) {
    return false;
  }
  set("last-window-size", text);
  set("last-window-size-high-dpi", high_dpi ? "on" : "off");
  return true;
}

std::string settings_parent_folder(const std::string& path) {
  return parent_directory(path);
}

std::string SettingsStore::folder() const {
  return parent_directory(path_);
}

bool SettingsStore::ensure_folder() const {
  const std::string directory = parent_directory(path_);
  return !directory.empty() && make_directories(directory);
}

bool SettingsStore::save() const {
  error_.clear();
  if (path_.empty()) {
    error_ = "No settings file path";
    return false;
  }

  const std::string directory = parent_directory(path_);
  if (!make_directories(directory)) {
    error_ = "Cannot create the settings folder: " + directory;
    return false;
  }

  std::string contents;
  for (const Line& line : lines_) {
    contents += line.text;
    contents += LINE_ENDING;
  }

  const std::string temp_path = path_ + ".tmp";
  FILE* file = open_file(temp_path, "wb");
  if (file == nullptr) {
    error_ = "Cannot write the settings file: " + temp_path;
    return false;
  }
  const bool written = contents.empty() || std::fwrite(contents.data(), 1, contents.size(), file) == contents.size();
  const bool flushed = std::fflush(file) == 0;
  const bool closed = std::fclose(file) == 0;
  if (!written || !flushed || !closed) {
    remove_file(temp_path);
    error_ = "Cannot write the settings file: " + temp_path;
    return false;
  }

  if (!replace_file(temp_path, path_)) {
    remove_file(temp_path);
    error_ = "Cannot replace the settings file: " + path_;
    return false;
  }
  return true;
}

std::vector<std::vector<std::string>> SettingsStore::option_groups(const std::set<std::string>& skip_keys) const {
  std::vector<std::vector<std::string>> groups;

  // --frame-buffer-on-demand and --auto-loop-mode cannot be used together (main.cpp stops with an error). A file that holds both, for
  // example after a hand edit, gives the on-demand option and drops the auto-loop one; the dialog never saves both.
  bool drop_auto_loop = false;
  if (skip_keys.count("frame-buffer-on-demand") == 0) {
    std::string on_demand;
    std::string auto_loop;
    drop_auto_loop = get("frame-buffer-on-demand", &on_demand) && parse_switch(on_demand) == 1 && get("auto-loop-mode", &auto_loop) && to_lower(trim(auto_loop)) != "off" && !trim(auto_loop).empty();
  }

  for (const SettingsKeySpec& spec : SETTINGS_KEYS) {
    if (std::string(spec.key) == "window-fit-display") {
      // The window size: window-size-at-start, when it holds a known value, replaces the old window-fit-display flag. With neither key
      // the choice is Last (window_size_mode()).
      std::string mode_text;
      const bool new_key = get("window-size-at-start", &mode_text) && (to_lower(trim(mode_text)) == "default" || to_lower(trim(mode_text)) == "fit" || to_lower(trim(mode_text)) == "last");
      std::string flag_text;
      if (new_key || !get("window-fit-display", &flag_text)) {
        if (skip_keys.count("window-size-at-start") == 0) {
          const WindowSizeMode mode = window_size_mode();
          int width = 0;
          int height = 0;
          if (mode == WindowSizeMode::Fit) {
            groups.push_back({spec.option});
          } else if (mode == WindowSizeMode::Last && last_window_size(&width, &height)) {
            groups.push_back({"--window-size", window_size_setting::format(width, height)});
          }
        }
        continue;
      }
    }
    if (skip_keys.count(spec.key) != 0 || (drop_auto_loop && std::string(spec.key) == "auto-loop-mode")) {
      continue;
    }
    std::string value;
    if (!get(spec.key, &value)) {
      continue;
    }

    switch (spec.kind) {
      case SettingsKeyKind::Value:
        if (value.empty() || (spec.ignored_value != nullptr && value == spec.ignored_value)) {
          break;
        }
        groups.push_back({spec.option, value});
        break;
      case SettingsKeyKind::Flag:
        if (parse_switch(value) == 1) {
          groups.push_back({spec.option});
        }
        break;
      case SettingsKeyKind::NegativeFlag:
        if (parse_switch(value) == 0) {
          groups.push_back({spec.option});
        }
        break;
    }
  }
  return groups;
}

std::vector<std::string> SettingsStore::to_command_line_tokens(const std::set<std::string>& skip_keys) const {
  std::vector<std::string> tokens;
  for (const auto& group : option_groups(skip_keys)) {
    tokens.insert(tokens.end(), group.begin(), group.end());
  }
  return tokens;
}

std::string SettingsStore::to_options_file_text() const {
  std::string text;
  for (const auto& group : option_groups({})) {
    for (size_t i = 0; i < group.size(); ++i) {
      if (i > 0) {
        text.push_back(' ');
      }
      text += quote_options_file_token(group[i]);
    }
    text.push_back('\n');
  }
  return text;
}

bool write_options_file(const SettingsStore& store, const std::string& path, int* option_count, std::string* error) {
  const std::string options = store.to_options_file_text();
  int count = 0;
  for (const char ch : options) {
    count += ch == '\n' ? 1 : 0;
  }
  if (option_count != nullptr) {
    *option_count = count;
  }

  const std::string line_ending = LINE_ENDING;
  std::string contents = "# video-compare options exported from the settings dialog (use with --options-file)" + line_ending;
  size_t start = 0;
  while (start < options.size()) {
    const size_t end = options.find('\n', start);
    contents += options.substr(start, end == std::string::npos ? std::string::npos : end - start);
    contents += line_ending;
    start = end == std::string::npos ? options.size() : end + 1;
  }

  FILE* file = open_file(path, "wb");
  if (file == nullptr) {
    if (error != nullptr) {
      *error = "Cannot write the file: " + path;
    }
    return false;
  }
  const bool written = std::fwrite(contents.data(), 1, contents.size(), file) == contents.size();
  const bool closed = std::fclose(file) == 0;
  if (!written || !closed) {
    if (error != nullptr) {
      *error = "Cannot write the file: " + path;
    }
    return false;
  }
  return true;
}
