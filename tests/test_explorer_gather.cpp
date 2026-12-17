// Tests of the Explorer gathering (spool folder and named mutex), the natural sort, the left reference and the decisions of the
// --explorer-* options. Uses a scratch spool folder below the system temporary folder and test-specific mutex names.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <utility>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "explorer_gather.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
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

std::string join(const std::vector<std::string>& items) {
  std::string result;
  for (const std::string& item : items) {
    result += (result.empty() ? "" : " | ") + item;
  }
  return result;
}

#ifdef _WIN32
const char SEP = '\\';
std::wstring wide(const std::string& text) {
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  std::wstring result(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &result[0], count);
  result.resize(static_cast<size_t>(count) - 1);
  return result;
}
std::string narrow(const std::wstring& text) {
  const int count = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &result[0], count, nullptr, nullptr);
  return result;
}
bool file_exists(const std::string& path) { return GetFileAttributesW(wide(path).c_str()) != INVALID_FILE_ATTRIBUTES; }
void remove_file(const std::string& path) { DeleteFileW(wide(path).c_str()); }
void remove_directory(const std::string& path) { RemoveDirectoryW(wide(path).c_str()); }
void make_directory(const std::string& path) { CreateDirectoryW(wide(path).c_str(), nullptr); }
std::string temp_root() {
  const char* temp = std::getenv("TEMP");
  return temp != nullptr ? temp : "C:\\Windows\\Temp";
}
int process_id() { return _getpid(); }
std::vector<std::string> list_files(const std::string& folder) {
  std::vector<std::string> names;
  WIN32_FIND_DATAW data;
  const HANDLE handle = FindFirstFileW(wide(folder + "\\*").c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    return names;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      names.push_back(narrow(data.cFileName));
    }
  } while (FindNextFileW(handle, &data) != 0);
  FindClose(handle);
  std::sort(names.begin(), names.end());
  return names;
}
#else
const char SEP = '/';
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
int process_id() { return static_cast<int>(getpid()); }
std::vector<std::string> list_files(const std::string&) { return {}; }
#endif

bool write_file(const std::string& path, const std::string& text) {
#ifdef _WIN32
  FILE* file = _wfopen(wide(path).c_str(), L"wb");
#else
  FILE* file = std::fopen(path.c_str(), "wb");
#endif
  if (file == nullptr) {
    return false;
  }
  std::fwrite(text.data(), 1, text.size(), file);
  std::fclose(file);
  return true;
}

void remove_all_files(const std::string& folder) {
  for (const std::string& name : list_files(folder)) {
    remove_file(folder + SEP + name);
  }
}

void test_natural_order() {
  std::vector<std::string> paths = {"D:\\v\\Film 10.mkv", "D:\\v\\film 2.mkv", "D:\\v\\Film 1.mkv", "D:\\v\\Film.x265.mkv", "D:\\v\\Film.mkv", "D:\\a\\Film 02.mkv"};
  sort_paths_natural(&paths);
  const std::vector<std::string> expected = {"D:\\v\\Film 1.mkv", "D:\\v\\film 2.mkv", "D:\\a\\Film 02.mkv", "D:\\v\\Film 10.mkv", "D:\\v\\Film.mkv", "D:\\v\\Film.x265.mkv"};
  check(paths == expected, "natural order of mixed names: " + join(paths));

  check(natural_path_less("D:\\src\\Film.mkv", "D:\\src\\Film.x265.mkv"), "the source Film.mkv sorts before Film.x265.mkv");
  check(!natural_path_less("D:\\src\\Film.x265.mkv", "D:\\src\\Film.mkv"), "and not the other way");
  check(natural_path_less("D:\\z\\a.mkv", "D:\\a\\b.mkv"), "file names are compared before folders");
  check(natural_path_less("D:\\a\\same.mkv", "D:\\b\\same.mkv"), "equal names are ordered by the full path");
  check(!natural_path_less("D:\\a\\same.mkv", "D:\\a\\same.mkv"), "a path is not less than itself");
  check(natural_path_less("clip9.mkv", "clip10.mkv"), "9 before 10");
  check(natural_path_less("clip001.mkv", "clip2.mkv"), "001 is the number 1");
  check(natural_path_less("clip1.mkv", "clip01.mkv"), "same number: fewer leading zeros first");
  check(natural_path_less("ABC.mkv", "abd.mkv"), "case is ignored");
  check(natural_path_less("a/x1.mkv", "a/x2.mkv") && natural_path_less("x1.mkv", "a/x2.mkv"), "forward slashes also end the folder part");
  std::vector<std::string> with_accents = {"caf\xC3\xA9 2.mkv", "caf\xC3\xA9 10.mkv"};
  sort_paths_natural(&with_accents);
  check(with_accents[0] == "caf\xC3\xA9 2.mkv", "non-ASCII names sort with numbers as numbers");
}

