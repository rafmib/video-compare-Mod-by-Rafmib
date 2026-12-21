// The argument list of the next session after "Restart now" in the settings dialog (src/restart_args.cpp).
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "argagg.h"
#include "restart_args.h"
#include "settings_store.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

std::string join(const std::vector<std::string>& tokens) {
  std::string text;
  for (const std::string& token : tokens) {
    text += (text.empty() ? "" : " ") + token;
  }
  return text;
}

void check_tokens(const std::vector<std::string>& actual, const std::string& expected, const std::string& what) {
  if (join(actual) != expected) {
    check(false, what + " (got [" + join(actual) + "], expected [" + expected + "])");
  }
}

// The options of main.cpp that matter here, with the same names, flags and argument counts.
const argagg::parser& test_parser() {
  static const argagg::parser parser{{
      {"verbose", {"-v", "--verbose"}, "", 0},
      {"high-dpi", {"-d", "--high-dpi"}, "", 0},
      {"no-high-dpi", {"--no-high-dpi"}, "", 0},
      {"10-bpc", {"-b", "--10-bpc"}, "", 0},
      {"fullscreen", {"-u", "--fullscreen"}, "", 0},
      {"display-mode", {"-m", "--mode"}, "", 1},
      {"auto-loop-mode", {"-a", "--auto-loop-mode"}, "", 1},
      {"frame-buffer-size", {"-f", "--frame-buffer-size"}, "", 1},
      {"frame-buffer-on-demand", {"--frame-buffer-on-demand"}, "", 0},
      {"time-shift", {"-t", "--time-shift"}, "", 1},
      {"auto-crop", {"--auto-crop"}, "", 1},
      {"disable-auto-crop", {"--no-auto-crop"}, "", 0},
      {"histogram-window", {"--histogram-window"}, "", 0},
      {"hwaccel", {"--hwaccel"}, "", 1},
      {"left-hwaccel", {"--left-hwaccel"}, "", 1},
      {"right-hwaccel", {"--right-hwaccel"}, "", 1},
      {"no-settings-file", {"--no-settings-file"}, "", 0},
  }};
  return parser;
}

std::vector<std::string> split(const std::string& text) {
  std::vector<std::string> tokens;
  std::istringstream in(text);
  std::string token;
  while (in >> token) {
    tokens.push_back(token);
  }
  return tokens;
}

void test_drop_options() {
  const argagg::parser& p = test_parser();
  check_tokens(drop_options(split("--hwaccel none left.mkv right.mkv"), p, {"hwaccel"}), "left.mkv right.mkv", "a long option and its value go");
  check_tokens(drop_options(split("--hwaccel=none -v left.mkv right.mkv"), p, {"hwaccel"}), "-v left.mkv right.mkv", "the --opt=value form goes");
  check_tokens(drop_options(split("-f 30 left.mkv right.mkv"), p, {"frame-buffer-size"}), "left.mkv right.mkv", "a short option and its value go");
  check_tokens(drop_options(split("-f30 left.mkv right.mkv"), p, {"frame-buffer-size"}), "left.mkv right.mkv", "a short option with its value attached goes");
  check_tokens(drop_options(split("-vbf 30 left.mkv right.mkv"), p, {"10-bpc"}), "-vf 30 left.mkv right.mkv", "only the dropped letter leaves a group");
  check_tokens(drop_options(split("-vbf 30 left.mkv right.mkv"), p, {"frame-buffer-size"}), "-vb left.mkv right.mkv", "the last letter of a group takes its value with it");
  check_tokens(drop_options(split("-bf30 left.mkv right.mkv"), p, {"frame-buffer-size"}), "-b left.mkv right.mkv", "an attached value inside a group goes with its letter");
  check_tokens(drop_options(split("-b left.mkv right.mkv"), p, {"10-bpc"}), "left.mkv right.mkv", "a group that becomes empty disappears");
  check_tokens(drop_options(split("-t --hwaccel left.mkv right.mkv"), p, {"hwaccel"}), "-t --hwaccel left.mkv right.mkv", "a value that looks like a flag is a value");
  check_tokens(drop_options(split("-v -- --hwaccel right.mkv"), p, {"hwaccel"}), "-v -- --hwaccel right.mkv", "after -- everything is positional");
  check_tokens(drop_options(split("--unknown left.mkv right.mkv"), p, {"hwaccel"}), "--unknown left.mkv right.mkv", "an unknown option stays for the parser to report");
  check_tokens(drop_options(split("--hwaccel cuda --hwaccel none left.mkv right.mkv"), p, {"hwaccel"}), "left.mkv right.mkv", "every occurrence goes");
  check_tokens(drop_options(split("-m vstack left.mkv -f 20 right.mkv"), p, {"hwaccel"}), "-m vstack left.mkv -f 20 right.mkv", "nothing to drop keeps the list as it is");
}

