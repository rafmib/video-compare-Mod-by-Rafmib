#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "settings_store.h"
#include "string_utils.h"

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

template <typename A, typename B>
void check_equal(const A& actual, const B& expected, const std::string& what) {
  if (!(actual == expected)) {
    std::ostringstream message;
    message << what << " (got [" << actual << "], expected [" << expected << "])";
    check(false, message.str());
  }
}

std::string join(const std::vector<std::string>& tokens) {
  std::string result;
  for (const auto& token : tokens) {
    result += "[" + token + "]";
  }
  return result;
}

#ifdef _WIN32
std::wstring widen(const std::string& text) {
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  std::wstring result(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &result[0], count);
  result.resize(static_cast<size_t>(count) - 1);
  return result;
}
bool file_exists(const std::string& path) { return GetFileAttributesW(widen(path).c_str()) != INVALID_FILE_ATTRIBUTES; }
void remove_file(const std::string& path) { DeleteFileW(widen(path).c_str()); }
void remove_directory(const std::string& path) { RemoveDirectoryW(widen(path).c_str()); }
void make_directory(const std::string& path) { CreateDirectoryW(widen(path).c_str(), nullptr); }
std::string temp_root() {
  const char* temp = std::getenv("TEMP");
  return temp != nullptr ? temp : "C:\\Windows\\Temp";
}
const char SEP = '\\';
int process_id() { return _getpid(); }
#else
bool file_exists(const std::string& path) {
  struct stat info;
  return stat(path.c_str(), &info) == 0;
}
void remove_file(const std::string& path) { std::remove(path.c_str()); }
void remove_directory(const std::string& path) { rmdir(path.c_str()); }
void make_directory(const std::string& path) { mkdir(path.c_str(), 0777); }
std::string temp_root() {
  const char* temp = std::getenv("TMPDIR");
  return temp != nullptr ? temp : "/tmp";
}
const char SEP = '/';
int process_id() { return static_cast<int>(getpid()); }
#endif

FILE* open_file(const std::string& path, const char* mode) {
#ifdef _WIN32
  return _wfopen(widen(path).c_str(), widen(mode).c_str());
#else
  return std::fopen(path.c_str(), mode);
#endif
}

std::string read_all(const std::string& path) {
  std::string contents;
  FILE* file = open_file(path, "rb");
  if (file == nullptr) {
    return contents;
  }
  char buffer[1024];
  size_t count;
  while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    contents.append(buffer, count);
  }
  std::fclose(file);
  return contents;
}

void write_all(const std::string& path, const std::string& contents) {
  FILE* file = open_file(path, "wb");
  if (file != nullptr) {
    std::fwrite(contents.data(), 1, contents.size(), file);
    std::fclose(file);
  }
}

std::string lines_of(const std::string& contents) {
  // Compare files without caring about the platform line ending.
  std::string result;
  for (const char ch : contents) {
    if (ch != '\r') {
      result.push_back(ch);
    }
  }
  return result;
}

std::vector<std::string> tokens_of(const SettingsStore& store, const std::set<std::string>& skip = {}) {
  return store.to_command_line_tokens(skip);
}

}  // namespace