void test_left_reference(const std::string& folder) {
  const std::string settings_path = folder + SEP + "settings.ini";
  std::string video;
  check(left_reference_path(settings_path) == folder + SEP + "left-reference.txt", "the reference sits next to the settings file");
  check(!read_left_reference(settings_path, &video), "no reference yet");
  std::string error;
  check(write_left_reference(settings_path, "D:\\Films\\caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\\a b.mkv", &error), "write the reference: " + error);
  check(read_left_reference(settings_path, &video) && video == "D:\\Films\\caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\\a b.mkv", "read the reference back, with spaces and non-ASCII letters");
  check(write_left_reference(settings_path, "E:\\other.mkv", &error) && read_left_reference(settings_path, &video) && video == "E:\\other.mkv", "a new reference replaces the old one");
  check(!file_exists(left_reference_path(settings_path) + ".tmp"), "no temporary file is left");
  write_file(left_reference_path(settings_path), "\r\n  \r\n");
  check(!read_left_reference(settings_path, &video), "an empty file is no reference");
  write_file(left_reference_path(settings_path), "\xEF\xBB\xBF" "X:\\bom.mkv\r\nsecond line\r\n");
  check(read_left_reference(settings_path, &video) && video == "X:\\bom.mkv", "a BOM, CRLF and a second line are tolerated");
  remove_file(left_reference_path(settings_path));
}

void test_parse_invocation() {
  ExplorerInvocation a = parse_explorer_invocation({"vc", "--explorer-add", "D:\\x y\\a.mkv"});
  check(a.found && a.command == ExplorerCommand::Add && a.file == "D:\\x y\\a.mkv" && a.other_arguments.empty() && a.error.empty(), "--explorer-add");
  ExplorerInvocation b = parse_explorer_invocation({"vc", "-v", "--explorer-set-left", "f.mkv", "--ui-scale", "2"});
  check(b.found && b.command == ExplorerCommand::SetLeft && b.file == "f.mkv" && b.other_arguments == std::vector<std::string>({"-v", "--ui-scale", "2"}), "--explorer-set-left keeps the other arguments");
  check(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "f.mkv"}).command == ExplorerCommand::CompareWithLeft, "--explorer-compare-with-left");
  check(parse_explorer_invocation({"vc", "--explorer-compare-with", "f.mkv"}).command == ExplorerCommand::CompareWith, "--explorer-compare-with");
  check(!parse_explorer_invocation({"vc", "a.mkv", "b.mkv"}).found, "no option, no invocation");
  check(!parse_explorer_invocation({"vc", "--explorer-add-more", "x"}).found, "an unknown option is not ours");
  const ExplorerInvocation missing = parse_explorer_invocation({"vc", "--explorer-add"});
  check(missing.found && !missing.error.empty(), "an option without its file is an error");
}

