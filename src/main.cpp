#define SDL_MAIN_HANDLED
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <stdexcept>
#include <vector>
#include "argagg.h"
#include "controls.h"
#include "font_selection.h"
#include "hw_accel_auto.h"
#include "perf_metrics.h"
#include "runtime_notes.h"
#include "restart_args.h"
#include "restart_state.h"
#include "settings_store.h"
#include "side_aware_logger.h"
#include "string_utils.h"
#include "version.h"
#include "video_compare.h"
#include "vmaf_calculator.h"

static const std::string AUTO_OPTIONS_FILE_NAME = "video-compare.opt";

static const std::regex POSITIVE_NUMBER_RE("^([0-9]+([.][0-9]*)?|[.][0-9]+)$");
static const std::regex SIGNED_NUMBER_RE("^[+-]?([0-9]+([.][0-9]*)?|[.][0-9]+)$");
static const std::regex UNSIGNED_INTEGER_RE("^(\\d+)$");
static const std::regex OPTIONAL_DIMS_RE("(\\d*)x(\\d*)");
static const std::regex REQUIRED_DIMS_RE("^(\\d+)x(\\d+)$");

#ifdef _WIN32
#include <Windows.h>
#undef RELATIVE
#include "shell_launcher_args.h"
#include "utf8_win.h"

// Credits to Mircea Neacsu, https://github.com/neacsum/utf8
char** get_argv(int* argc, char** argv) {
  char** uargv = nullptr;
  wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), argc);
  if (wargv) {
    uargv = new char*[*argc];
    for (int i = 0; i < *argc; i++) {
      int nc = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, 0, 0, 0, 0);
      uargv[i] = new char[nc + 1];
      WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, uargv[i], nc, 0, 0);
    }
    LocalFree(wargv);
  }
  return uargv;
}

void free_argv(int argc, char** argv) {
  for (int i = 0; i < argc; i++) {
    delete argv[i];
  }
  delete argv;
}