void test_option_names() {
  const argagg::parser& p = test_parser();
  const std::set<std::string> hw = restart_option_names("hwaccel", p);
  check(hw == std::set<std::string>({"hwaccel", "left-hwaccel", "right-hwaccel"}), "hardware decoding stands for both sides and each side");
  check(restart_option_names("auto-crop", p) == std::set<std::string>({"auto-crop", "disable-auto-crop"}), "the black bar crop also drops --no-auto-crop");
  check(restart_option_names("frame-buffer-size", p) == std::set<std::string>({"frame-buffer-size"}), "the frame buffer size is one option");
  check(restart_option_names("10-bpc", p) == std::set<std::string>({"10-bpc"}), "10-bpc is one flag");
  check(restart_option_names("not-a-key", p).empty(), "an unknown key has no option");
}

void test_rebuild() {
  const argagg::parser& p = test_parser();
  {
    // Launched with --hwaccel none, the user picks Auto: the option goes and Auto writes nothing (the built-in default).
    SettingsStore store;
    store.set("hwaccel", "auto");
    check_tokens(rebuild_restart_tokens(split("--hwaccel none -v left.mkv right.mkv"), p, store, {"hwaccel"}), "-v left.mkv right.mkv", "a changed setting removes its command-line option");
  }
  {
    SettingsStore store;
    store.set("hwaccel", "none");
    store.set("frame-buffer-size", "30");
    check_tokens(rebuild_restart_tokens(split("--left-hwaccel cuda -f 100 -b left.mkv right.mkv"), p, store, {"hwaccel"}), "-f 100 -b left.mkv right.mkv --hwaccel none",
                 "the changed setting is appended; an unchanged option stays even when the store has another value");
  }
  {
    // With --no-settings-file the store is not applied: the appended tokens still carry the change.
    SettingsStore store;
    store.set("frame-buffer-size", "30");
    check_tokens(rebuild_restart_tokens(split("--no-settings-file -f 100 left.mkv right.mkv"), p, store, {"frame-buffer-size"}), "--no-settings-file left.mkv right.mkv --frame-buffer-size 30", "the change wins over --no-settings-file");
  }
  {
    SettingsStore store;
    store.set("10-bpc", "off");
    check_tokens(rebuild_restart_tokens(split("-vb left.mkv right.mkv"), p, store, {"10-bpc"}), "-v left.mkv right.mkv", "a flag turned off is removed from a group");
  }
  {
    SettingsStore store;
    store.set("frame-buffer-on-demand", "on");
    check_tokens(rebuild_restart_tokens(split("-a pp left.mkv right.mkv"), p, store, {"frame-buffer-on-demand"}), "left.mkv right.mkv --frame-buffer-on-demand", "the on-demand history drops an auto-loop option");
  }
  {
    SettingsStore store;
    store.set("auto-loop-mode", "on");
    check_tokens(rebuild_restart_tokens(split("--frame-buffer-on-demand left.mkv right.mkv"), p, store, {"auto-loop-mode"}), "left.mkv right.mkv --auto-loop-mode on", "auto-loop drops the on-demand history option");
  }
  {
    SettingsStore store;
    store.set("auto-crop", "auto");
    check_tokens(rebuild_restart_tokens(split("--no-auto-crop left.mkv right.mkv"), p, store, {"auto-crop"}), "left.mkv right.mkv --auto-crop auto", "the crop choice replaces --no-auto-crop");
  }
  {
    SettingsStore store;
    store.set("histogram-window", "on");
    check_tokens(rebuild_restart_tokens(split("-v -- left.mkv right.mkv"), p, store, {"histogram-window"}), "-v --histogram-window -- left.mkv right.mkv", "appended options go before --");
  }
  {
    // A key erased by a reset writes nothing: the built-in default applies.
    SettingsStore store;
    check_tokens(rebuild_restart_tokens(split("-f 100 left.mkv right.mkv"), p, store, {"frame-buffer-size"}), "left.mkv right.mkv", "a reset setting goes back to the default");
  }
}

}  // namespace

int main() {
  test_drop_options();
  test_option_names();
  test_rebuild();
  if (failures != 0) {
    std::fprintf(stderr, "test_restart_args: %d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("test_restart_args: all checks passed\n");
  return EXIT_SUCCESS;
}