void test_commands(const std::string& folder) {
  ExplorerEnvironment env;
  env.settings_file_path = folder + SEP + "settings.ini";
  env.gather.spool_folder = folder + SEP + "unused-spool";
  env.gather.mutex_name = "Local\\VideoCompareModTests.Commands." + std::to_string(process_id());
  std::vector<std::string> existing;
  env.file_exists = [&](const std::string& path) { return std::find(existing.begin(), existing.end(), path) != existing.end(); };
  std::string picked;
  std::string asked_for;
  env.pick_left_file = [&](const std::string& right) {
    asked_for = right;
    return picked;
  };

  remove_file(left_reference_path(env.settings_file_path));
  ExplorerOutcome o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "R.mkv"}), env);
  check(o.kind == ExplorerOutcomeKind::Message && o.message == EXPLORER_NO_REFERENCE_MESSAGE, "compare with left without a reference shows the message");

  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-set-left", "D:\\a\\L.mkv"}), env);
  check(o.kind == ExplorerOutcomeKind::Exit, "set left opens no window and shows nothing");
  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "E:\\b\\R.mkv"}), env);
  check(o.kind == ExplorerOutcomeKind::Message && o.message == EXPLORER_NO_REFERENCE_MESSAGE, "a reference to a file that no longer exists shows the message");
  existing.push_back("D:\\a\\L.mkv");
  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "E:\\b\\R.mkv"}), env);
  check(o.kind == ExplorerOutcomeKind::Compare && o.videos == std::vector<std::string>({"D:\\a\\L.mkv", "E:\\b\\R.mkv"}), "compare with left: the reference is the left video");

  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-compare-with", "E:\\b\\R.mkv"}), env);
  check(o.kind == ExplorerOutcomeKind::Exit && asked_for == "E:\\b\\R.mkv", "compare with, cancelled: exits quietly");
  picked = "G:\\c\\Chosen.mkv";
  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-compare-with", "E:\\b\\R.mkv"}), env);
  check(o.kind == ExplorerOutcomeKind::Compare && o.videos == std::vector<std::string>({"G:\\c\\Chosen.mkv", "E:\\b\\R.mkv"}), "compare with: the chosen file is the left video");

  ExplorerEnvironment no_folder = env;
  no_folder.settings_file_path.clear();
  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-set-left", "x.mkv"}), no_folder);
  check(o.kind == ExplorerOutcomeKind::Message, "no settings folder: set left says so instead of writing in the current folder");

  o = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-add"}), env);
  check(o.kind == ExplorerOutcomeKind::Message && !o.message.empty(), "a missing file argument is reported");
  remove_file(left_reference_path(env.settings_file_path));
}


// run_explorer_launcher: the whole job of the launcher with an injected message sink and process starter.
struct LauncherRecorder {
  std::mutex lock;
  std::vector<std::vector<std::string>> starts;
  std::vector<std::pair<std::string, bool>> messages;
  std::string start_error;
};

ExplorerEnvironment recording_environment(const std::string& folder, LauncherRecorder* recorder) {
  ExplorerEnvironment env;
  env.settings_file_path = folder + SEP + "settings.ini";
  env.gather.spool_folder = folder + SEP + "launcher-spool";
  env.gather.mutex_name = "Local\\VideoCompareModTests.Launcher." + std::to_string(process_id());
  env.gather.settle_ms = 300;
  env.file_exists = [](const std::string&) { return true; };
  env.show_message = [recorder](const std::string& message, const bool is_error) {
    std::lock_guard<std::mutex> guard(recorder->lock);
    recorder->messages.emplace_back(message, is_error);
  };
  env.start_compare = [recorder](const std::vector<std::string>& arguments) {
    std::lock_guard<std::mutex> guard(recorder->lock);
    recorder->starts.push_back(arguments);
    return recorder->start_error;
  };
  return env;
}

