#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "display_scale.h"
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
    store.set("hwaccel", "auto");                   // the default: writes nothing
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
                                   "histogram-window", "vectorscope-window", "waveform-window", "high-dpi"};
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
    check_equal(join(tokenize_command_line_options("# header\n" + text)), join(tokens_of(store)), "a comment line before the options hides only that line");
    check_equal(join(tokenize_command_line_options("--a 1 # note\n--b 'x # y'\n#--c\n--d")), join({"--a", "1", "--b", "x # y", "--d"}),
                "a '#' comment ends at the end of its line and a quoted '#' is kept");
  }

  // The Restart settings round-trip through the table and the tokens.
  {
    SettingsStore store;
    store.set("window-fit-display", "on");
    store.set("fullscreen", "off");
    store.set("10-bpc", "on");
    store.set("auto-crop", "dimension");
    store.set("frame-buffer-size", "100");
    store.set("frame-buffer-on-demand", "on");
    store.set("hwaccel", "cuda");
    store.set("histogram-window", "on");
    store.set("waveform-window", "on");
    check_equal(join(tokens_of(store)), join({"--window-fit-display", "--10-bpc", "--auto-crop", "dimension", "--frame-buffer-size", "100", "--frame-buffer-on-demand", "--hwaccel", "cuda", "--histogram-window", "--waveform-window"}), "the Restart settings give their options in table order");
    store.set("hwaccel", "none");
    check(join(tokens_of(store)).find("[--hwaccel][none]") != std::string::npos, "hwaccel = none writes --hwaccel none (software decoding)");
    store.set("hwaccel", "auto");
    store.set("frame-buffer-on-demand", "off");
    check(join(tokens_of(store)).find("hwaccel") == std::string::npos && join(tokens_of(store)).find("on-demand") == std::string::npos, "hwaccel = auto (the default) and an off switch write nothing");
  }

  // The on-demand history and auto-loop exclude each other: a file that holds both gives the on-demand option only.
  {
    SettingsStore store;
    store.set("auto-loop-mode", "pp");
    check_equal(join(tokens_of(store)), join({"--auto-loop-mode", "pp"}), "auto-loop alone gives its option");
    store.set("frame-buffer-on-demand", "on");
    check_equal(join(tokens_of(store)), join({"--frame-buffer-on-demand"}), "with both saved, on-demand wins and auto-loop writes nothing");
    check(store.to_options_file_text().find("auto-loop") == std::string::npos, "the exported options file has no auto-loop option either");
    check_equal(join(tokens_of(store, {"frame-buffer-on-demand"})), join({"--auto-loop-mode", "pp"}), "main.cpp can still skip on-demand so that a command-line auto-loop wins");
    check_equal(join(tokens_of(store, {"auto-loop-mode"})), join({"--frame-buffer-on-demand"}), "main.cpp can still skip auto-loop so that a command-line on-demand wins");
    store.set("auto-loop-mode", "off");
    check_equal(join(tokens_of(store)), join({"--auto-loop-mode", "off", "--frame-buffer-on-demand"}), "auto-loop off with on-demand gives both options (no conflict: the mode is off)");
    store.set("frame-buffer-on-demand", "off");
    store.set("auto-loop-mode", "on");
    check_equal(join(tokens_of(store)), join({"--auto-loop-mode", "on"}), "on-demand off and auto-loop on give auto-loop");
  }

  // clear_settings (Reset all): every setting goes, comments and blank lines stay, the explorer-* keys stay.
  {
    const std::string clear_path = nested + SEP + "clear.ini";
    write_all(clear_path,
              "# my notes\n"
              "display-mode = vstack\n"
              "\n"
              "Unknown-Key = 5\n"
              "explorer-registered = yes\n"
              "this line is malformed\n"
              "  # indented comment\n"
              "font = C:\\Fonts\\a.ttf\n");
    SettingsStore store;
    store.load(clear_path);
    store.clear_settings();
    check(store.save(), "save after clear_settings: " + store.last_error());
    check_equal(lines_of(read_all(clear_path)), std::string("# my notes\n\nexplorer-registered = yes\n  # indented comment\n"), "clear_settings keeps comments, blank lines and the explorer-* keys only");
    std::string value;
    check(!store.get("display-mode", &value) && !store.get("unknown-key", &value) && !store.get("font", &value), "no setting is left after clear_settings");
    check(store.get("explorer-registered", &value) && value == "yes", "the Explorer menu key is kept");
    check(tokens_of(store).empty(), "an emptied store gives no tokens");
    remove_file(clear_path);
  }

  // The options file written by Export: the stored options, one per line, read back by the tokenizer to the same tokens.
  {
    SettingsStore store;
    store.set("display-mode", "hstack");
    store.set("font", "C:\\Program Files\\Fonts\\My Font.ttf");
    store.set("frame-buffer-size", "100");
    store.set("show-rates", "on");
    store.set("explorer-registered", "yes");  // never exported
    const std::string export_path = nested + SEP + "exported.opt";
    int count = -1;
    std::string error;
    check(write_options_file(store, export_path, &count, &error), "write_options_file works: " + error);
    check_equal(count, 4, "four options were exported");
    const std::string text = lines_of(read_all(export_path));
    check(text.compare(0, 2, "# ") == 0, "the exported file starts with a comment header");
    check(text.find("explorer") == std::string::npos, "the Explorer keys are not exported");
    check_equal(join(tokenize_command_line_options(text)), join(tokens_of(store)), "the exported file tokenizes to the same tokens as the settings");
    check_equal(join(tokenize_command_line_options(text)), join({"--mode", "hstack", "--font", "C:\\Program Files\\Fonts\\My Font.ttf", "--show-rates", "--frame-buffer-size", "100"}), "the exported options, quoted values read back unchanged");

    // An empty store exports only the header.
    SettingsStore empty;
    check(write_options_file(empty, export_path, &count, &error) && count == 0, "an empty store exports without options");
    check(tokenize_command_line_options(read_all(export_path)).empty(), "an empty export has no options");

    // A path that cannot be written gives an error.
    check(!write_options_file(store, nested + SEP + "no_such_folder" + SEP + "x.opt", &count, &error) && !error.empty(), "an unwritable export path fails with a message");
    remove_file(export_path);
  }

  // The folder of the settings file (the Open folder button).
  {
    check_equal(settings_parent_folder(std::string("a") + SEP + "b" + SEP + "settings.ini"), std::string("a") + SEP + "b", "the folder of a settings file path");
    check_equal(settings_parent_folder("settings.ini"), std::string(), "a bare file name has no folder");
    SettingsStore store;
    store.load(nested + SEP + "folder_test" + SEP + "settings.ini");
    check_equal(store.folder(), nested + SEP + "folder_test", "folder() of the store");
    check(store.ensure_folder() && file_exists(store.folder()), "ensure_folder creates the folder");
    remove_directory(store.folder());
  }

  // The window size at start: window-size-at-start, the old window-fit-display flag, and the saved last size.
  {
    SettingsStore store;
    check(store.window_size_mode() == WindowSizeMode::Last && tokens_of(store).empty() && !store.last_window_size_applies(), "no key: the last size and position are remembered, but a first run has none saved, so no tokens");
    store.set("last-window-size", "1280x720");
    check_equal(join(tokens_of(store)), join({"--window-size", "1280x720"}), "no choice made and a saved size: the saved size is applied (Last is the default)");
    check(store.last_window_size_applies() && !store.last_window_size_applies({"window-size-at-start"}), "the default choice applies the saved size unless it is skipped");
    check(tokens_of(store, {"window-size-at-start"}).empty() && tokens_of(store, {"window-fit-display"}).size() == 2, "skipping window-size-at-start drops the size of the default choice");
    store.erase("last-window-size");

    store.set("window-fit-display", "on");  // a file written by an older build
    check(store.window_size_mode() == WindowSizeMode::Fit, "the old window-fit-display flag still reads as fit");
    check_equal(join(tokens_of(store)), join({"--window-fit-display"}), "the old flag still gives --window-fit-display");

    store.set("window-size-at-start", "default");
    check(store.window_size_mode() == WindowSizeMode::Default, "window-size-at-start wins over the old flag");
    check(tokens_of(store).empty(), "default with the old flag still on gives no token");
    store.set("window-size-at-start", "fit");
    check_equal(join(tokens_of(store)), join({"--window-fit-display"}), "fit gives --window-fit-display (once)");

    store.set("window-size-at-start", "Last");  // any case
    check(store.window_size_mode() == WindowSizeMode::Last, "last, in any case");
    check(tokens_of(store).empty() && !store.last_window_size_applies(), "last with no saved size gives no token");
    store.set("last-window-size", "garbage");
    int w = 0;
    int h = 0;
    check(!store.last_window_size(&w, &h) && tokens_of(store).empty() && !store.last_window_size_applies(), "an invalid saved size is ignored");
    store.set("last-window-size", "1280x720");
    check(store.last_window_size(&w, &h) && w == 1280 && h == 720, "a valid saved size is read");
    check_equal(join(tokens_of(store)), join({"--window-size", "1280x720"}), "last gives --window-size WxH");
    check(store.last_window_size_applies(), "the last size applies");
    check(!store.last_window_size_applies({"window-size-at-start"}) && tokens_of(store, {"window-size-at-start"}).empty(), "skipping window-size-at-start drops the last size");
    check_equal(join(tokens_of(store, {"window-fit-display"})), join({"--window-size", "1280x720"}), "skipping the old flag leaves the last size");
    check(join(store.to_options_file_text().empty() ? std::vector<std::string>() : tokenize_command_line_options(store.to_options_file_text())).find("1280x720") != std::string::npos, "the last size is exported when Last size is chosen");

    store.set("window-size-at-start", "fit");
    check(join(tokens_of(store)).find("1280x720") == std::string::npos && store.to_options_file_text().find("1280x720") == std::string::npos, "the last size is not exported when another choice is made");
    store.set("window-size-at-start", "nonsense");
    check(store.window_size_mode() == WindowSizeMode::Fit, "an unknown value falls back to the old flag (still on)");
    check_equal(join(tokens_of(store)), join({"--window-fit-display"}), "an unknown value gives the old flag's tokens");
    store.erase("window-size-at-start");
    store.erase("window-fit-display");
    check(store.window_size_mode() == WindowSizeMode::Last, "erasing both keys gives the default, which is Last");
    store.set("window-fit-display", "off");
    check(store.window_size_mode() == WindowSizeMode::Default && tokens_of(store).empty(), "the old flag off still reads as Default");
    store.erase("window-fit-display");

    // set_last_window_size reports a change only when the value is new, so the caller saves only then.
    SettingsStore remembered;
    check(remembered.set_last_window_size(1600, 900, false), "a new size is a change");
    check(!remembered.set_last_window_size(1600, 900, false), "the same size is not a change");
    check(remembered.set_last_window_size(1601, 900, false), "another size is a change");
    check(remembered.last_window_size(&w, &h) && w == 1601 && h == 900, "the stored size reads back");
    std::string text;
    check(remembered.get("last-window-size", &text) && text == "1601x900", "the key holds <W>x<H>");
    check(std::string(window_size_mode_text(WindowSizeMode::Default)) == "default" && std::string(window_size_mode_text(WindowSizeMode::Fit)) == "fit" && std::string(window_size_mode_text(WindowSizeMode::Last)) == "last", "mode names");
  }

  // High DPI mode and the units of the saved size: high-dpi is stored only when it differs from the platform default; the last size is
  // tagged with the units it was counted in.
  {
    SettingsStore store;
    check(store.high_dpi_enabled() == display_scale::kHighDpiByDefault, "high DPI mode follows the platform default when nothing is saved");
    check(tokens_of(store).empty(), "no saved high-dpi gives no token");
#ifdef _WIN32
    store.set("high-dpi", "off");
    check(!store.high_dpi_enabled(), "high-dpi = off turns high DPI mode off");
    check_equal(join(tokens_of(store)), join({"--no-high-dpi"}), "high-dpi = off gives --no-high-dpi");
    store.set("high-dpi", "on");
    check(store.high_dpi_enabled() && tokens_of(store).empty(), "high-dpi = on writes nothing");
    check(tokens_of(store, {"high-dpi"}).empty(), "skipping high-dpi writes nothing");
    store.set("high-dpi", "off");
    check(tokens_of(store, {"high-dpi"}).empty(), "skipping high-dpi drops --no-high-dpi (an explicit -d wins)");
#else
    store.set("high-dpi", "on");
    check(store.high_dpi_enabled(), "high-dpi = on turns high DPI mode on");
    check_equal(join(tokens_of(store)), join({"--high-dpi"}), "high-dpi = on gives --high-dpi");
    store.set("high-dpi", "off");
    check(!store.high_dpi_enabled() && tokens_of(store).empty(), "high-dpi = off writes nothing");
#endif
    store.set("high-dpi", "garbage");
    check(store.high_dpi_enabled() == display_scale::kHighDpiByDefault, "an unknown high-dpi value falls back to the default");

    // ui-scale: auto and numbers both pass straight to --ui-scale; a number written by an older build keeps working.
    SettingsStore scale;
    scale.set("ui-scale", "auto");
    check_equal(join(tokens_of(scale)), join({"--ui-scale", "auto"}), "ui-scale = auto gives --ui-scale auto");
    scale.set("ui-scale", "1.5");
    check_equal(join(tokens_of(scale)), join({"--ui-scale", "1.5"}), "ui-scale = 1.5 (older builds) gives --ui-scale 1.5");

    SettingsStore sized;
    int w = 0;
    int h = 0;
    check(!sized.last_window_size_high_dpi(), "a size with no tag counts as window units");
    sized.set("last-window-size", "1280x720");
    check(!sized.last_window_size_high_dpi(), "an untagged saved size is not high-DPI");
    check(sized.set_last_window_size(1280, 720, false), "the tag is written even for the same size");
    check(!sized.set_last_window_size(1280, 720, false), "same size and units is not a change");
    check(sized.set_last_window_size(1280, 720, true) && sized.last_window_size_high_dpi(), "the same size in other units is a change");
    check(!sized.set_last_window_size(1280, 720, true), "same size and units again is not a change");
    std::string tag;
    check(sized.get("last-window-size-high-dpi", &tag) && tag == "on", "the units are stored as last-window-size-high-dpi = on");
    check(sized.set_last_window_size(1281, 720, true) && sized.last_window_size(&w, &h) && w == 1281 && sized.last_window_size_high_dpi(), "another size keeps the units");
    sized.set_last_window_size(1280, 720, false);
    check(!sized.last_window_size_high_dpi() && sized.get("last-window-size-high-dpi", &tag) && tag == "off", "window units are stored as off");
    sized.clear_settings();
    check(!sized.get("last-window-size-high-dpi", &tag), "Reset all removes the units tag");
  }

  // The file on disk is rewritten only when the size changes: the modification time and the bytes stay the same otherwise.
  {
    const std::string size_path = nested + SEP + "size_test.ini";
    {
      SettingsStore writer;
      writer.load(size_path);
      writer.set("window-size-at-start", "last");
      writer.set_last_window_size(1280, 720, false);
      check(writer.save(), "the size file is written");
    }
    SettingsStore reader;
    reader.load(size_path);
    const std::string before = read_all(size_path);
    check(!reader.set_last_window_size(1280, 720, false), "the saved size is not a change after a reload");
    check_equal(read_all(size_path), before, "the file is untouched when the size did not change");
    check(reader.set_last_window_size(1920, 1080, false) && reader.save(), "a new size is saved");
    check(read_all(size_path).find("last-window-size = 1920x1080") != std::string::npos && read_all(size_path).find("window-size-at-start = last") != std::string::npos, "the file holds the new size and keeps the other keys");
    remove_file(size_path);
  }

  // The saved window position and the bounds of the display it was on.
  {
    using window_position_setting::Rect;
    SettingsStore store;
    window_position_setting::SavedPlacement placement = store.last_window_placement();
    check(!placement.position_known && !placement.display_known, "nothing saved: no position");
    check(store.set_last_window_position(120, -40, Rect{-1920, 0, 1920, 1080}), "a new position is a change");
    check(!store.set_last_window_position(120, -40, Rect{-1920, 0, 1920, 1080}), "the same position and display is not a change");
    check(store.set_last_window_position(121, -40, Rect{-1920, 0, 1920, 1080}), "another position is a change");
    check(store.set_last_window_position(121, -40, Rect{0, 0, 1920, 1080}), "the same position on another display is a change");
    placement = store.last_window_placement();
    check(placement.position_known && placement.x == 121 && placement.y == -40 && placement.display_known && placement.display == Rect{0, 0, 1920, 1080}, "the stored position and display read back");
    std::string text;
    check(store.get("last-window-position", &text) && text == "121,-40" && store.get("last-window-display", &text) && text == "0,0,1920x1080", "the keys hold <X>,<Y> and <X>,<Y>,<W>x<H>");
    check(tokens_of(store).empty(), "the position never becomes a command-line token");
    store.set("last-window-position", "garbage");
    placement = store.last_window_placement();
    check(!placement.position_known && placement.display_known, "an invalid position is ignored, the display stays");
    store.set("last-window-position", "10,20");
    store.set("last-window-display", "0,0");
    placement = store.last_window_placement();
    check(placement.position_known && !placement.display_known, "an invalid display is ignored, the position stays");
    store.clear_settings();
    check(!store.last_window_placement().position_known, "Reset all forgets the position");
  }

  // A preference changed while the program runs: written only when it differs from what is saved (or from the default when nothing is).
  {
    SettingsStore store;
    check(!store.set_preference("dither", "on", "on"), "the default value with no saved key is not a change");
    std::string value;
    check(!store.get("dither", &value), "nothing was written for the default value");
    check(store.set_preference("dither", "off", "on") && store.get("dither", &value) && value == "off", "a value other than the default is written");
    check(!store.set_preference("dither", "off", "on"), "the same value again is not a change");
    check(!store.set_preference("dither", "OFF", "on"), "the case of a switch is ignored");
    store.set("dither", "false");  // a hand-written synonym
    check(!store.set_preference("dither", "off", "on"), "a synonym of the same switch is not a change");
    check(store.set_preference("dither", "on", "on") && store.get("dither", &value) && value == "on", "back to the default, with a different key saved: written, so the saved choice follows");
    check(store.set_preference("tone-map-mode", "bt2390", "mobius") && store.get("tone-map-mode", &value) && value == "bt2390", "a word value is written");
    check(!store.set_preference("tone-map-mode", " BT2390 ", "mobius"), "a word value is compared without case and spaces");
    check(store.set_preference("tone-map-mode", "mobius", "mobius") && store.get("tone-map-mode", &value) && value == "mobius", "the default is written when another value was saved");
    check(!store.set_preference("seek-accuracy", "keyframe", "keyframe"), "a word default with no saved key is not a change");
    check(store.set_preference("seek-accuracy", "exact", "keyframe") && !store.set_preference("seek-accuracy", "exact", "keyframe"), "a word value changes once");
    store.set("10-bpc", "yes");
    check(!store.set_preference("10-bpc", "on", "off") && store.set_preference("10-bpc", "off", "off"), "yes is on; switching to off is a change even when off is the default");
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