// video-compare.exe opened from Explorer (double-click, or one video dropped on it) has a console window of its own and nothing to
// compare: hand over to video-compare-shell.exe, which asks for the videos in a file dialog, instead of flashing the usage text.
// Returns true when the launcher was started. Started from a terminal (the console is shared), nothing changes.
bool hand_over_to_file_dialog(const int argc, char** argv) {
  const bool no_arguments = argc == 1;
  const bool one_file = argc == 2 && argv[1] != nullptr && argv[1][0] != '-';
  if (!no_arguments && !one_file) {
    return false;
  }
  DWORD processes[2];
  if (GetConsoleProcessList(processes, 2) != 1) {
    return false;
  }
  std::wstring folder(32768, L'\0');
  folder.resize(GetModuleFileNameW(nullptr, &folder[0], static_cast<DWORD>(folder.size())));
  const size_t slash = folder.find_last_of(L"\\/");
  folder = slash == std::wstring::npos ? std::wstring() : folder.substr(0, slash + 1);
  const std::wstring program = folder + L"video-compare-shell.exe";
  if (GetFileAttributesW(program.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  std::wstring command_line = quote_command_line_argument(program);
  if (one_file) {
    command_line += L" --explorer-compare-with " + quote_command_line_argument(utf8_to_wide(argv[1]));
  }
  ShowWindow(GetConsoleWindow(), SW_HIDE);
  STARTUPINFOW startup;
  ZeroMemory(&startup, sizeof(startup));
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process;
  ZeroMemory(&process, sizeof(process));
  if (CreateProcessW(program.c_str(), &command_line[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) == 0) {
    ShowWindow(GetConsoleWindow(), SW_SHOW);
    return false;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
}
#else
#define UNUSED(x) (void)(x)

char** get_argv(const int* argc, char** argv) {
  UNUSED(argc);
  return argv;
}

void free_argv(int argc, char** argv) {
  UNUSED(argc);
  UNUSED(argv);
}
#endif

std::vector<std::string> read_options_file(const std::string& path) {
  std::ifstream input(path);
  if (!input) {
    throw std::logic_error{"Cannot open options file: " + path};
  }

  std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  return tokenize_command_line_options(contents);
}

std::vector<std::string> read_auto_options_file_if_present(bool enabled) {
  if (!enabled) {
    return {};
  }

  std::ifstream probe(AUTO_OPTIONS_FILE_NAME);
  if (!probe) {
    return {};
  }

  return read_options_file(AUTO_OPTIONS_FILE_NAME);
}

std::vector<std::string> expand_options_files(const argagg::option_results& results) {
  std::vector<std::string> extra_args;

  for (const auto& result : results.all) {
    if (!result) {
      throw std::logic_error{"Missing file path after --options-file"};
    }

    auto file_args = read_options_file(result.arg);
    extra_args.insert(extra_args.end(), file_args.begin(), file_args.end());
  }

  return extra_args;
}

int64_t parse_source_start_frame_hint(const std::string& file_name) {
  const size_t basename_pos = file_name.find_last_of("/\\");
  std::string basename = basename_pos == std::string::npos ? file_name : file_name.substr(basename_pos + 1);

  const size_t extension_pos = basename.find_last_of('.');
  if (extension_pos != std::string::npos) {
    basename = basename.substr(0, extension_pos);
  }

  static const std::regex frame_hint_re("(^|[^A-Za-z0-9])[Ff]([0-9]+)($|[^A-Za-z0-9])");

  int64_t source_start_frame = -1;
  for (auto it = std::sregex_iterator(basename.begin(), basename.end(), frame_hint_re); it != std::sregex_iterator(); ++it) {
    const std::string frame_number = (*it)[2].str();
    try {
      source_start_frame = std::stoll(frame_number);
    } catch (const std::exception&) {
      throw std::logic_error{"Cannot parse source start frame hint in file name: " + file_name};
    }
  }

  return source_start_frame;
}

void print_controls() {
  std::cout << format_controls_text() << std::flush;
}

void find_matching_video_filters(const std::string& search_string) {
  const AVFilter* filter = nullptr;
  void* i = 0;

  std::cout << "Filters:" << std::endl << std::endl;

  while ((filter = av_filter_iterate(&i))) {
#if (LIBAVFILTER_VERSION_INT < AV_VERSION_INT(8, 24, 100))
    if (avfilter_pad_count(filter->inputs) >= 1 && avfilter_pad_count(filter->outputs) >= 1) {
#else
    if (avfilter_filter_pad_count(filter, 0) >= 1 && avfilter_filter_pad_count(filter, 1) >= 1) {
#endif
      if (avfilter_pad_get_type(filter->inputs, 0) == AVMEDIA_TYPE_VIDEO && avfilter_pad_get_type(filter->outputs, 0) == AVMEDIA_TYPE_VIDEO) {
        std::string filter_name(filter->name);
        std::string filter_description(filter->description);

        auto name_it = string_ci_find(filter_name, search_string);
        auto description_it = string_ci_find(filter_description, search_string);

        if (name_it != filter_name.end() || description_it != filter_description.end()) {
          std::cout << string_sprintf(" %-20s %s", filter_name.c_str(), filter_description.c_str()) << std::endl;
        }
      }
    }
  }
}

void find_matching_video_demuxers(const std::string& search_string) {
  const AVInputFormat* demuxer = nullptr;
  void* i = 0;

  std::cout << "Demuxers:" << std::endl << std::endl;

  while ((demuxer = av_demuxer_iterate(&i))) {
    std::string demuxer_name(demuxer->name);
    std::string demuxer_long_name(demuxer->long_name);

    auto name_it = string_ci_find(demuxer_name, search_string);
    auto long_name_it = string_ci_find(demuxer_long_name, search_string);

    if (name_it != demuxer_name.end() || long_name_it != demuxer_long_name.end()) {
      std::cout << string_sprintf(" %-24s %s", demuxer_name.c_str(), demuxer_long_name.c_str()) << std::endl;
    }
  }
}

void find_matching_input_protocols(const std::string& search_string) {
  const char* protocol = nullptr;
  void* i = 0;

  std::cout << "Input protocols:" << std::endl << std::endl;

  while ((protocol = avio_enum_protocols(&i, 0))) {
    std::string protocol_name(protocol);

    auto name_it = string_ci_find(protocol_name, search_string);

    if (name_it != protocol_name.end()) {
      std::cout << string_sprintf(" %s", protocol_name.c_str()) << std::endl;
    }
  }
}

void find_matching_video_decoders(const std::string& search_string) {
  const AVCodec* codec = nullptr;
  void* i = 0;

  std::cout << "Decoders:" << std::endl;
  std::cout << " A.. = Backed by hardware implementation" << std::endl;
  std::cout << " .Y. = Potentially backed by a hardware implementation, but not necessarily" << std::endl;
  std::cout << " ..X = Decoder is experimental" << std::endl << std::endl;

  while ((codec = av_codec_iterate(&i))) {
    if (codec->type == AVMEDIA_TYPE_VIDEO && av_codec_is_decoder(codec)) {
      std::string codec_name(codec->name);
      std::string codec_long_name(codec->long_name);

      auto name_it = string_ci_find(codec_name, search_string);
      auto long_name_it = string_ci_find(codec_long_name, search_string);

      if (name_it != codec_name.end() || long_name_it != codec_long_name.end()) {
        std::string capability = (codec->capabilities & AV_CODEC_CAP_HARDWARE) ? "A" : ".";
        capability += (codec->capabilities & AV_CODEC_CAP_HYBRID) ? "Y" : ".";
        capability += (codec->capabilities & AV_CODEC_CAP_EXPERIMENTAL) ? "X" : ".";

        std::cout << string_sprintf(" %s %-18s %s", capability.c_str(), codec_name.c_str(), codec_long_name.c_str()) << std::endl;
      }
    }
  }
}

void find_matching_hw_accels(const std::string& search_string) {
  AVHWDeviceType type = AV_HWDEVICE_TYPE_NONE;

  std::cout << "Hardware acceleration methods:" << std::endl << std::endl;

  while ((type = av_hwdevice_iterate_types(type)) != AV_HWDEVICE_TYPE_NONE) {
    std::string hw_accel_method(av_hwdevice_get_type_name(type));

    auto name_it = string_ci_find(hw_accel_method, search_string);

    if (name_it != hw_accel_method.end()) {
      std::cout << string_sprintf(" %s", hw_accel_method.c_str()) << std::endl;
    }
  }
}

TimeShiftConfig parse_time_shift(const std::string& time_shift_arg) {
  TimeShiftConfig config;

  // Check if it's a simple number or time format, treat it as an offset
  try {
    const double offset = parse_timestamps_to_seconds(time_shift_arg);
    config.offset_ms = static_cast<int64_t>(offset * 1000.0);
    return config;
  } catch (const std::logic_error& e) {
    // If parsing as time format fails, continue with multiplier parsing
  }

  // Parse new format: [xmultiplier][+/-offset]
  std::string remaining = time_shift_arg;

  // Parse multiplier if present
  if (remaining[0] == 'x') {
    remaining = remaining.substr(1);  // Remove 'x'

    // Find the end of the multiplier (either end of string or start of offset)
    size_t multiplier_end = remaining.find_first_of("+-");
    if (multiplier_end == std::string::npos) {
      multiplier_end = remaining.length();
    }

    const std::string multiplier_str = remaining.substr(0, multiplier_end);
    remaining = remaining.substr(multiplier_end);

    // Check if it's a rational fraction (e.g., "25/24")
    size_t slash_pos = multiplier_str.find('/');
    if (slash_pos != std::string::npos) {
      std::string numerator_str = multiplier_str.substr(0, slash_pos);
      std::string denominator_str = multiplier_str.substr(slash_pos + 1);

      if (!std::regex_match(numerator_str, POSITIVE_NUMBER_RE) || !std::regex_match(denominator_str, POSITIVE_NUMBER_RE)) {
        throw std::logic_error{"Cannot parse time shift multiplier; numerator and denominator must be valid postive numbers"};
      }

      const double numerator = parse_strict_double(numerator_str);
      const double denominator = parse_strict_double(denominator_str);

      if (denominator == 0) {
        throw std::logic_error{"Cannot parse time shift multiplier; denominator cannot be zero"};
      }

      av_reduce(&config.multiplier.num, &config.multiplier.den, std::round(numerator * 10000), std::round(denominator * 10000), 1000000);
    } else {
      if (!std::regex_match(multiplier_str, POSITIVE_NUMBER_RE)) {
        throw std::logic_error{"Cannot parse time shift multiplier; must be a valid positive number"};
      }

      config.multiplier = av_d2q(parse_strict_double(multiplier_str), 1000000);
    }

    // Prevent division by zero in inverse multiplier
    if (config.multiplier.num == 0) {
      throw std::runtime_error("Multiplier cannot be zero");
    }
  }

  // Parse offset if present
  if (!remaining.empty()) {
    try {
      double offset = parse_timestamps_to_seconds(remaining);
      config.offset_ms = static_cast<int64_t>(offset * 1000.0);
    } catch (const std::logic_error& e) {
      throw std::logic_error{"Cannot parse time shift offset: " + std::string(e.what())};
    }
  }

  return config;
}

const std::string get_nth_token_or_empty(const std::string& options_string, const char delimiter, const size_t n) {
  auto tokens = string_split(options_string, delimiter);

  return tokens.size() > n ? tokens[n] : "";
}

AVDictionary* upsert_avdict_options(AVDictionary* dict, const std::string& options_string) {
  auto options = string_split(options_string, ',');

  for (auto option : options) {
    auto key_value_pair = string_split(option, '=');

    if (key_value_pair.size() != 2) {
      throw std::logic_error{"key=value expected for option"};
    }

    av_dict_set(&dict, key_value_pair[0].c_str(), key_value_pair[1].c_str(), 0);
  }

  return dict;
}

AVDictionary* create_default_demuxer_options() {
  AVDictionary* demuxer_options = nullptr;
  av_dict_set(&demuxer_options, "analyzeduration", "100000000", 0);
  av_dict_set(&demuxer_options, "probesize", "100000000", 0);

  return demuxer_options;
}

static const std::string PLACEHOLDER("__");
static const std::regex PLACEHOLDER_REGEX(PLACEHOLDER);

static inline bool contains_placeholder(const std::string& str) {
  return str.find(PLACEHOLDER) != std::string::npos;
}

std::string safe_replace_placeholder(const std::string& template_str, const std::string& replacement, const std::string& type) {
  if (contains_placeholder(template_str) && contains_placeholder(replacement)) {
    throw std::logic_error{"Unable to replace placeholder in " + type + ": replacement contains an unresolved placeholder."};
  }

  return replacement.empty() ? template_str : std::regex_replace(template_str, PLACEHOLDER_REGEX, replacement, std::regex_constants::format_first_only);
}

void resolve_mutual_placeholders(std::string& left, std::string& right, const std::string& type, bool only_replace_full_placeholder = false) {
  if ((contains_placeholder(left) && right.empty()) || (left.empty() && contains_placeholder(right))) {
    throw std::logic_error{"Cannot resolve placeholder in " + type + ": the other is empty and cannot be substituted."};
  }

  if (only_replace_full_placeholder) {
    if ((left == PLACEHOLDER) && (right == PLACEHOLDER)) {
      throw std::logic_error{"Cannot resolve placeholder in " + type + ": the other is also a placeholder."};
    } else if (left == PLACEHOLDER) {
      left = right;
    } else if (right == PLACEHOLDER) {
      right = left;
    }
  } else {
    if (contains_placeholder(left)) {
      left = safe_replace_placeholder(left, right, type);
    } else if (contains_placeholder(right)) {
      right = safe_replace_placeholder(right, left, type);
    }
  }
}

ConversionFit parse_conversion_fit(const std::string& mode) {
  if (mode.empty() || mode == "stretch") {
    return ConversionFit::Stretch;
  } else if (mode == "native") {
    return ConversionFit::Native;
  } else {
    throw std::logic_error{"Cannot parse conversion fit (valid options: stretch, native)"};
  }
}

Display::AspectLockMode parse_aspect_lock_mode(const std::string& mode) {
  if (mode.empty() || mode == "off") {
    return Display::AspectLockMode::Off;
  } else if (mode == "window") {
    return Display::AspectLockMode::Window;
  } else if (mode == "content") {
    return Display::AspectLockMode::Content;
  } else {
    throw std::logic_error{"Cannot parse aspect lock mode (valid options: off, window, content)"};
  }
}

AppIcon parse_app_icon_option(const std::string& value) {
  AppIcon icon = AppIcon::Split;
  if (!parse_app_icon(value, &icon)) {
    throw std::logic_error{"Cannot parse app icon (valid options: split, loupe, pixels, diagonal)"};
  }
  return icon;
}

Display::AspectViewMode parse_aspect_view_mode(const std::string& mode) {
  if (mode.empty() || mode == "stretch") {
    return Display::AspectViewMode::Stretch;
  } else if (mode == "original") {
    return Display::AspectViewMode::Original;
  } else if (mode == "dynamic") {
    return Display::AspectViewMode::Dynamic;
  } else if (mode == "16:9" || mode == "16x9") {
    return Display::AspectViewMode::Preset16x9;
  } else if (mode == "4:3" || mode == "4x3") {
    return Display::AspectViewMode::Preset4x3;
  } else if (mode == "1:1" || mode == "1x1") {
    return Display::AspectViewMode::Preset1x1;
  } else {
    throw std::logic_error{"Cannot parse aspect view mode (valid options: stretch, original, dynamic, 16:9, 4:3, 1:1)"};
  }
}

AutoCropMode parse_auto_crop_mode(const std::string& mode) {
  if (mode.empty() || mode == "auto") {
    return AutoCropMode::Auto;
  } else if (mode == "dimension") {
    return AutoCropMode::Dimension;
  } else if (mode == "off") {
    return AutoCropMode::Off;
  } else {
    throw std::logic_error{"Cannot parse auto crop mode (valid options: auto, dimension, off)"};
  }
}

// --tone-map-mode: off | mobius | bt2390 (auto and on are silent aliases of mobius; rel maps to mobius with a warning).
ToneMode parse_tone_map_mode_value(const std::string& value) {
  if (value.empty()) {
    return ToneMode::Mobius;
  }
  if (value == "rel") {
    std::cerr << "Warning: tone map mode 'rel' no longer exists; using 'mobius'" << std::endl;
    return ToneMode::Mobius;
  }
  ToneMode mode = ToneMode::Mobius;
  if (!parse_tone_mode(value, &mode)) {
    throw std::logic_error{"Cannot parse tone mapping mode (valid options: off, mobius, bt2390)"};
  }
  return mode;
}

// The mode is one shared value: with the old left:right syntax, the left value wins.
ToneMode parse_tone_map_mode_spec(const std::string& spec) {
  if (spec.find(':') != std::string::npos) {
    const std::string left = spec.substr(0, spec.find(':'));
    std::cerr << "Warning: --tone-map-mode is now a single value shared by all inputs; ignoring the part after ':' and using '" << left << "'" << std::endl;
    return parse_tone_map_mode_value(left);
  }
  return parse_tone_map_mode_value(spec);
}

double parse_tone_exposure(const std::string& value) {
  if (!std::regex_match(value, SIGNED_NUMBER_RE)) {
    throw std::logic_error{"Cannot parse tone exposure; must be a number of EV between -3 and 3, e.g. 0.5 or -1"};
  }
  const double ev = parse_strict_double(value);
  if (ev < TONE_EXPOSURE_MIN_EV || ev > TONE_EXPOSURE_MAX_EV) {
    throw std::logic_error{"Tone exposure must be between -3 and 3 EV"};
  }
  const double snapped = std::round(ev / TONE_EXPOSURE_STEP_EV) * TONE_EXPOSURE_STEP_EV;
  if (std::fabs(snapped - ev) > 1e-9) {
    std::cerr << string_sprintf("Warning: tone exposure %.3f EV rounded to the nearest 0.5 EV step (%+.1f EV)", ev, snapped) << std::endl;
  }
  return snapped + 0.0;
}

// Options removed by the shared display transform, with the replacement to suggest.
const std::vector<std::pair<std::string, std::string>>& removed_tone_options() {
  static const std::vector<std::pair<std::string, std::string>> removed = {
      {"tone-map-curve", "the shared display transform has no per-curve choice; use --tone-map-mode mobius|bt2390"},
      {"tone-map-engine", "libplacebo/zscale tone mapping engines no longer exist; use --tone-map-mode mobius|bt2390"},
      {"libplacebo-map", "libplacebo tone mapping no longer exists; use --tone-map-mode mobius|bt2390"},
      {"libplacebo-peak-detect", "dynamic peak detection no longer exists (the transform is static); use --tone-peak-nits for the BT.2390 peak"},
      {"libplacebo-dolbyvision", "Dolby Vision metadata is ignored; profile 5 sources are converted by libplacebo automatically"},
      {"boost-tone", "use --tone-exposure (EV, -3..3)"},
      {"tone-map-algorithm", "the shared display transform replaces upstream's FFmpeg tonemap algorithms; use --tone-map-mode mobius|bt2390"},
      {"left-peak-nits", "use --tone-peak-nits (one shared BT.2390 source peak)"},
      {"right-peak-nits", "use --tone-peak-nits (one shared BT.2390 source peak)"},
      {"peak-nits", "use --tone-peak-nits (one shared BT.2390 source peak)"},
  };
  return removed;
}

bool parse_on_off_bool(const std::string& value, const std::string& option_name) {
  if (value.empty() || value == "off" || value == "false" || value == "0" || value == "no") {
    return false;
  } else if (value == "on" || value == "true" || value == "1" || value == "yes") {
    return true;
  } else {
    throw std::logic_error{"Cannot parse " + option_name + " (valid options: on, off, true, false, 1, 0)"};
  }
}

SeekMode parse_seek_mode(const std::string& mode) {
  if (mode.empty() || mode == "responsive") {
    return SeekMode::Responsive;
  } else if (mode == "legacy") {
    return SeekMode::Legacy;
  } else {
    throw std::logic_error{"Cannot parse seek mode (valid options: responsive, legacy)"};
  }
}

SeekAccuracy parse_seek_accuracy(const std::string& mode) {
  if (mode.empty() || mode == "keyframe") {
    return SeekAccuracy::Keyframe;
  } else if (mode == "exact") {
    return SeekAccuracy::Exact;
  } else if (mode == "hybrid") {
    return SeekAccuracy::Hybrid;
  } else {
    throw std::logic_error{"Cannot parse seek accuracy (valid options: exact, hybrid, keyframe)"};
  }
}

unsigned parse_peak_nits(const std::string& nits_str) {
  if (nits_str.empty()) {
    return 0;
  }
  if (!std::regex_match(nits_str, UNSIGNED_INTEGER_RE)) {
    throw std::logic_error{"Cannot parse peak nits (required format: [number], e.g. 400, 850 or 1000)"};
  }
  int nits = std::stoi(nits_str);
  if (nits < 1) {
    throw std::logic_error{"Peak nits must be at least 1"};
  }
  if (nits > 10000) {
    throw std::logic_error{"Peak nits must not be more than 10000"};
  }
  return static_cast<unsigned>(nits);
}

// Parse an FFmpeg parameter spec string (format: "name[:options]" or "name:device:options" for hwaccel)
// Returns the main value and sets options in the provided AVDictionary
// For hwaccel with join_tokens_0_and_1=true, joins tokens 0 and 1 as the main value
std::string parse_ffmpeg_param_spec(const std::string& spec, const std::string& template_spec, AVDictionary*& options, const std::string& type_name, int options_token_idx, bool use_default_demuxer_opts, bool join_tokens_0_and_1) {
  std::string result = safe_replace_placeholder(spec, template_spec, type_name);
  AVDictionary* base_dict = options;
  if (!base_dict && use_default_demuxer_opts) {
    base_dict = create_default_demuxer_options();
  }
  options = upsert_avdict_options(base_dict, get_nth_token_or_empty(result, ':', options_token_idx));
  if (join_tokens_0_and_1) {
    return string_join({get_nth_token_or_empty(result, ':', 0), get_nth_token_or_empty(result, ':', 1)}, ":");
  } else {
    return get_nth_token_or_empty(result, ':', 0);
  }
}

// Parse right video specification with :: separator
// Format: filename[::key=value[::key=value...]]
struct RightVideoSpec {
  std::string file_name;
  std::map<std::string, std::string> params;
};

RightVideoSpec parse_right_video_spec(const std::string& spec) {
  RightVideoSpec result;
  size_t pos = spec.find("::");

  if (pos == std::string::npos) {
    result.file_name = spec;
    return result;
  }

  result.file_name = spec.substr(0, pos);
  size_t start = pos + 2;

  while (start < spec.length()) {
    size_t next_sep = spec.find("::", start);
    std::string part = (next_sep == std::string::npos) ? spec.substr(start) : spec.substr(start, next_sep - start);
    start = (next_sep == std::string::npos) ? spec.length() : next_sep + 2;

    size_t eq_pos = part.find('=');
    if (eq_pos != std::string::npos) {
      result.params[part.substr(0, eq_pos)] = part.substr(eq_pos + 1);
    } else if (!part.empty()) {
      result.params[part] = "";
    }
  }

  return result;
}

void apply_right_video_spec(InputVideo& video, const RightVideoSpec& spec, const InputVideo& template_video) {
  auto get_param = [&](const std::string& key) -> const std::string* {
    auto it = spec.params.find(key);
    return (it != spec.params.end()) ? &it->second : nullptr;
  };

  if (const std::string* val = get_param("filters")) {
    video.video_filters = safe_replace_placeholder(*val, template_video.video_filters, "filter specification");
  }
  if (const std::string* val = get_param("color-space")) {
    video.color_space = *val;
  }
  if (const std::string* val = get_param("color-range")) {
    video.color_range = *val;
  }
  if (const std::string* val = get_param("color-primaries")) {
    video.color_primaries = *val;
  }
  if (const std::string* val = get_param("color-trc")) {
    video.color_trc = *val;
  }

  if (const std::string* val = get_param("decoder")) {
    video.decoder = parse_ffmpeg_param_spec(*val, template_video.decoder, video.decoder_options, "decoder", 1, false, false);
  }
  if (const std::string* val = get_param("demuxer")) {
    video.demuxer = parse_ffmpeg_param_spec(*val, template_video.demuxer, video.demuxer_options, "demuxer", 1, true, false);
  }
  if (const std::string* val = get_param("hwaccel")) {
    video.hw_accel_spec = parse_ffmpeg_param_spec(*val, template_video.hw_accel_spec, video.hw_accel_options, "hardware acceleration", 2, false, true);
    normalize_none_hw_accel_spec(video.hw_accel_spec);
  }

  if (get_param("tone-map-mode") != nullptr) {
    std::cerr << "Warning: the tone map mode is shared by all inputs; ignoring '::tone-map-mode' in the right video specification (use --tone-map-mode)" << std::endl;
  }
  for (const auto& removed : removed_tone_options()) {
    if (get_param(removed.first) != nullptr) {
      throw std::logic_error{"Option '" + removed.first + "' in the right video specification was removed: " + removed.second};
    }
  }
}

// Parses an argument list (program name first). The results point into `args`, which must outlive them.
static argagg::parser_results parse_arguments(const argagg::parser& parser, std::vector<std::string>& args) {
  std::vector<char*> pointers;
  pointers.reserve(args.size());
  for (auto& arg : args) {
    pointers.push_back(const_cast<char*>(arg.c_str()));
  }
  return parser.parse(static_cast<int>(pointers.size()), pointers.data());
}

// The value each Restart setting has in this run, by settings key, from the final options (Display::set_session_setting_values): a
// Restart row of the settings dialog shows it until the user changes it, and "Restart now" appears when they differ.
static std::map<std::string, std::string> session_restart_setting_values(const VideoCompareConfig& config, const argagg::parser_results& args) {
  std::map<std::string, std::string> values;
  const auto on_off = [](const bool on) { return std::string(on ? "on" : "off"); };
  values["10-bpc"] = on_off(config.use_10_bpc);
  values["auto-crop"] = config.auto_crop_mode == AutoCropMode::Off ? "off" : (config.auto_crop_mode == AutoCropMode::Dimension ? "dimension" : "auto");
  values["frame-buffer-size"] = std::to_string(config.frame_buffer_size);
  values["frame-buffer-on-demand"] = on_off(config.frame_buffer_on_demand);
  values["hwaccel"] = args["hwaccel"] ? static_cast<const std::string&>(args["hwaccel"]) : std::string("auto");
  values["histogram-window"] = on_off(config.scopes.histogram);
  values["vectorscope-window"] = on_off(config.scopes.vectorscope);
  values["waveform-window"] = on_off(config.scopes.waveform);
  return values;
}

// "Restart now": the next session starts as the previous one was left (docs/restart-settings-plan.md). The changed settings already won
// in the argument list (rebuild_restart_tokens); what follows is the state of the comparison and the live settings as they were.
static void apply_restart_state(VideoCompareConfig& config, const RestartState& restart) {
  const Display::RestartView& view = restart.view;
  const auto changed = [&](const char* key) { return restart.changed_keys.count(key) != 0; };
  if (view.valid) {
    config.display_mode = view.mode;
    config.aspect_lock_mode = view.aspect_lock;
    config.aspect_view_mode = view.aspect_view;
    config.ui_scale.automatic = view.ui_scale_auto;
    config.ui_scale.value = view.ui_scale;
    config.font_selection = view.font;
    config.app_icon = view.icon;
    config.bilinear_texture_filtering = view.bilinear;
    config.fast_input_alignment = view.fast_alignment;
    config.wheel_sensitivity = view.wheel_sensitivity;
    config.show_rates = view.fps_pinned;
    config.start_in_subtraction_mode = view.subtraction;
    config.start_in_fullscreen = view.fullscreen;
    if (view.window_known) {
      // The same place and size (the "last size and position" path of the settings); a maximized window is maximized again afterwards.
      config.window_size = std::make_tuple(view.window_w, view.window_h);
      config.fit_window_to_usable_bounds = false;
      config.display_number = -1;
      config.window_size_from_settings = true;
      config.saved_window_placement.position_known = true;
      config.saved_window_placement.x = view.window_x;
      config.saved_window_placement.y = view.window_y;
      config.saved_window_placement.display_known = view.display_known;
      config.saved_window_placement.display = view.display;
    }
  }
  config.tone = restart.tone;
  config.dither = restart.dither;
  if (!changed("10-bpc")) {
    config.use_10_bpc = restart.use_10_bpc;  // the B key switches it while the program runs
  }
  config.seek_mode = restart.seek_mode;
  config.seek_accuracy = restart.seek_accuracy;
  if (!config.frame_buffer_on_demand) {
    config.auto_loop_mode = restart.auto_loop_mode;
  }
  if (!changed("histogram-window")) {
    config.scopes.histogram = restart.scopes_open[0];
  }
  if (!changed("vectorscope-window")) {
    config.scopes.vectorscope = restart.scopes_open[1];
  }
  if (!changed("waveform-window")) {
    config.scopes.waveform = restart.scopes_open[2];
  }
  config.auto_sync_on_open = false;  // the time shift of the previous session comes back instead
}

// One session: parse the options, build the configuration, run the comparison. *restart holds the state of the previous session when
// this one is a restart, and receives the state for the next one when the user clicks "Restart now" (restart->active stays true).
static int run_session(int argc, char** argv, char** argv_decoded, RestartState* restart) {
  int exit_code = 0;
  std::string settings_error_hint;  // set when settings file values were part of the run, to point at --no-settings-file on an error

  try {
    argagg::parser argparser{
        {{"help", {"-h", "--help"}, "print help and exit", 0},
         {"version", {"-V", "--version"}, "print version and exit", 0},
         {"show-controls", {"-c", "--show-controls"}, "print controls and exit", 0},
         {"verbose", {"-v", "--verbose"}, "enable verbose output, including information such as library versions and rendering details", 0},
         {"options-file", {"-o", "--options-file"}, "read additional command-line options from a file (contents are inserted before other arguments)", 1},
         {"fullscreen", {"-u", "--fullscreen"}, "start in fullscreen mode (desktop fullscreen without changing display mode/refresh rate)", 0},
         {"high-dpi", {"-d", "--high-dpi"}, "high DPI mode: sharp text and 1-to-1 video pixels on scaled displays (e.g. 4K at 150 %) and Retina displays; on by default on Windows, so this only matters elsewhere", 0},
         {"no-high-dpi", {"--no-high-dpi"}, "turn high DPI mode off (on Windows the system then bitmap-stretches the window on scaled displays); saved by the settings dialog", 0},
         {"font", {"-g", "--font"}, "interface font: 'auto' (default: Segoe UI on Windows when installed, otherwise Source Code Pro), 'segoe' (Windows only), 'inter' or 'scp' (Source Code Pro), otherwise load a font file from the specified path and use it for all text (needed for filenames with CJK or other characters Source Code Pro cannot draw)", 1},
         {"ui-scale", {"-U", "--ui-scale"}, "UI scale: 'auto' (default) uses the DPI scale of the display the window is on (1.5 at 150 %) and follows the window to another display, or a fixed multiplier for on-screen text (e.g. 1.25)", 1},
         {"app-icon", {"--app-icon"}, "application icon: 'split' (default), 'loupe', 'pixels' or 'diagonal'", 1},
         {"show-rates", {"--show-rates"}, "keep the frame and UI rates message shown (as if the X key were held); saved by the settings dialog", 0},
         {"10-bpc", {"-b", "--10-bpc"}, "use 10 bits per color component instead of 8", 0},
         {"no-dither", {"--no-dither"}, "disable the static blue-noise dither applied when converting high-bit-depth content to the 8-bit display path (plain rounding is used instead); has no effect with --10-bpc", 0},
         {"fast-alignment", {"-F", "--fast-alignment"}, "toggle fast bilinear scaling for aligning input source resolutions, replacing high-quality bicubic and chroma-accurate interpolation", 0},
         {"bilinear-texture", {"-I", "--bilinear-texture"}, "toggle bilinear video texture interpolation, replacing nearest-neighbor filtering", 0},
         {"subtraction-mode", {"-S", "--subtraction-mode"}, "start in subtraction (difference) view", 0},
         {"display-number", {"-n", "--display-number"}, "open main window on specific display (e.g. 0, 1 or 2); by default the display under the mouse cursor (the primary display when it is unknown)", 1},
         {"display-mode", {"-m", "--mode"}, "display mode (layout), 'split' for split screen (default), 'vstack' for vertical stack, 'hstack' for horizontal stack", 1},
         {"window-size", {"-w", "--window-size"}, "override window size, specified as [width]x[height] (e.g. 800x600, 1280x or x480)", 1},
         {"window-fit-display", {"-W", "--window-fit-display"}, "calculate the window size to fit within the usable display bounds while maintaining the video aspect ratio", 0},
         {"aspect-lock", {"-k", "--aspect-lock"}, "aspect lock mode during resizing: 'content' (default) for current video/content ratio, 'window' for initial window ratio, or 'off'", 1},
         {"aspect-view-mode",
          {"-x", "--aspect-view-mode"},
          "initial aspect view mode: 'stretch' (default), 'original' (shared canvas), 'dynamic' (current reference video display aspect; original left input remains the reference after visual swap), '16:9', '4:3', or '1:1'",
          1},
         {"auto-loop-mode", {"-a", "--auto-loop-mode"}, "auto-loop playback when buffer fills, 'off' for continuous streaming (default), 'on' for forward-only mode, 'pp' for ping-pong mode", 1},
         {"seek-mode", {"--seek-mode"}, "seek behaviour: 'responsive' (default) keeps the UI event loop alive and seeks only the active comparison pair, 'legacy' uses the original full-pipeline blocking seek", 1},
         {"seek-accuracy", {"--seek-accuracy"}, "responsive seek accuracy: 'keyframe' (default) snaps to the fastest rough preview frame, 'hybrid' previews then refines, 'exact' waits for the requested frame", 1},
         {"frame-buffer-size", {"-f", "--frame-buffer-size"}, "frame buffer size (e.g. 10, 70 or 150), default is 50", 1},
         {"frame-buffer-on-demand", {"--frame-buffer-on-demand"}, "keep only the displayed frame in RAM and rebuild the frame buffer history by re-decoding when previous-frame stepping or in-buffer loops are requested (saves a lot of RAM with UHD videos)", 0},
         {"time-shift", {"-t", "--time-shift"}, "shift the time stamps of the right video by a user-specified time offset, optionally with a multiplier (e.g. 0.150, -0.1, x1.04+0.1, x25.025/24-1:30.5); also turns off the automatic sync done when videos with different frame rates are opened", 1},
         {"wheel-sensitivity", {"-s", "--wheel-sensitivity"}, "mouse wheel zoom sensitivity (e.g. 0.5, -1 or 1.7), default is 1 (wheel up zooms in); negative values invert the direction", 1},
         {"color-space", {"-C", "--color-space"}, "set the color space matrix, specified as [matrix] for the same on both sides, or [l-matrix?]:[r-matrix?] for different values (e.g. 'bt709' or 'bt2020nc:'); when the stream is untagged the matrix is assumed to be bt2020nc for HDR (PQ/HLG), smpte170m (BT.601) for SD (height <= 576) and bt709 otherwise", 1},
         {"color-range", {"-A", "--color-range"}, "set the color range, specified as [range] for the same on both sides, or [l-range?]:[r-range?] for different values (e.g. 'tv', ':pc' or 'pc:tv')", 1},
         {"color-primaries", {"-P", "--color-primaries"}, "set the color primaries, specified as [primaries] for the same on both sides, or [l-primaries?]:[r-primaries?] for different values (e.g. 'bt709' or 'bt2020:bt709')", 1},
         {"color-trc", {"-N", "--color-trc"}, "set the transfer characteristics (transfer curve), specified as [trc] for the same on both sides, or [l-trc?]:[r-trc?] for different values (e.g. 'bt709' or 'smpte2084:')", 1},
         {"tone-map-mode", {"-T", "--tone-map-mode"}, "HDR (PQ/HLG) to SDR display transform, one value shared by all inputs: 'mobius' (default; the Mobius curve, peak 10000 nits; 'auto' and 'on' are aliases), 'bt2390' (BT.2408 203 nit white + BT.2390 roll-off up to --tone-peak-nits) or 'off' (Raw HDR: no tone mapping, code values shown as SDR); HDR side data (MaxCLL, mastering display, RPU) is ignored", 1},
         {"tone-peak-nits", {"--tone-peak-nits"}, "source peak luminance in nits for the bt2390 mode, shared by all inputs (1-10000), default is 1000", 1},
         {"tone-exposure", {"--tone-exposure"}, "exposure in EV applied to all inputs before the tone curve (-3 to 3, in 0.5 steps), default is 0; ignored when --tone-map-mode is off", 1},
         {"tone-look", {"--tone-look"}, "preview look in the mobius mode (a brightness/contrast/gamma/saturation tweak): off (default, bare tone map) or on", 1},
         {"tone-map-curve", {"--tone-map-curve"}, "REMOVED: use --tone-map-mode mobius|bt2390", 1},
         {"tone-map-engine", {"--tone-map-engine"}, "REMOVED: use --tone-map-mode mobius|bt2390", 1},
         {"libplacebo-map", {"--libplacebo-map"}, "REMOVED: use --tone-map-mode mobius|bt2390", 1},
         {"libplacebo-peak-detect", {"--libplacebo-peak-detect"}, "REMOVED: the transform is static; see --tone-peak-nits", 1},
         {"libplacebo-dolbyvision", {"--libplacebo-dolbyvision"}, "REMOVED: Dolby Vision metadata is ignored", 1},
         {"left-peak-nits", {"-L", "--left-peak-nits"}, "REMOVED: use --tone-peak-nits", 1},
         {"right-peak-nits", {"-R", "--right-peak-nits"}, "REMOVED: use --tone-peak-nits", 1},
         {"boost-tone", {"-B", "--boost-tone"}, "REMOVED: use --tone-exposure", 1},
         {"tone-map-algorithm", {"-M", "--tone-map-algorithm"}, "REMOVED (upstream clip/mobius/hable/reinhard FFmpeg tonemap): use --tone-map-mode mobius|bt2390", 1},
         {"filters", {"-i", "--filters"}, "specify a comma-separated list of FFmpeg filters to be applied to both sides (e.g. scale=1920:-2,delogo=x=10:y=10:w=100:h=70)", 1},
         {"left-filters", {"-l", "--left-filters"}, "specify a comma-separated list of FFmpeg filters to be applied to the left video (e.g. format=gray,crop=iw:ih-240)", 1},
         {"right-filters", {"-r", "--right-filters"}, "specify a comma-separated list of FFmpeg filters to be applied to the right video (e.g. yadif,hqdn3d,pad=iw+320:ih:160:0)", 1},
         {"auto-crop", {"--auto-crop"}, "set automatic crop detection mode (auto, dimension, off); default is auto", 1},
         {"disable-auto-crop", {"--no-auto-crop"}, "disable automatic crop detection only", 0},
         {"find-filters", {"--find-filters"}, "find FFmpeg video filters that match the provided search term (e.g. 'scale', 'libvmaf' or 'dnn'; use \"\" to list all)", 1},
         {"conversion-size", {"--conversion-size"}, "shared conversion canvas size: 'max' (default, axis-wise maximum of filtered destinations) or an explicit [width]x[height] (e.g. 1920x1440)", 1},
         {"conversion-fit", {"--conversion-fit"}, "how filtered frames are placed on the conversion canvas: 'stretch' (default, scale to fill) or 'native' (1:1 centered samples with black padding)", 1},
         {"histogram-window", {"--histogram-window"}, "open always-on-top histogram scopes window", 0},
         {"vectorscope-window", {"--vectorscope-window"}, "open always-on-top vectorscope scopes window", 0},
         {"waveform-window", {"--waveform-window"}, "open always-on-top waveform scopes window", 0},
         {"histogram-options", {"--histogram-options"}, "histogram FFmpeg filter options (e.g. 'display_mode=parade:colors_mode=coloronblack:level_height=256:levels_mode=logarithmic')", 1},
         {"vectorscope-options", {"--vectorscope-options"}, "vectorscope FFmpeg filter options (e.g. 'mode=color4:graticule=green:envelope=instant+peak:flags=name+white+black')", 1},
         {"waveform-options", {"--waveform-options"}, "waveform FFmpeg filter options (e.g. 'graticule=orange:display=stack:scale=ire:flags=numbers+dots:intensity=0.1:components=7:filter=lowpass')", 1},
         {"scope-color-mode",
          {"--scope-color-mode"},
          "scope analysis of the displayed frame (not the source format) as [histogram][:vectorscope][:waveform], each 'rgb' or 'yuv' (default rgb:yuv:yuv; one value for all, empty keeps default, e.g. 'yuv', '::rgb')",
          1},
         {"scope-size", {"--scope-size"}, "set initial scope window size as WxH (total width by height); scope windows are resizable; default 1024x256", 1},
         {"scope-notop", {"--scope-notop"}, "do not keep scope windows always on top", 0},
         {"find-protocols", {"--find-protocols"}, "find FFmpeg input protocols that match the provided search term (e.g. 'ipfs', 'srt', or 'rtmp'; use \"\" to list all)", 1},
         {"demuxer", {"--demuxer"}, "left FFmpeg video demuxer name for both sides, specified as [type?][:options?] (e.g. 'rawvideo:pixel_format=rgb24,video_size=320x240,framerate=10')", 1},
         {"left-demuxer", {"--left-demuxer"}, "left FFmpeg video demuxer name, specified as [type?][:options?]", 1},
         {"right-demuxer", {"--right-demuxer"}, "right FFmpeg video demuxer name, specified as [type?][:options?]", 1},
         {"find-demuxers", {"--find-demuxers"}, "find FFmpeg video demuxers that match the provided search term (e.g. 'matroska', 'mp4', 'vapoursynth' or 'pipe'; use \"\" to list all)", 1},
         {"decoder", {"--decoder"}, "FFmpeg video decoder name for both sides, specified as [type?][:options?] (e.g. ':strict=unofficial', ':strict=-2', 'vvc:strict=experimental' or ':threads=4')", 1},
         {"left-decoder", {"--left-decoder"}, "left FFmpeg video decoder name, specified as [type?][:options?] (e.g. ':strict=-2,trust_dec_pts=1' or 'h264:trust_dec_pts=1,rewrite_duration=1')", 1},
         {"right-decoder", {"--right-decoder"}, "right FFmpeg video decoder name, specified as [type?][:options?] (e.g. ':rewrite_duration=1')", 1},
         {"find-decoders", {"--find-decoders"}, "find FFmpeg video decoders that match the provided search term (e.g. 'h264', 'hevc', 'av1' or 'cuvid'; use \"\" to list all)", 1},
         {"hwaccel", {"--hwaccel"}, "FFmpeg video hardware acceleration for both sides, specified as [type][:device?[:options?]] (e.g. 'auto', 'none', 'videotoolbox' or 'vaapi:/dev/dri/renderD128'); the default is 'auto', which uses the platform's GPU decoder when it works for the stream and decodes in software otherwise; 'none' always decodes in software", 1},
         {"left-hwaccel", {"--left-hwaccel"}, "left FFmpeg video hardware acceleration, specified as [type][:device?[:options?]] (e.g. 'auto', 'none', 'cuda', 'cuda:1' or 'vulkan'); the default is 'auto', 'none' forces software decoding", 1},
         {"right-hwaccel", {"--right-hwaccel"}, "right FFmpeg video hardware acceleration, specified as [type][:device?[:options?]] (e.g. 'auto', 'none'); the default is 'auto', 'none' forces software decoding", 1},
         {"find-hwaccels", {"--find-hwaccels"}, "find FFmpeg video hardware acceleration types that match the provided search term (e.g. 'videotoolbox' or 'vulkan'; use \"\" to list all)", 1},
         {"libvmaf-options", {"--libvmaf-options"}, "libvmaf FFmpeg filter options (e.g. 'model=version=vmaf_4k_v0.6.1' or 'model=version=vmaf_v0.6.1\\\\:name=hd|version=vmaf_4k_v0.6.1\\\\:name=4k')", 1},
         {"disable-auto-options-file", {"--no-auto-options-file"}, string_sprintf("do not read options from '%s' automatically", AUTO_OPTIONS_FILE_NAME.c_str()), 0},
         {"no-settings-file", {"--no-settings-file"}, "do not apply the saved settings file (settings.ini in the video-compare folder of the user's application data)", 0},
         {"disable-auto-filters", {"--no-auto-filters"}, "disable the default behaviour of automatically injecting filters for deinterlacing, DAR correction, frame rate harmonization, rotation and colorimetry", 0}}};

    argagg::parser_results initial_args;
    initial_args = argparser.parse(argc, argv_decoded);

    const bool auto_options_enabled = !initial_args["disable-auto-options-file"];
    std::vector<std::string> auto_options_args = read_auto_options_file_if_present(auto_options_enabled);
    std::vector<std::string> options_file_args = expand_options_files(initial_args["options-file"]);
    // Weakest to strongest: settings file, video-compare.opt, --options-file files, command line. argagg keeps the last value of a
    // repeated option, so the settings tokens go first; a flag that appears twice just stays on.
    std::vector<std::string> other_args;
    other_args.reserve(static_cast<size_t>(argc) + auto_options_args.size() + options_file_args.size());
    other_args.insert(other_args.end(), auto_options_args.begin(), auto_options_args.end());
    other_args.insert(other_args.end(), options_file_args.begin(), options_file_args.end());
    for (int i = 1; i < argc; ++i) {
      other_args.emplace_back(argv_decoded[i]);
    }
    if (restart->active && restart->settings_store != nullptr && !restart->changed_keys.empty()) {
      // "Restart now": the settings the user changed win over the options of the launch (theirs are dropped, the new values appended).
      other_args = rebuild_restart_tokens(other_args, argparser, *restart->settings_store, restart->changed_keys);
    }

    // The settings file is read even with --no-settings-file (the store is kept for the settings dialog to save to), but its values are
    // only applied without that flag, which may also come from an options file. A settings value that would conflict with an option
    // given elsewhere is dropped instead of making the run fail.
    std::shared_ptr<SettingsStore> settings_store = std::make_shared<SettingsStore>();
    bool settings_file_applied = false;
    bool window_size_from_settings = false;
    bool settings_readable = false;  // the settings file was read, or does not exist yet: it may be written
    bool remember_window_size = false;
    bool remember_preferences = false;
    window_position_setting::SavedPlacement saved_window_placement;  // position_known only when the saved position may be used
    std::string settings_file_note;
    std::vector<std::string> settings_args;
    {
      std::vector<std::string> probe_args;
      probe_args.emplace_back(argv_decoded[0]);
      probe_args.insert(probe_args.end(), other_args.begin(), other_args.end());
      const argagg::parser_results probe = parse_arguments(argparser, probe_args);

      const std::string settings_path = SettingsStore::default_path();
      if (settings_path.empty()) {
        settings_file_note = "no settings folder available";
      } else if (!(settings_readable = settings_store->load(settings_path))) {
        std::cerr << "Warning: " << settings_store->last_error() << " (settings ignored)" << std::endl;
        settings_file_note = settings_path + " (cannot be read, ignored)";
      } else if (probe["no-settings-file"]) {
        settings_file_note = settings_path + (settings_store->loaded() ? " (found, ignored: --no-settings-file)" : " (not found, ignored: --no-settings-file)");
      } else if (!settings_store->loaded()) {
        settings_file_note = settings_path + " (not found)";
      } else {
        std::set<std::string> skip_keys;
        if (probe["window-size"]) {
          skip_keys.insert("window-fit-display");  // the two options cannot be used together
          skip_keys.insert("window-size-at-start");
        }
        if (probe["window-fit-display"]) {
          skip_keys.insert("window-size-at-start");  // an explicit choice of the window size wins over the saved one
        }
        if (probe["fullscreen"] && settings_store->window_size_mode() == WindowSizeMode::Last) {
          skip_keys.insert("window-size-at-start");  // an explicit fullscreen start wins over the last size
        }
        if (probe["high-dpi"] || probe["no-high-dpi"]) {
          skip_keys.insert("high-dpi");  // an explicit choice on the command line wins over the saved one
        }
        if (probe["frame-buffer-on-demand"]) {
          skip_keys.insert("auto-loop-mode");  // on-demand history cannot be combined with auto-loop
        }
        if (probe["auto-loop-mode"] && static_cast<const std::string&>(probe["auto-loop-mode"]) != "off") {
          skip_keys.insert("frame-buffer-on-demand");
        }

        // The saved window position is used with the same choice as the saved size (Last, not overridden by -w, -W or -u), and not with an
        // explicit display (-n). It does not depend on the units of the saved size: a position is the same in drawable and window units.
        if (settings_store->window_size_mode() == WindowSizeMode::Last && skip_keys.count("window-size-at-start") == 0 && !probe["display-number"]) {
          saved_window_placement = settings_store->last_window_placement();
        }

        {
          // The last size is counted in drawable pixels with high-DPI mode and in window units without it: a size saved in the other
          // units than this run uses is not applied (the next quit saves the size of this run in its own units).
          const bool run_high_dpi = probe["no-high-dpi"] ? false : (probe["high-dpi"] ? true : settings_store->high_dpi_enabled());
          if (settings_store->window_size_mode() == WindowSizeMode::Last && settings_store->last_window_size_high_dpi() != run_high_dpi) {
            skip_keys.insert("window-size-at-start");
          }
        }
        settings_args = settings_store->to_command_line_tokens(skip_keys);
        settings_file_applied = true;
        window_size_from_settings = settings_store->last_window_size_applies(skip_keys);
        if (!settings_args.empty()) {
          settings_error_hint = " (saved settings were applied from " + settings_path + "; --no-settings-file skips them)";
        }
        settings_file_note = settings_path + " (found, " + std::to_string(settings_args.size()) + " token(s) applied)";
      }
    }

    // The window size is saved at exit (when the choice is Last size) in every run that uses the settings file, even the first one, before
    // the file exists. Not with --no-settings-file, and not with an explicit -w or -W: the size of such a run is not the user's saved choice.
    {
      std::vector<std::string> probe_args;
      probe_args.emplace_back(argv_decoded[0]);
      probe_args.insert(probe_args.end(), other_args.begin(), other_args.end());
      const argagg::parser_results probe = parse_arguments(argparser, probe_args);
      remember_window_size = settings_readable && !probe["no-settings-file"] && !probe["window-size"] && !probe["window-fit-display"];
      // Preferences changed with the keys and chips are saved as the dialog saves them, except with --no-settings-file.
      remember_preferences = settings_readable && !probe["no-settings-file"];
    }

    std::vector<std::string> merged_args;
    merged_args.reserve(1 + settings_args.size() + other_args.size());
    merged_args.emplace_back(argv_decoded[0]);
    merged_args.insert(merged_args.end(), settings_args.begin(), settings_args.end());
    merged_args.insert(merged_args.end(), other_args.begin(), other_args.end());

    argagg::parser_results args;
    args = parse_arguments(argparser, merged_args);
    if (args["verbose"]) {
      std::cout << "Settings file: " << settings_file_note << std::endl;
      std::cout << "Command line: " << format_command_line_for_log(merged_args) << std::endl;
    }
    if (PerfMetrics::instance().enabled()) {
      PerfMetrics::instance().add_metadata("command_line", format_command_line_for_log(merged_args));
      PerfMetrics::instance().add_metadata("app.version", VersionInfo::version);
      PerfMetrics::instance().sample_memory("main_after_args");
    }

    if (args["show-controls"]) {
      print_controls();
    } else if (args["version"]) {
      std::cout << "video-compare " << version_with_mod() << std::endl;
    } else if (args["find-filters"]) {
      find_matching_video_filters(args["find-filters"]);
    } else if (args["find-demuxers"]) {
      find_matching_video_demuxers(args["find-demuxers"]);
    } else if (args["find-protocols"]) {
      find_matching_input_protocols(args["find-protocols"]);
    } else if (args["find-decoders"]) {
      find_matching_video_decoders(args["find-decoders"]);
    } else if (args["find-hwaccels"]) {
      find_matching_hw_accels(args["find-hwaccels"]);
    } else if (args["help"] || args.count() == 0) {
      std::ostringstream usage;
      usage << "video-compare " << version_with_mod() << " " << VersionInfo::copyright << std::endl << std::endl;
      usage << "Usage: " << argv[0] << " [OPTIONS]... LEFT RIGHT [RIGHT2 RIGHT3 ...]" << std::endl << std::endl;
      argagg::fmt_ostream fmt(std::cerr);
      fmt << usage.str() << argparser;
    } else {
      VideoCompareConfig config;

      if (args.pos.size() < 2) {
        throw std::logic_error{"Two or more FFmpeg compatible video files must be supplied (left and at least one right)"};
      }

      // Create a temporary right video for parsing command-line options
      // This will be used as a template for all right videos
      InputVideo right_template{RIGHT, "Right"};

      config.verbose = args["verbose"];
      config.settings_store = settings_store;
      config.settings_file_applied = settings_file_applied;
      config.window_size_from_settings = window_size_from_settings;
      config.remember_window_size = remember_window_size;
      config.saved_window_placement = saved_window_placement;
      config.remember_preferences = remember_preferences;
      config.fit_window_to_usable_bounds = args["window-fit-display"];
      if (args["high-dpi"] && args["no-high-dpi"]) {
        throw std::logic_error{"--high-dpi and --no-high-dpi cannot be used together"};
      }
      config.high_dpi_allowed = args["no-high-dpi"] ? false : (args["high-dpi"] ? true : display_scale::kHighDpiByDefault);
      if (args["font"]) {
        config.font_selection = parse_font_selection(static_cast<const std::string&>(args["font"]));
        if (config.font_selection.mode == FontMode::SegoeUI && !segoe_ui_available()) {
          std::cerr << "WARNING: --font segoe needs Segoe UI, which was not found in the Windows fonts folder; using Source Code Pro." << std::endl;
        }
      }
      if (args["app-icon"]) {
        config.app_icon = parse_app_icon_option(static_cast<const std::string&>(args["app-icon"]));
      }
      if (args["ui-scale"]) {
        const std::string ui_scale_arg = args["ui-scale"];
        if (!display_scale::parse_ui_scale(ui_scale_arg, &config.ui_scale)) {
          throw std::logic_error{"Cannot parse UI scale argument; must be 'auto' or a number from 0.1 to 10, e.g. 1.0 or 1.25"};
        }
      }
      if (args["aspect-lock"]) {
        config.aspect_lock_mode = parse_aspect_lock_mode(static_cast<const std::string&>(args["aspect-lock"]));
      }
      if (args["aspect-view-mode"]) {
        config.aspect_view_mode = parse_aspect_view_mode(static_cast<const std::string&>(args["aspect-view-mode"]));
      }
      if (args["conversion-size"]) {
        const std::string conversion_size_arg = args["conversion-size"];
        if (conversion_size_arg == "max") {
          config.conversion_size = ConversionSize{};
        } else {
          std::smatch sm;
          if (!std::regex_match(conversion_size_arg, sm, REQUIRED_DIMS_RE)) {
            throw std::logic_error{"Cannot parse --conversion-size (valid options: max or [width]x[height], e.g. 1920x1440)"};
          }
          const int width = std::stoi(sm[1].str());
          const int height = std::stoi(sm[2].str());
          if (width < 1 || height < 1) {
            throw std::logic_error{"Conversion size width and height must be at least 1"};
          }
          config.conversion_size.mode = ConversionSizeMode::Explicit;
          config.conversion_size.width = width;
          config.conversion_size.height = height;
        }
      }
      if (args["conversion-fit"]) {
        config.conversion_fit = parse_conversion_fit(static_cast<const std::string&>(args["conversion-fit"]));
      }
      config.use_10_bpc = args["10-bpc"];
      config.dither = !args["no-dither"];
      config.fast_input_alignment = args["fast-alignment"];
      config.bilinear_texture_filtering = args["bilinear-texture"];
      config.show_rates = args["show-rates"];
      config.disable_auto_filters = args["disable-auto-filters"];
      if (args["disable-auto-filters"]) {
        config.auto_crop_mode = AutoCropMode::Off;
      }
      if (args["auto-crop"]) {
        config.auto_crop_mode = parse_auto_crop_mode(static_cast<const std::string&>(args["auto-crop"]));
      }
      if (args["disable-auto-crop"]) {
        config.auto_crop_mode = AutoCropMode::Off;
      }
      config.start_in_subtraction_mode = args["subtraction-mode"];
      config.start_in_fullscreen = args["fullscreen"];

      if (args["display-number"]) {
        const std::string display_number_arg = args["display-number"];
        if (!std::regex_match(display_number_arg, UNSIGNED_INTEGER_RE)) {
          throw std::logic_error{"Cannot parse display number argument (required format: [number], e.g. 0, 1 or 2)"};
        }

        config.display_number = std::stoi(display_number_arg);
      }
      if (args["display-mode"]) {
        const std::string display_mode_arg = args["display-mode"];

        if (display_mode_arg == "split") {
          config.display_mode = Display::Mode::Split;
        } else if (display_mode_arg == "vstack") {
          config.display_mode = Display::Mode::VStack;
        } else if (display_mode_arg == "hstack") {
          config.display_mode = Display::Mode::HStack;
        } else {
          throw std::logic_error{"Cannot parse display mode argument (valid options: split, vstack, hstack)"};
        }
      }
      if (args["color-space"]) {
        auto color_space_spec = static_cast<const std::string&>(args["color-space"]);
        auto left_color_space = get_nth_token_or_empty(color_space_spec, ':', 0);

        config.left.color_space = left_color_space;
        right_template.color_space = (color_space_spec == left_color_space) ? color_space_spec : get_nth_token_or_empty(color_space_spec, ':', 1);
      }
      if (args["color-range"]) {
        auto color_range_spec = static_cast<const std::string&>(args["color-range"]);
        auto left_color_range = get_nth_token_or_empty(color_range_spec, ':', 0);

        config.left.color_range = left_color_range;
        right_template.color_range = (color_range_spec == left_color_range) ? color_range_spec : get_nth_token_or_empty(color_range_spec, ':', 1);
      }
      if (args["color-primaries"]) {
        auto color_primaries_spec = static_cast<const std::string&>(args["color-primaries"]);
        auto left_primaries = get_nth_token_or_empty(color_primaries_spec, ':', 0);

        config.left.color_primaries = left_primaries;
        right_template.color_primaries = (color_primaries_spec == left_primaries) ? color_primaries_spec : get_nth_token_or_empty(color_primaries_spec, ':', 1);
      }
      if (args["color-trc"]) {
        auto color_trc_spec = static_cast<const std::string&>(args["color-trc"]);
        auto left_trc = get_nth_token_or_empty(color_trc_spec, ':', 0);

        config.left.color_trc = left_trc;
        right_template.color_trc = (color_trc_spec == left_trc) ? color_trc_spec : get_nth_token_or_empty(color_trc_spec, ':', 1);
      }
      if (args["window-size"]) {
        if (config.fit_window_to_usable_bounds) {
          throw std::logic_error{"Options --window-size and --window-fit-display cannot be used together"};
        }

        const std::string window_size_arg = args["window-size"];
        if (!std::regex_match(window_size_arg, OPTIONAL_DIMS_RE)) {
          throw std::logic_error{"Cannot parse window size argument (required format: [width]x[height], e.g. 800x600, 1280x or x480)"};
        }

        const std::regex delimiter_re("x");

        auto const token_vec = std::vector<std::string>(std::sregex_token_iterator{begin(window_size_arg), end(window_size_arg), delimiter_re, -1}, std::sregex_token_iterator{});

        config.window_size = std::make_tuple(!token_vec[0].empty() ? std::stoi(token_vec[0]) : -1, token_vec.size() == 2 ? std::stoi(token_vec[1]) : -1);
      }

      if (args["auto-loop-mode"]) {
        const std::string auto_loop_mode_arg = args["auto-loop-mode"];

        if (auto_loop_mode_arg == "off") {
          config.auto_loop_mode = Display::Loop::Off;
        } else if (auto_loop_mode_arg == "on") {
          config.auto_loop_mode = Display::Loop::ForwardOnly;
        } else if (auto_loop_mode_arg == "pp") {
          config.auto_loop_mode = Display::Loop::PingPong;
        } else {
          throw std::logic_error{"Cannot parse auto loop mode argument (valid options: off, on, pp)"};
        }
      }
      if (args["seek-mode"]) {
        config.seek_mode = parse_seek_mode(static_cast<const std::string&>(args["seek-mode"]));
      }
      if (args["seek-accuracy"]) {
        config.seek_accuracy = parse_seek_accuracy(static_cast<const std::string&>(args["seek-accuracy"]));
      }
      if (args["frame-buffer-size"]) {
        const std::string frame_buffer_size_arg = args["frame-buffer-size"];
        if (!std::regex_match(frame_buffer_size_arg, UNSIGNED_INTEGER_RE)) {
          throw std::logic_error{"Cannot parse frame buffer size (required format: [number], e.g. 10, 70 or 150)"};
        }

        config.frame_buffer_size = std::stoi(frame_buffer_size_arg);

        if (config.frame_buffer_size < 1) {
          throw std::logic_error{"Frame buffer size must be at least 1"};
        }
      }
      config.frame_buffer_on_demand = args["frame-buffer-on-demand"];
      if (config.frame_buffer_on_demand && config.auto_loop_mode != Display::Loop::Off) {
        throw std::logic_error{"Cannot combine --frame-buffer-on-demand with --auto-loop-mode"};
      }
      config.auto_sync_on_open = !args["time-shift"];
      if (args["time-shift"]) {
        const std::string time_shift_arg = args["time-shift"];

        try {
          const TimeShiftConfig time_shift_config = parse_time_shift(time_shift_arg);
          config.time_shift = time_shift_config;

          const double multiplier_value = av_q2d(time_shift_config.multiplier);
          std::cout << string_sprintf("Timeshift config: multiplier=%d/%d (x%.6f), offset=%ld ms", time_shift_config.multiplier.num, time_shift_config.multiplier.den, multiplier_value, time_shift_config.offset_ms) << std::endl;
        } catch (const std::logic_error& e) {
          throw std::logic_error{"Cannot parse time shift argument: " + std::string(e.what())};
        }
      }
      if (args["wheel-sensitivity"]) {
        const std::string wheel_sensitivity_arg = args["wheel-sensitivity"];
        if (!std::regex_match(wheel_sensitivity_arg, SIGNED_NUMBER_RE)) {
          throw std::logic_error{"Cannot parse mouse wheel sensitivity argument; must be a valid number, e.g. 1.3 or -1"};
        }

        config.wheel_sensitivity = parse_strict_double(wheel_sensitivity_arg);
      }
      for (const auto& removed : removed_tone_options()) {
        if (removed.first != "peak-nits" && args[removed.first.c_str()]) {
          throw std::logic_error{"Option --" + removed.first + " was removed: " + removed.second};
        }
      }
      if (args["tone-map-mode"]) {
        config.tone.mode = parse_tone_map_mode_spec(static_cast<const std::string&>(args["tone-map-mode"]));
      }
      if (args["tone-peak-nits"]) {
        const unsigned peak_nits = parse_peak_nits(static_cast<const std::string&>(args["tone-peak-nits"]));
        if (peak_nits == 0) {
          throw std::logic_error{"Cannot parse peak nits (required format: [number], e.g. 400, 850 or 1000)"};
        }
        config.tone.peak_nits = static_cast<double>(peak_nits);
      }
      if (args["tone-exposure"]) {
        config.tone.exposure_ev = parse_tone_exposure(static_cast<const std::string&>(args["tone-exposure"]));
      }
      if (args["tone-look"]) {
        const std::string look = static_cast<const std::string&>(args["tone-look"]);
        if (look.empty()) {
          throw std::logic_error{"Cannot parse preview look (valid options: on, off, true, false, 1, 0)"};
        }
        config.tone.preview_look = parse_on_off_bool(look, "preview look");
      }

      // scopes
      config.scopes.histogram = args["histogram-window"];
      config.scopes.vectorscope = args["vectorscope-window"];
      config.scopes.waveform = args["waveform-window"];
      if (args["histogram-options"]) {
        config.scopes.histogram_options = static_cast<const std::string&>(args["histogram-options"]);
      }
      if (args["vectorscope-options"]) {
        config.scopes.vectorscope_options = static_cast<const std::string&>(args["vectorscope-options"]);
      }
      if (args["waveform-options"]) {
        config.scopes.waveform_options = static_cast<const std::string&>(args["waveform-options"]);
      }
      if (args["scope-color-mode"]) {
        config.scopes.color_modes = parse_scope_color_modes(static_cast<const std::string&>(args["scope-color-mode"]));
      }
      if (args["scope-size"]) {
        const std::string scope_size_arg = args["scope-size"];
        std::smatch sm;
        if (!std::regex_match(scope_size_arg, sm, REQUIRED_DIMS_RE)) {
          throw std::logic_error{"Cannot parse --scope-size argument (required format: [width]x[height], e.g. 1024x256)"};
        }
        config.scopes.width = std::stoi(sm[1].str());
        config.scopes.height = std::stoi(sm[2].str());
      }
      if (args["scope-notop"]) {
        config.scopes.always_on_top = false;
      }

      // video filters
      if (args["filters"]) {
        config.left.video_filters = static_cast<const std::string&>(args["filters"]);
        right_template.video_filters = static_cast<const std::string&>(args["filters"]);
      }
      if (args["left-filters"]) {
        config.left.video_filters = safe_replace_placeholder(static_cast<const std::string&>(args["left-filters"]), config.left.video_filters, "filter specification");
      }
      if (args["right-filters"]) {
        right_template.video_filters = safe_replace_placeholder(static_cast<const std::string&>(args["right-filters"]), right_template.video_filters, "filter specification");
      }
      resolve_mutual_placeholders(config.left.video_filters, right_template.video_filters, "filter specification");

      // demuxer
      config.left.demuxer_options = create_default_demuxer_options();
      right_template.demuxer_options = create_default_demuxer_options();

      if (args["demuxer"]) {
        config.left.demuxer = static_cast<const std::string&>(args["demuxer"]);
        right_template.demuxer = static_cast<const std::string&>(args["demuxer"]);
      }
      if (args["left-demuxer"]) {
        config.left.demuxer = safe_replace_placeholder(static_cast<const std::string&>(args["left-demuxer"]), config.left.demuxer, "demuxer");
      }
      if (args["right-demuxer"]) {
        right_template.demuxer = safe_replace_placeholder(static_cast<const std::string&>(args["right-demuxer"]), right_template.demuxer, "demuxer");
      }
      resolve_mutual_placeholders(config.left.demuxer, right_template.demuxer, "demuxer");

      config.left.demuxer = parse_ffmpeg_param_spec(config.left.demuxer, "", config.left.demuxer_options, "demuxer", 1, false, false);
      right_template.demuxer = parse_ffmpeg_param_spec(right_template.demuxer, "", right_template.demuxer_options, "demuxer", 1, false, false);

      // decder
      if (args["decoder"]) {
        config.left.decoder = static_cast<const std::string&>(args["decoder"]);
        right_template.decoder = static_cast<const std::string&>(args["decoder"]);
      }
      if (args["left-decoder"]) {
        config.left.decoder = safe_replace_placeholder(static_cast<const std::string&>(args["left-decoder"]), config.left.decoder, "decoder");
      }
      if (args["right-decoder"]) {
        right_template.decoder = safe_replace_placeholder(static_cast<const std::string&>(args["right-decoder"]), right_template.decoder, "decoder");
      }
      resolve_mutual_placeholders(config.left.decoder, right_template.decoder, "decoder");

      config.left.decoder = parse_ffmpeg_param_spec(config.left.decoder, "", config.left.decoder_options, "decoder", 1, false, false);
      right_template.decoder = parse_ffmpeg_param_spec(right_template.decoder, "", right_template.decoder_options, "decoder", 1, false, false);

      // HW acceleration
      if (args["hwaccel"]) {
        config.left.hw_accel_spec = static_cast<const std::string&>(args["hwaccel"]);
        right_template.hw_accel_spec = static_cast<const std::string&>(args["hwaccel"]);
      }
      // A side with no hwaccel option at all uses the default (auto); a side given an empty value keeps decoding in software.
      if (!args["hwaccel"] && !args["left-hwaccel"]) {
        config.left.hw_accel_spec = default_hw_accel_spec();
      }
      if (!args["hwaccel"] && !args["right-hwaccel"]) {
        right_template.hw_accel_spec = default_hw_accel_spec();
      }
      if (args["left-hwaccel"]) {
        config.left.hw_accel_spec = safe_replace_placeholder(static_cast<const std::string&>(args["left-hwaccel"]), config.left.hw_accel_spec, "hardware acceleration");
      }
      if (args["right-hwaccel"]) {
        right_template.hw_accel_spec = safe_replace_placeholder(static_cast<const std::string&>(args["right-hwaccel"]), right_template.hw_accel_spec, "hardware acceleration");
      }
      resolve_mutual_placeholders(config.left.hw_accel_spec, right_template.hw_accel_spec, "hardware acceleration");

      config.left.hw_accel_spec = parse_ffmpeg_param_spec(config.left.hw_accel_spec, "", config.left.hw_accel_options, "hardware acceleration", 2, false, true);
      right_template.hw_accel_spec = parse_ffmpeg_param_spec(right_template.hw_accel_spec, "", right_template.hw_accel_options, "hardware acceleration", 2, false, true);
      normalize_none_hw_accel_spec(config.left.hw_accel_spec);
      normalize_none_hw_accel_spec(right_template.hw_accel_spec);

      config.left.file_name = args.pos[0];

      // Parse multiple right videos
      // right_template already has all the parsed options
      right_template.file_name = args.pos[1];

      // Resolve placeholders for first right video
      resolve_mutual_placeholders(config.left.file_name, right_template.file_name, "video file", true);
      config.left.source_start_frame = parse_source_start_frame_hint(config.left.file_name);

      // Create right videos from all remaining file arguments
      for (size_t i = 1; i < args.pos.size(); ++i) {
        RightVideoSpec spec = parse_right_video_spec(args.pos[i]);

        InputVideo right_video = right_template;
        right_video.file_name = spec.file_name;
        right_video.side = Side::Right(static_cast<size_t>(i - 1));
        right_video.side_description = i == 1 ? "Right" : "Right" + std::to_string(i);
        right_video.demuxer_options = nullptr;
        av_dict_copy(&right_video.demuxer_options, right_template.demuxer_options, 0);
        right_video.decoder_options = nullptr;
        av_dict_copy(&right_video.decoder_options, right_template.decoder_options, 0);
        right_video.hw_accel_options = nullptr;
        av_dict_copy(&right_video.hw_accel_options, right_template.hw_accel_options, 0);

        apply_right_video_spec(right_video, spec, right_template);

        // Resolve placeholders for this right video
        std::string left_file = config.left.file_name;
        resolve_mutual_placeholders(left_file, right_video.file_name, "video file", true);
        right_video.source_start_frame = parse_source_start_frame_hint(right_video.file_name);

        config.right_videos.push_back(right_video);
      }

      av_log_set_callback(sa_av_log_callback);

      if (args["libvmaf-options"]) {
        VMAFCalculator::instance().set_libvmaf_options(args["libvmaf-options"]);
      }

      if (restart->generation == 0) {
        maybe_log_runtime_note();
      }

      config.session_setting_values = session_restart_setting_values(config, args);
      if (restart->active) {
        apply_restart_state(config, *restart);
        config.restart = *restart;
      }
      const RestartState previous = *restart;
      restart->active = false;

      VideoCompare compare{config};
      compare();

      if (compare.restart_requested()) {
        RestartState next = compare.take_restart_state();
        next.generation = previous.generation + 1;
        next.changed_keys.insert(previous.changed_keys.begin(), previous.changed_keys.end());
        next.settings_store = settings_store;
        *restart = std::move(next);
        if (config.verbose) {
          std::cout << "Restarting the comparison (restart " << restart->generation << ")" << std::endl;
        }
        PerfMetrics::instance().sample_memory("restart_" + std::to_string(restart->generation));
      }
    }
  } catch (const std::exception& e) {
    std::cerr << "Error: " << e.what() << settings_error_hint << std::endl;
    exit_code = -1;
    restart->active = false;
  }
  return exit_code;
}

int main(int argc, char** argv) {
  char** argv_decoded = get_argv(&argc, argv);

#ifdef _WIN32
  if (hand_over_to_file_dialog(argc, argv_decoded)) {
    free_argv(argc, argv_decoded);
    return 0;
  }
#endif

#if (LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 6, 102))
  av_register_all();
  avcodec_register_all();
#endif

  // Sessions run one after the other while the user clicks "Restart now" in the settings dialog (same process: a script that waits
  // for video-compare keeps waiting, and the console stays).
  RestartState restart;
  int exit_code = 0;
  do {
    exit_code = run_session(argc, argv, argv_decoded, &restart);
  } while (exit_code == 0 && restart.active);

  free_argv(argc, argv_decoded);
  PerfMetrics::instance().sample_memory("main_before_exit");
  PerfMetrics::instance().flush_summary();

  return exit_code;
}