void test_launcher(const std::string& folder) {
  LauncherRecorder recorder;
  ExplorerEnvironment env = recording_environment(folder, &recorder);
  remove_file(left_reference_path(env.settings_file_path));

  // Set as left reference: nothing starts, nothing is shown, the reference file is written.
  check_equal(run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-set-left", "D:\\a\\L.mkv"}), env), 0, "set left exits with 0");
  check(recorder.starts.empty() && recorder.messages.empty(), "set left starts nothing and shows nothing");
  std::string reference;
  check(read_left_reference(env.settings_file_path, &reference) && reference == "D:\\a\\L.mkv", "set left wrote the reference next to the settings file");

  // Compare with left reference: one start, the reference first.
  check_equal(run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "E:\\b\\R.mkv"}), env), 0, "compare with left exits with 0");
  check(recorder.starts.size() == 1 && recorder.starts[0] == std::vector<std::string>({"D:\\a\\L.mkv", "E:\\b\\R.mkv"}), "compare with left starts once, reference on the left");

  // Without a reference: an information message, no start, exit code 0.
  recorder.starts.clear();
  remove_file(left_reference_path(env.settings_file_path));
  check_equal(run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "E:\\b\\R.mkv"}), env), 0, "no reference exits with 0");
  check(recorder.starts.empty() && recorder.messages.size() == 1 && recorder.messages[0].first == EXPLORER_NO_REFERENCE_MESSAGE && !recorder.messages[0].second, "no reference: the message, as information, and no start");

  // Compare with...: the chosen file on the left, other arguments before the videos; cancelling starts nothing.
  recorder.messages.clear();
  env.pick_left_file = [](const std::string&) { return std::string("G:\\c\\Chosen.mkv"); };
  run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-compare-with", "E:\\b\\R.mkv", "--no-settings-file"}), env);
  check(recorder.starts.size() == 1 && recorder.starts[0] == std::vector<std::string>({"--no-settings-file", "G:\\c\\Chosen.mkv", "E:\\b\\R.mkv"}), "compare with: other arguments, then the chosen file and the file");
  recorder.starts.clear();
  env.pick_left_file = [](const std::string&) { return std::string(); };
  check_equal(run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-compare-with", "E:\\b\\R.mkv"}), env), 0, "compare with, cancelled: exit 0");
  check(recorder.starts.empty() && recorder.messages.empty(), "compare with, cancelled: nothing starts, nothing is shown");

  // The program cannot be started: an error message and exit code 1.
  recorder.start_error = "video-compare.exe was not found";
  write_left_reference(env.settings_file_path, "D:\\a\\L.mkv", nullptr);
  check_equal(run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-compare-with-left", "E:\\b\\R.mkv"}), env), 1, "a failed start exits with 1");
  check(recorder.messages.size() == 1 && recorder.messages[0].second, "a failed start shows the error");
  remove_file(left_reference_path(env.settings_file_path));
}

// Start without files: the file dialog is injected.
void test_picker(const std::string& folder) {
  LauncherRecorder recorder;
  ExplorerEnvironment env = recording_environment(folder, &recorder);

  // What the multi-select dialog returns: one part is a full path, several parts are a folder and file names.
  check(explorer_join_picker_selection({}).empty(), "picker buffer: nothing selected gives no path");
  check(explorer_join_picker_selection({"D:\\v\\one.mkv"}) == std::vector<std::string>({"D:\\v\\one.mkv"}), "picker buffer: one part is the full path");
  check(explorer_join_picker_selection({"D:\\v", "a.mkv", "b.mkv"}) == std::vector<std::string>({"D:\\v\\a.mkv", "D:\\v\\b.mkv"}), "picker buffer: folder and names are joined");
  check(explorer_join_picker_selection({"D:\\", "a.mkv", "b.mkv"}) == std::vector<std::string>({"D:\\a.mkv", "D:\\b.mkv"}), "picker buffer: a drive root keeps one backslash");

  // Three files chosen in no particular order: one start, natural order, the first on the left.
  env.pick_videos = []() { return std::vector<std::string>({"D:\\v\\Show S01E10.mkv", "D:\\v\\Show S01E2.mkv", "D:\\v\\Show S01E1.mkv"}); };
  check_equal(run_picker_launcher({}, env), 0, "picker with three files exits with 0");
  check(recorder.starts.size() == 1 && recorder.starts[0] == std::vector<std::string>({"D:\\v\\Show S01E1.mkv", "D:\\v\\Show S01E2.mkv", "D:\\v\\Show S01E10.mkv"}), "picker: one start, natural order, first on the left");
  check(recorder.messages.empty(), "picker with three files shows no message");

  // The arguments given to the launcher go before the videos.
  recorder.starts.clear();
  run_picker_launcher({"--no-settings-file"}, env);
  check(recorder.starts.size() == 1 && recorder.starts[0].size() == 4 && recorder.starts[0][0] == "--no-settings-file", "picker: the launcher's arguments come first");

  // One file only: the left video is asked for, as "Compare with..." does; the file chosen first goes on the right.
  recorder.starts.clear();
  env.pick_videos = []() { return std::vector<std::string>({"D:\\v\\only.mkv"}); };
  std::string asked_for;
  env.pick_left_file = [&asked_for](const std::string& right_file) {
    asked_for = right_file;
    return std::string("D:\\v\\left.mkv");
  };
  check_equal(run_picker_launcher({}, env), 0, "picker with one file exits with 0");
  check(asked_for == "D:\\v\\only.mkv", "picker with one file: the left video is asked for that file");
  check(recorder.starts.size() == 1 && recorder.starts[0] == std::vector<std::string>({"D:\\v\\left.mkv", "D:\\v\\only.mkv"}) && recorder.messages.empty(), "picker with one file: one start, the second choice on the left, no message");

  // One file, then the second dialog cancelled: nothing starts, nothing is shown.
  recorder.starts.clear();
  env.pick_left_file = [](const std::string&) { return std::string(); };
  check_equal(run_picker_launcher({}, env), 0, "picker with one file, second dialog cancelled, exits with 0");
  check(recorder.starts.empty() && recorder.messages.empty(), "picker with one file, second dialog cancelled: nothing starts and nothing is shown");

  // Cancelled: quietly, exit code 0.
  recorder.messages.clear();
  env.pick_videos = []() { return std::vector<std::string>(); };
  check_equal(run_picker_launcher({}, env), 0, "picker cancelled exits with 0");
  check(recorder.starts.empty() && recorder.messages.empty(), "picker cancelled: nothing starts and nothing is shown");

  // No picker at all behaves as cancelled.
  env.pick_videos = nullptr;
  check_equal(run_picker_launcher({}, env), 0, "no picker exits with 0");

  // The program cannot be started: an error message and exit code 1.
  env.pick_videos = []() { return std::vector<std::string>({"D:\\a.mkv", "D:\\b.mkv"}); };
  recorder.start_error = "video-compare.exe was not found";
  check_equal(run_picker_launcher({}, env), 1, "picker: a failed start exits with 1");
  check(recorder.messages.size() == 1 && recorder.messages[0].second, "picker: a failed start shows the error");
}

#ifdef _WIN32

ExplorerGatherConfig test_config(const std::string& spool, const std::string& tag, const int settle_ms) {
  ExplorerGatherConfig config;
  config.spool_folder = spool;
  config.mutex_name = "Local\\VideoCompareModTests.Gather." + tag + "." + std::to_string(process_id()) + "." + std::to_string(GetTickCount64());
  config.settle_ms = settle_ms;
  config.max_wait_ms = 5000;
  config.stale_seconds = 60;
  return config;
}

void test_threads(const std::string& spool) {
  const ExplorerGatherConfig config = test_config(spool, "threads", 300);
  const std::vector<std::string> inputs = {"D:\\v\\Film 10.mkv", "D:\\v\\Film 2.mkv", "D:\\v\\caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC.mkv", "D:\\v\\Film 1.mkv", "D:\\w\\a b\\z.mkv", "D:\\v\\Film.x265.mkv"};
  std::vector<ExplorerGatherResult> results(inputs.size());
  std::vector<std::thread> threads;
  for (size_t i = 0; i < inputs.size(); ++i) {
    threads.emplace_back([&, i]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(i) * 9));
      results[i] = explorer_gather(config, inputs[i]);
    });
  }
  for (std::thread& t : threads) {
    t.join();
  }
  int collectors = 0;
  size_t collector_index = 0;
  for (size_t i = 0; i < results.size(); ++i) {
    check(results[i].error.empty(), "thread " + std::to_string(i) + " has no error: " + results[i].error);
    if (results[i].collector) {
      ++collectors;
      collector_index = i;
    } else {
      check(results[i].paths.empty(), "a thread that is not the collector gets no paths");
    }
  }
  check_equal(collectors, 1, "exactly one collector among the threads");
  if (collectors == 1) {
    std::vector<std::string> got = results[collector_index].paths;
    std::vector<std::string> want = inputs;
    sort_paths_natural(&got);
    sort_paths_natural(&want);
    check(got == want, "the collector gets every path: " + join(got));
    check_equal(got.size(), inputs.size(), "no path is lost or duplicated");
  }
  check(list_files(spool).empty(), "the spool folder is empty afterwards");

  // The mutex is free again: the next run is a new collector with only its own path, which is the "select two or more" case.
  ExplorerEnvironment env;
  env.gather = config;
  env.settings_file_path = spool + SEP + "settings.ini";
  const ExplorerOutcome single = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-add", "D:\\v\\only.mkv"}), env);
  check(single.kind == ExplorerOutcomeKind::Message && single.message == EXPLORER_NEED_TWO_MESSAGE, "a single path gives the 'Select two or more videos' message");
  check(list_files(spool).empty(), "the single path's spool file is gone too");

  // Through the decision function: the collector compares the natural order, the others exit quietly.
  std::vector<ExplorerOutcome> outcomes(3);
  const std::vector<std::string> selection = {"D:\\v\\Show S01E10.mkv", "D:\\v\\Show S01E2.mkv", "D:\\v\\Show S01E1.mkv"};
  std::vector<std::thread> deciders;
  for (size_t i = 0; i < selection.size(); ++i) {
    deciders.emplace_back([&, i]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(i) * 11));
      outcomes[i] = run_explorer_command(parse_explorer_invocation({"vc", "--explorer-add", selection[i]}), env);
    });
  }
  for (std::thread& t : deciders) {
    t.join();
  }
  int compares = 0;
  for (const ExplorerOutcome& outcome : outcomes) {
    if (outcome.kind == ExplorerOutcomeKind::Compare) {
      ++compares;
      check(outcome.videos == std::vector<std::string>({"D:\\v\\Show S01E1.mkv", "D:\\v\\Show S01E2.mkv", "D:\\v\\Show S01E10.mkv"}), "compare in natural order: " + join(outcome.videos));
    } else {
      check(outcome.kind == ExplorerOutcomeKind::Exit, "a process that is not the collector exits quietly");
    }
  }
  check_equal(compares, 1, "exactly one process compares");

  // The whole launcher job from several threads (stand-ins for the processes the Explorer starts): ONE start with every path, natural order.
  LauncherRecorder recorder;
  ExplorerEnvironment launcher_env = recording_environment(spool, &recorder);
  launcher_env.gather = test_config(spool, "launcher", 300);
  std::vector<int> codes(selection.size(), -1);
  std::vector<std::thread> launchers;
  for (size_t i = 0; i < selection.size(); ++i) {
    launchers.emplace_back([&, i]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(i) * 11));
      codes[i] = run_explorer_launcher(parse_explorer_invocation({"vc", "--explorer-add", selection[i]}), launcher_env);
    });
  }
  for (std::thread& t : launchers) {
    t.join();
  }
  check(codes == std::vector<int>(selection.size(), 0), "every launcher exits with 0");
  check_equal(recorder.starts.size(), static_cast<size_t>(1), "the launchers start video-compare once");
  if (recorder.starts.size() == 1) {
    check(recorder.starts[0] == std::vector<std::string>({"D:\\v\\Show S01E1.mkv", "D:\\v\\Show S01E2.mkv", "D:\\v\\Show S01E10.mkv"}), "the single start has the files in natural order: " + join(recorder.starts[0]));
  }
  check(recorder.messages.empty(), "no message when several files are selected");
}