int main() {
  // A private folder in the system temporary directory; removed at the end. The sub folder name has a non-ASCII letter
  // so that the UTF-8 path handling of the store is exercised.
  const std::string root = temp_root() + SEP + "vc_settings_test_" + std::to_string(process_id()) + "_" + std::to_string(static_cast<long>(std::time(nullptr)));
  make_directory(root);
  const std::string nested = root + SEP + "caf\xC3\xA9" + SEP + "inner";  // does not exist yet
  const std::string path = nested + SEP + "settings.ini";

  // default_path
  {
    const std::string default_path = SettingsStore::default_path();
    check(!default_path.empty(), "default_path is not empty");
    const std::string tail = std::string("video-compare") + SEP + "settings.ini";
    check(default_path.size() > tail.size() && default_path.compare(default_path.size() - tail.size(), tail.size(), tail) == 0, "default_path ends with video-compare/settings.ini: " + default_path);
  }

  // A missing file is not an error.
  {
    SettingsStore store;
    check(store.load(path), "load of a missing file succeeds");
    check(!store.loaded(), "a missing file is not 'loaded'");
    check_equal(store.path(), path, "the path is remembered");
    std::string value;
    check(!store.get("display-mode", &value), "nothing in an empty store");
    check(tokens_of(store).empty(), "an empty store gives no tokens");
  }

  // Saving into a missing folder creates it; saving twice leaves no .tmp file.
  {
    SettingsStore store;
    store.load(path);
    store.set("display-mode", "vstack");
    check(store.save(), "save into a missing folder works: " + store.last_error());
    check(file_exists(path), "the settings file exists after save");
    check_equal(lines_of(read_all(path)), std::string("display-mode = vstack\n"), "file contents after the first save");
    store.set("tone-exposure", "1.0");
    check(store.save(), "second save works: " + store.last_error());
    check(!file_exists(path + ".tmp"), "no .tmp file is left after two saves");
    check_equal(lines_of(read_all(path)), std::string("display-mode = vstack\ntone-exposure = 1.0\n"), "file contents after the second save");
  }

  // Parsing: comments, blank lines, odd spacing, upper-case keys, CRLF, byte order mark, duplicates, malformed lines.
  {
    const std::string original =
        "\xEF\xBB\xBF# settings written by hand\r\n"
        "\r\n"
        "  Display-Mode =  hstack  \r\n"
        "this line has no equals sign\r\n"
        "# tone-map-mode = off\r\n"
        "ui-scale=1.5\r\n"
        "ui-scale = 2.0\r\n"
        "explorer-extensions = .mkv .mp4\r\n"
        "font = C:\\Program Files\\Fonts\\My Font.ttf\r\n";
    write_all(path, original);

    SettingsStore store;
    check(store.load(path), "load of an existing file succeeds");
    check(store.loaded(), "an existing file is 'loaded'");
    std::string value;
    check(store.get("display-mode", &value) && value == "hstack", "keys are case-insensitive and values trimmed");
    check(store.get("DISPLAY-MODE", &value) && value == "hstack", "lookup is case-insensitive");
    check(!store.get("tone-map-mode", &value), "a commented-out key is not a setting");
    check(store.get("ui-scale", &value) && value == "2.0", "the last duplicate wins");
    check(store.get("explorer-extensions", &value) && value == ".mkv .mp4", "values keep inner spaces");
    check(store.get("font", &value) && value == "C:\\Program Files\\Fonts\\My Font.ttf", "a value with spaces and backslashes is kept whole");

    // Tokens: table order, explorer-* never turned into tokens, the font path is ONE token with its spaces.
    const std::vector<std::string> expected = {"--mode", "hstack", "--ui-scale", "2.0", "--font", "C:\\Program Files\\Fonts\\My Font.ttf"};
    check_equal(join(tokens_of(store)), join(expected), "tokens of the parsed file");

    // set / erase / save keep comments, blank lines, malformed lines and unknown keys.
    store.set("tone-map-mode", "bt2390");
    store.set("display-mode", "split");
    store.erase("ui-scale");
    check(store.save(), "save after edits: " + store.last_error());
    const std::string expected_file =
        "# settings written by hand\n"
        "\n"
        "display-mode = split\n"
        "this line has no equals sign\n"
        "# tone-map-mode = off\n"
        "explorer-extensions = .mkv .mp4\n"
        "font = C:\\Program Files\\Fonts\\My Font.ttf\n"
        "tone-map-mode = bt2390\n";
    check_equal(lines_of(read_all(path)), expected_file, "file contents after set, erase and save");

    SettingsStore reloaded;
    reloaded.load(path);
    check(reloaded.get("tone-map-mode", &value) && value == "bt2390", "a saved value reloads");
    check(!reloaded.get("ui-scale", &value), "an erased key stays erased");
    check(reloaded.get("explorer-extensions", &value) && value == ".mkv .mp4", "an unknown key survives");

    store.erase("does-not-exist");  // harmless
    store.set("Seek-Accuracy", "exact\nwith a newline");
    check(store.get("seek-accuracy", &value) && value == "exact with a newline", "set lower-cases the key and flattens line breaks");
    store.set("", "x");
    check(!store.get("", &value), "an empty key is refused");
  }

  // Token conversion.
  {
    SettingsStore store;
    store.set("tone-map-mode", "bt2390");           // value
    store.set("bilinear-texture", "on");            // flag, on
    store.set("fast-alignment", "off");             // flag, off: nothing
    store.set("dither", "off");                     // negative flag, off: --no-dither
    store.set("10-bpc", "TRUE");                    // on spelled differently
    store.set("fullscreen", "maybe");               // not a switch: ignored
    store.set("hwaccel", "none");                   // writes nothing
    store.set("auto-crop", "");                     // empty value: ignored
    store.set("explorer-placement", "submenu");     // never a token
    store.set("some-future-key", "value");          // unknown: never a token
    store.set("wheel-sensitivity", "-1.5");         // a negative number stays one token after its option
    // Table order: display (bilinear-texture), tone (tone-map-mode, dither, 10-bpc), playback (wheel-sensitivity).
    const std::vector<std::string> expected_ordered = {"--bilinear-texture", "--tone-map-mode", "bt2390", "--no-dither", "--10-bpc", "--wheel-sensitivity", "-1.5"};
    check_equal(join(tokens_of(store)), join(expected_ordered), "token conversion of value, on, off, negative and ignored settings");

    store.set("dither", "on");
    store.set("fast-alignment", "1");
    store.set("hwaccel", "cuda");
    const std::vector<std::string> second = {"--bilinear-texture", "--fast-alignment", "--tone-map-mode", "bt2390", "--10-bpc", "--wheel-sensitivity", "-1.5", "--hwaccel", "cuda"};
    check_equal(join(tokens_of(store)), join(second), "dither on writes nothing, hwaccel cuda writes its tokens");

    // skip_keys drops the named settings only.
    const std::vector<std::string> skipped = {"--bilinear-texture", "--tone-map-mode", "bt2390", "--10-bpc", "--wheel-sensitivity", "-1.5", "--hwaccel", "cuda"};
    check_equal(join(tokens_of(store, {"fast-alignment", "nothing-here"})), join(skipped), "skip_keys drops the named settings");
  }

  // The table: lower-case unique keys, options with a leading --, the dialog settings present and show-rates.
  {
    std::set<std::string> seen;
    for (const SettingsKeySpec& spec : settings_keys()) {
      const std::string key = spec.key;
      const std::string option = spec.option;
      check(seen.insert(key).second, "unique key " + key);
      bool lower = true;
      for (const char ch : key) {
        lower = lower && !(ch >= 'A' && ch <= 'Z');
      }
      check(lower, "lower-case key " + key);
      check(option.size() > 2 && option.compare(0, 2, "--") == 0, "option of " + key + " starts with --");
      check(key.compare(0, 9, "explorer-") != 0, "explorer keys are not in the table");
    }
    const char* expected_keys[] = {"display-mode", "aspect-lock", "ui-scale", "app-icon", "bilinear-texture", "fast-alignment", "tone-map-mode", "tone-exposure",
                                   "tone-peak-nits", "tone-look", "dither", "seek-mode", "seek-accuracy", "auto-loop-mode", "wheel-sensitivity",
                                   "window-fit-display", "fullscreen", "font", "10-bpc", "auto-crop", "frame-buffer-size", "frame-buffer-on-demand", "hwaccel",
                                   "histogram-window", "vectorscope-window", "waveform-window"};
    for (const char* key : expected_keys) {
      check(seen.count(key) == 1, std::string("table has ") + key);
    }
    check(seen.count("show-rates") == 1, "show-rates is in the table");
  }

  // Quoting: what quote_options_file_token writes, tokenize_command_line_options reads back unchanged.
  {
    // (An empty token cannot be represented: the tokenizer drops it, and the store never writes an empty value.)
    const std::vector<std::string> samples = {
        "plain", "bt2390", "-1.5", "C:\\Program Files\\Fonts\\My Font.ttf", "C:\\Fonts\\font.ttf", "/usr/share/fonts/My Font.ttf",
        "it's", "say \"hi\"", "both ' and \" and \\ together", "has # hash", "tab\there", "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC.ttf", "a=b,c:d"};
    for (const std::string& sample : samples) {
      const std::string quoted = quote_options_file_token(sample);
      const std::vector<std::string> back = tokenize_command_line_options("--opt " + quoted + " --flag");
      check(back.size() == 3 && back[1] == sample, "round trip of [" + sample + "] through [" + quoted + "], got " + join(back));
    }

    SettingsStore store;
    store.set("font", "C:\\Program Files\\Fonts\\My Font.ttf");
    store.set("tone-map-mode", "bt2390");
    store.set("dither", "off");
    const std::string text = store.to_options_file_text();
    check(text.find("--font 'C:\\Program Files\\Fonts\\My Font.ttf'\n") != std::string::npos,"the font path is single-quoted in the options file: " + text);
    check_equal(join(tokenize_command_line_options(text)), join(tokens_of(store)), "the exported options file tokenizes to the same tokens as the settings");
  }

  // A failed save keeps the previous file and reports an error; a save with no path fails cleanly.
  {
    SettingsStore store;
    store.load(path);
    const std::string before = read_all(path);
    store.set("ui-scale", "3.0");
    SettingsStore blocked;
    blocked.load(path + SEP + "child.ini");  // path is a file, so a folder cannot be created under it
    blocked.set("ui-scale", "1.0");
    check(!blocked.save(), "save fails when the folder cannot be created");
    check(!blocked.last_error().empty(), "a failed save explains itself");
    check_equal(read_all(path), before, "the previous file is intact after a failed save elsewhere");

    SettingsStore no_path;
    check(!no_path.save(), "save without a path fails");
  }

  // Clean up.
  remove_file(path);
  remove_file(path + ".tmp");
  remove_directory(nested);
  remove_directory(root + SEP + "caf\xC3\xA9");
  remove_directory(root);
  check(!file_exists(root), "the test folder was removed");

  if (failures != 0) {
    std::cerr << "test_settings_store: " << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_settings_store: all checks passed" << std::endl;
  return 0;
}