void set_file_age_seconds(const std::string& path, const int seconds) {
  const HANDLE handle = CreateFileW(wide(path).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return;
  }
  FILETIME now;
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER value;
  value.LowPart = now.dwLowDateTime;
  value.HighPart = now.dwHighDateTime;
  value.QuadPart -= static_cast<unsigned long long>(seconds) * 10000000ULL;
  FILETIME old;
  old.dwLowDateTime = value.LowPart;
  old.dwHighDateTime = value.HighPart;
  SetFileTime(handle, nullptr, nullptr, &old);
  CloseHandle(handle);
}

void test_stale_files(const std::string& spool) {
  // A leftover of a crashed run, older than one minute, must not join a selection; a recent one of another process still does.
  write_file(spool + SEP + "999999-1-0.path", "D:\\stale\\old.mkv");
  set_file_age_seconds(spool + SEP + "999999-1-0.path", 120);
  write_file(spool + SEP + "999999-1-1.path.tmp", "D:\\stale\\half-written.mkv");
  set_file_age_seconds(spool + SEP + "999999-1-1.path.tmp", 120);
  write_file(spool + SEP + "999999-2-0.path", "D:\\recent\\other.mkv");
  set_file_age_seconds(spool + SEP + "999999-2-0.path", 20);
  write_file(spool + SEP + "notes.txt", "not ours");
  set_file_age_seconds(spool + SEP + "notes.txt", 300);

  const ExplorerGatherConfig config = test_config(spool, "stale", 150);
  const ExplorerGatherResult result = explorer_gather(config, "D:\\now\\new.mkv");
  check(result.collector, "the stale test run is the collector");
  std::vector<std::string> got = result.paths;
  std::sort(got.begin(), got.end());
  check(got == std::vector<std::string>({"D:\\now\\new.mkv", "D:\\recent\\other.mkv"}), "the stale file is not collected: " + join(got));
  check(!file_exists(spool + SEP + "999999-1-0.path"), "the stale spool file was deleted");
  check(!file_exists(spool + SEP + "999999-1-1.path.tmp"), "the stale temporary file was deleted");
  check(file_exists(spool + SEP + "notes.txt"), "a file that is not a spool file is left alone");
  remove_file(spool + SEP + "notes.txt");
  check(list_files(spool).empty(), "the spool folder is empty afterwards");
}

std::string own_exe_path() {
  wchar_t buffer[MAX_PATH * 4];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH * 4);
  return narrow(std::wstring(buffer, length));
}

// Child process: gather one path and write "collector" or "other", then the paths, into the result file.
int run_child(const std::string& spool, const std::string& mutex_name, const std::string& path, const std::string& result_file) {
  ExplorerGatherConfig config;
  config.spool_folder = spool;
  config.mutex_name = mutex_name;
  config.settle_ms = 900;
  config.max_wait_ms = 5000;
  const ExplorerGatherResult result = explorer_gather(config, path);
  std::string text = result.collector ? "collector\n" : "other\n";
  for (const std::string& p : result.paths) {
    text += p + "\n";
  }
  return write_file(result_file, text) ? 0 : 3;
}

void test_processes(const std::string& scratch, const std::string& spool) {
  const std::string mutex_name = "Local\\VideoCompareModTests.GatherProcesses." + std::to_string(process_id()) + "." + std::to_string(GetTickCount64());
  const std::vector<std::string> inputs = {"D:\\p\\Clip 10.mkv", "D:\\p\\Clip 9.mkv", "D:\\p\\caf\xC3\xA9.mkv", "D:\\p\\Clip 1.mkv"};
  std::vector<HANDLE> processes;
  std::vector<std::string> result_files;
  for (size_t i = 0; i < inputs.size(); ++i) {
    const std::string result_file = scratch + SEP + "child-" + std::to_string(i) + ".txt";
    remove_file(result_file);
    result_files.push_back(result_file);
    std::wstring command_line = L"\"" + wide(own_exe_path()) + L"\" --child \"" + wide(spool) + L"\" \"" + wide(mutex_name) + L"\" \"" + wide(inputs[i]) + L"\" \"" + wide(result_file) + L"\"";
    STARTUPINFOW startup;
    ZeroMemory(&startup, sizeof(startup));
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info;
    ZeroMemory(&info, sizeof(info));
    if (CreateProcessW(nullptr, &command_line[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info) == 0) {
      check(false, "cannot start a child process");
      continue;
    }
    CloseHandle(info.hThread);
    processes.push_back(info.hProcess);
    Sleep(15);
  }
  for (const HANDLE process : processes) {
    check(WaitForSingleObject(process, 20000) == WAIT_OBJECT_0, "a child process finished");
    DWORD code = 99;
    GetExitCodeProcess(process, &code);
    check_equal(static_cast<int>(code), 0, "a child process exited with code 0");
    CloseHandle(process);
  }
  int collectors = 0;
  std::vector<std::string> collected;
  for (const std::string& file : result_files) {
    FILE* f = _wfopen(wide(file).c_str(), L"rb");
    if (f == nullptr) {
      check(false, "result file " + file + " exists");
      continue;
    }
    std::string text;
    char buffer[1024];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) {
      text.append(buffer, n);
    }
    std::fclose(f);
    remove_file(file);
    std::istringstream lines(text);
    std::string line;
    std::getline(lines, line);
    if (line == "collector") {
      ++collectors;
      while (std::getline(lines, line)) {
        collected.push_back(line);
      }
    }
  }
  check_equal(collectors, 1, "exactly one collector among the processes");
  std::vector<std::string> want = inputs;
  std::sort(want.begin(), want.end());
  std::sort(collected.begin(), collected.end());
  check(collected == want, "the collector process gets every path: " + join(collected));
  check(list_files(spool).empty(), "the spool folder is empty after the processes");
}

#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  if (argc == 6 && std::string(argv[1]) == "--child") {
    // The arguments are UTF-8 only when ASCII; the parent passes wide strings, so read the real command line.
    int count = 0;
    wchar_t** wide_args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (wide_args == nullptr || count != 6) {
      return 2;
    }
    const int code = run_child(narrow(wide_args[2]), narrow(wide_args[3]), narrow(wide_args[4]), narrow(wide_args[5]));
    LocalFree(wide_args);
    return code;
  }
#endif
  (void)argc;
  (void)argv;

  const std::string scratch = temp_root() + SEP + "vc_explorer_gather_test_" + std::to_string(process_id());
  make_directory(scratch);
  const std::string spool = scratch + SEP + "spool \xC3\xA9t\xC3\xA9";
  const std::string reference_folder = scratch + SEP + "ref";
  make_directory(reference_folder);

  test_natural_order();
  test_left_reference(reference_folder);
  test_parse_invocation();
  test_commands(reference_folder);
  test_launcher(reference_folder);
  test_picker(reference_folder);
#ifdef _WIN32
  test_threads(spool);
  test_stale_files(spool);
  test_processes(scratch, spool);
#else
  std::cout << "test_explorer_gather: gathering skipped (Windows only)" << std::endl;
#endif

  remove_all_files(spool);
  remove_directory(spool);
  remove_all_files(reference_folder);
  remove_directory(reference_folder);
  remove_all_files(scratch);
  remove_directory(scratch);
  check(!file_exists(scratch), "the scratch folder is deleted");

  if (failures > 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_explorer_gather: all checks passed" << std::endl;
  return 0;
}
