#include "utf8_win.h"
#include "explorer_gather.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <set>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

std::string lower_ascii(std::string text) {
  for (char& ch : text) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return text;
}

bool is_digit(const char ch) {
  return ch >= '0' && ch <= '9';
}

// Compares with digit runs as numbers and letters without case; -1, 0 or 1.
int natural_compare(const std::string& a, const std::string& b) {
  size_t i = 0;
  size_t j = 0;
  while (i < a.size() && j < b.size()) {
    if (is_digit(a[i]) && is_digit(b[j])) {
      size_t ie = i;
      size_t je = j;
      while (ie < a.size() && is_digit(a[ie])) {
        ++ie;
      }
      while (je < b.size() && is_digit(b[je])) {
        ++je;
      }
      size_t is = i;
      size_t js = j;
      while (is + 1 < ie && a[is] == '0') {
        ++is;
      }
      while (js + 1 < je && b[js] == '0') {
        ++js;
      }
      const size_t la = ie - is;
      const size_t lb = je - js;
      if (la != lb) {
        return la < lb ? -1 : 1;
      }
      const int cmp = a.compare(is, la, b, js, lb);
      if (cmp != 0) {
        return cmp < 0 ? -1 : 1;
      }
      if (ie - i != je - j) {
        return (ie - i) < (je - j) ? -1 : 1;  // same number: fewer leading zeros first
      }
      i = ie;
      j = je;
      continue;
    }
    const unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
    const unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[j])));
    if (ca != cb) {
      return ca < cb ? -1 : 1;
    }
    ++i;
    ++j;
  }
  if (i < a.size()) {
    return 1;
  }
  if (j < b.size()) {
    return -1;
  }
  return 0;
}

std::string file_name_of(const std::string& path) {
  const size_t pos = path.find_last_of("/\\");
  return pos == std::string::npos ? path : path.substr(pos + 1);
}

std::string trim_line(const std::string& text) {
  size_t begin = text.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) {
    return std::string();
  }
  if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
    begin = std::max<size_t>(begin, 3);
    begin = text.find_first_not_of(" \t\r\n", begin);
    if (begin == std::string::npos) {
      return std::string();
    }
  }
  const size_t end = text.find_last_not_of(" \t\r\n");
  return text.substr(begin, end - begin + 1);
}

#ifdef _WIN32
const char SEP = '\\';

FILE* open_file(const std::string& path, const char* mode) {
  return _wfopen(utf8_to_wide(path).c_str(), utf8_to_wide(mode).c_str());
}

bool remove_file(const std::string& path) {
  return DeleteFileW(utf8_to_wide(path).c_str()) != 0;
}

bool rename_file(const std::string& from, const std::string& to) {
  return MoveFileExW(utf8_to_wide(from).c_str(), utf8_to_wide(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

bool is_directory(const std::string& path) {
  const DWORD attributes = GetFileAttributesW(utf8_to_wide(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void make_one_directory(const std::string& path) {
  CreateDirectoryW(utf8_to_wide(path).c_str(), nullptr);
}
#else
const char SEP = '/';

FILE* open_file(const std::string& path, const char* mode) {
  return std::fopen(path.c_str(), mode);
}

bool remove_file(const std::string& path) {
  return std::remove(path.c_str()) == 0;
}

bool rename_file(const std::string& from, const std::string& to) {
  return std::rename(from.c_str(), to.c_str()) == 0;
}

bool is_directory(const std::string& path) {
  struct stat info;
  return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

void make_one_directory(const std::string& path) {
  mkdir(path.c_str(), 0777);
}
#endif

bool make_directories(const std::string& directory) {
  if (directory.empty()) {
    return false;
  }
  for (size_t i = 1; i < directory.size(); ++i) {
    if (directory[i] == '/' || directory[i] == '\\') {
      make_one_directory(directory.substr(0, i));
    }
  }
  make_one_directory(directory);
  return is_directory(directory);
}

bool write_text_file(const std::string& path, const std::string& text) {
  FILE* file = open_file(path, "wb");
  if (file == nullptr) {
    return false;
  }
  const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
  return std::fclose(file) == 0 && ok;
}

bool read_text_file(const std::string& path, std::string* text) {
  FILE* file = open_file(path, "rb");
  if (file == nullptr) {
    return false;
  }
  std::string result;
  char buffer[4096];
  size_t count = 0;
  while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    result.append(buffer, count);
  }
  std::fclose(file);
  *text = result;
  return true;
}

}  // namespace

bool natural_path_less(const std::string& a, const std::string& b) {
  const int by_name = natural_compare(file_name_of(a), file_name_of(b));
  if (by_name != 0) {
    return by_name < 0;
  }
  const int by_path = natural_compare(a, b);
  if (by_path != 0) {
    return by_path < 0;
  }
  return a < b;
}

void sort_paths_natural(std::vector<std::string>* paths) {
  std::stable_sort(paths->begin(), paths->end(), natural_path_less);
}

bool explorer_file_exists(const std::string& path) {
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesW(utf8_to_wide(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
  struct stat info;
  return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
#endif
}

// ---- Left reference ----

std::string left_reference_path(const std::string& settings_file_path) {
  const size_t pos = settings_file_path.find_last_of("/\\");
  if (pos == std::string::npos) {
    return "left-reference.txt";
  }
  return settings_file_path.substr(0, pos + 1) + "left-reference.txt";
}

bool write_left_reference(const std::string& settings_file_path, const std::string& video, std::string* error) {
  const std::string path = left_reference_path(settings_file_path);
  const size_t pos = path.find_last_of("/\\");
  if (pos != std::string::npos && !make_directories(path.substr(0, pos))) {
    if (error != nullptr) {
      *error = "Cannot create the folder of " + path;
    }
    return false;
  }
  const std::string temp = path + ".tmp";
  if (!write_text_file(temp, video + "\n") || !rename_file(temp, path)) {
    remove_file(temp);
    if (error != nullptr) {
      *error = "Cannot write " + path;
    }
    return false;
  }
  return true;
}

bool read_left_reference(const std::string& settings_file_path, std::string* video) {
  std::string text;
  if (!read_text_file(left_reference_path(settings_file_path), &text)) {
    return false;
  }
  // The first line is the path.
  const size_t line_end = text.find_first_of("\r\n");
  const std::string line = trim_line(line_end == std::string::npos ? text : text.substr(0, line_end));
  if (line.empty()) {
    return false;
  }
  *video = line;
  return true;
}

// ---- The options ----

ExplorerInvocation parse_explorer_invocation(const std::vector<std::string>& args) {
  static const struct {
    const char* option;
    ExplorerCommand command;
  } OPTIONS[] = {{"--explorer-add", ExplorerCommand::Add},
                 {"--explorer-set-left", ExplorerCommand::SetLeft},
                 {"--explorer-compare-with-left", ExplorerCommand::CompareWithLeft},
                 {"--explorer-compare-with", ExplorerCommand::CompareWith}};
  ExplorerInvocation result;
  for (size_t i = 1; i < args.size() && !result.found; ++i) {
    for (const auto& option : OPTIONS) {
      if (args[i] != option.option) {
        continue;
      }
      result.found = true;
      result.command = option.command;
      if (i + 1 >= args.size()) {
        result.error = std::string("Missing file after ") + option.option;
      } else {
        result.file = args[i + 1];
        for (size_t k = 1; k < args.size(); ++k) {
          if (k != i && k != i + 1) {
            result.other_arguments.push_back(args[k]);
          }
        }
        return result;
      }
      break;
    }
  }
  if (result.found) {
    for (size_t k = 1; k + 1 < args.size(); ++k) {
      result.other_arguments.push_back(args[k]);
    }
  }
  return result;
}

ExplorerOutcome run_explorer_command(const ExplorerInvocation& invocation, const ExplorerEnvironment& environment) {
  ExplorerOutcome outcome;
  const auto file_exists = environment.file_exists ? environment.file_exists : std::function<bool(const std::string&)>(explorer_file_exists);
  if (!invocation.error.empty()) {
    outcome.kind = ExplorerOutcomeKind::Message;
    outcome.message = invocation.error;
    outcome.is_error = true;
    return outcome;
  }
  switch (invocation.command) {
    case ExplorerCommand::Add: {
      const ExplorerGatherResult gathered = explorer_gather(environment.gather, invocation.file);
      if (!gathered.error.empty()) {
        outcome.kind = ExplorerOutcomeKind::Message;
        outcome.message = gathered.error;
        outcome.is_error = true;
        return outcome;
      }
      if (!gathered.collector) {
        return outcome;  // another process of the selection shows the window
      }
      std::vector<std::string> paths = gathered.paths;
      sort_paths_natural(&paths);
      if (paths.size() < 2) {
        outcome.kind = ExplorerOutcomeKind::Message;
        outcome.message = EXPLORER_NEED_TWO_MESSAGE;
        return outcome;
      }
      outcome.kind = ExplorerOutcomeKind::Compare;
      outcome.videos = paths;
      return outcome;
    }
    case ExplorerCommand::SetLeft: {
      if (environment.settings_file_path.empty()) {
        outcome.kind = ExplorerOutcomeKind::Message;
        outcome.message = "No settings folder is available for the left reference";
        outcome.is_error = true;
        return outcome;
      }
      std::string error;
      if (!write_left_reference(environment.settings_file_path, invocation.file, &error)) {
        outcome.kind = ExplorerOutcomeKind::Message;
        outcome.message = "Could not save the left reference: " + error;
        outcome.is_error = true;
      }
      return outcome;
    }
    case ExplorerCommand::CompareWithLeft: {
      std::string left;
      if (environment.settings_file_path.empty()) {
        outcome.kind = ExplorerOutcomeKind::Message;
        outcome.message = EXPLORER_NO_REFERENCE_MESSAGE;
        return outcome;
      }
      if (!read_left_reference(environment.settings_file_path, &left) || !file_exists(left)) {
        outcome.kind = ExplorerOutcomeKind::Message;
        outcome.message = EXPLORER_NO_REFERENCE_MESSAGE;
        return outcome;
      }
      outcome.kind = ExplorerOutcomeKind::Compare;
      outcome.videos = {left, invocation.file};
      return outcome;
    }
    case ExplorerCommand::CompareWith: {
      const std::string left = environment.pick_left_file ? environment.pick_left_file(invocation.file) : std::string();
      if (left.empty()) {
        return outcome;  // cancelled
      }
      outcome.kind = ExplorerOutcomeKind::Compare;
      outcome.videos = {left, invocation.file};
      return outcome;
    }
  }
  return outcome;
}

std::vector<std::string> explorer_join_picker_selection(const std::vector<std::string>& parts) {
  if (parts.size() <= 1) {
    return parts;
  }
  std::string folder = parts[0];
  if (!folder.empty() && folder.back() != '\\' && folder.back() != '/') {
    folder += '\\';
  }
  std::vector<std::string> paths;
  for (size_t i = 1; i < parts.size(); ++i) {
    if (!parts[i].empty()) {
      paths.push_back(folder + parts[i]);
    }
  }
  return paths;
}

ExplorerOutcome run_picker_command(const ExplorerEnvironment& environment) {
  ExplorerOutcome outcome;
  std::vector<std::string> paths = environment.pick_videos ? environment.pick_videos() : std::vector<std::string>();
  if (paths.empty()) {
    return outcome;  // cancelled: nothing to say
  }
  if (paths.size() < 2) {
    // One video chosen: ask for the other one, as "Compare with..." does (the one chosen now goes on the left).
    const std::string left = environment.pick_left_file ? environment.pick_left_file(paths[0]) : std::string();
    if (left.empty()) {
      return outcome;  // cancelled
    }
    outcome.kind = ExplorerOutcomeKind::Compare;
    outcome.videos = {left, paths[0]};
    return outcome;
  }
  sort_paths_natural(&paths);
  outcome.kind = ExplorerOutcomeKind::Compare;
  outcome.videos = paths;
  return outcome;
}

namespace {

int finish_outcome(const ExplorerOutcome& outcome, const std::vector<std::string>& other_arguments, const ExplorerEnvironment& environment) {
  if (outcome.kind == ExplorerOutcomeKind::Message) {
    if (environment.show_message) {
      environment.show_message(outcome.message, outcome.is_error);
    }
    return outcome.is_error ? 1 : 0;
  }
  if (outcome.kind != ExplorerOutcomeKind::Compare) {
    return 0;
  }
  std::vector<std::string> arguments = other_arguments;
  arguments.insert(arguments.end(), outcome.videos.begin(), outcome.videos.end());
  const std::string error = environment.start_compare ? environment.start_compare(arguments) : std::string("No program to start");
  if (!error.empty()) {
    if (environment.show_message) {
      environment.show_message(error, true);
    }
    return 1;
  }
  return 0;
}

}  // namespace

int run_explorer_launcher(const ExplorerInvocation& invocation, const ExplorerEnvironment& environment) {
  return finish_outcome(run_explorer_command(invocation, environment), invocation.other_arguments, environment);
}

int run_picker_launcher(const std::vector<std::string>& other_arguments, const ExplorerEnvironment& environment) {
  return finish_outcome(run_picker_command(environment), other_arguments, environment);
}

// ---- Gathering ----

#ifdef _WIN32

namespace {

std::atomic<unsigned> spool_counter{0};

// Names of the *.path files of the folder.
std::vector<std::string> list_spool_files(const std::string& folder) {
  std::vector<std::string> names;
  WIN32_FIND_DATAW data;
  const HANDLE handle = FindFirstFileW(utf8_to_wide(folder + SEP + "*.path").c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    return names;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      names.push_back(wide_to_utf8(data.cFileName));
    }
  } while (FindNextFileW(handle, &data) != 0);
  FindClose(handle);
  std::sort(names.begin(), names.end());
  return names;
}

void delete_stale_spool_files(const std::string& folder, const int stale_seconds) {
  FILETIME now_file;
  GetSystemTimeAsFileTime(&now_file);
  ULARGE_INTEGER now;
  now.LowPart = now_file.dwLowDateTime;
  now.HighPart = now_file.dwHighDateTime;
  const unsigned long long limit = static_cast<unsigned long long>(stale_seconds) * 10000000ULL;  // 100 ns units
  WIN32_FIND_DATAW data;
  const HANDLE handle = FindFirstFileW(utf8_to_wide(folder + SEP + "*").c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    return;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      continue;
    }
    const std::string name = wide_to_utf8(data.cFileName);
    const bool ours = name.size() > 5 && (name.compare(name.size() - 5, 5, ".path") == 0 || name.compare(name.size() - 4, 4, ".tmp") == 0);
    if (!ours) {
      continue;
    }
    ULARGE_INTEGER written;
    written.LowPart = data.ftLastWriteTime.dwLowDateTime;
    written.HighPart = data.ftLastWriteTime.dwHighDateTime;
    if (now.QuadPart > written.QuadPart && now.QuadPart - written.QuadPart > limit) {
      remove_file(folder + SEP + name);
    }
  } while (FindNextFileW(handle, &data) != 0);
  FindClose(handle);
}

}  // namespace

ExplorerGatherConfig default_explorer_gather_config() {
  ExplorerGatherConfig config;
  wchar_t buffer[MAX_PATH + 2];
  const DWORD length = GetTempPathW(MAX_PATH + 1, buffer);
  std::string temp = length > 0 && length <= MAX_PATH ? wide_to_utf8(std::wstring(buffer, length)) : std::string(".\\");
  if (!temp.empty() && temp.back() != '\\' && temp.back() != '/') {
    temp += SEP;
  }
  config.spool_folder = temp + "video-compare-explorer";
  config.mutex_name = "Local\\VideoCompareMod.ExplorerGather";
  return config;
}

ExplorerGatherResult explorer_gather(const ExplorerGatherConfig& config, const std::string& path) {
  ExplorerGatherResult result;
  if (!make_directories(config.spool_folder)) {
    result.error = "Cannot create the folder " + config.spool_folder;
    return result;
  }
  delete_stale_spool_files(config.spool_folder, config.stale_seconds);

  // Write the path first (under a temporary name, so the collector never reads half of it), then compete for the mutex.
  char name[96];
  std::snprintf(name, sizeof(name), "%lu-%llu-%u.path", static_cast<unsigned long>(GetCurrentProcessId()), static_cast<unsigned long long>(GetTickCount64()), spool_counter.fetch_add(1));
  const std::string final_path = config.spool_folder + SEP + name;
  if (!write_text_file(final_path + ".tmp", path) || !rename_file(final_path + ".tmp", final_path)) {
    remove_file(final_path + ".tmp");
    result.error = "Cannot write in the folder " + config.spool_folder;
    return result;
  }

  SetLastError(0);
  const HANDLE mutex = CreateMutexW(nullptr, FALSE, utf8_to_wide(config.mutex_name).c_str());
  const DWORD mutex_error = GetLastError();
  if (mutex == nullptr) {
    result.error = "Cannot create the gathering mutex " + config.mutex_name;
    return result;
  }
  if (mutex_error == ERROR_ALREADY_EXISTS) {
    CloseHandle(mutex);
    return result;  // another process collects
  }
  result.collector = true;

  // Wait until no new file has appeared for settle_ms (at most max_wait_ms).
  const ULONGLONG start = GetTickCount64();
  ULONGLONG last_change = start;
  size_t known = list_spool_files(config.spool_folder).size();
  while (true) {
    Sleep(20);
    const ULONGLONG now = GetTickCount64();
    const size_t count = list_spool_files(config.spool_folder).size();
    if (count != known) {
      known = count;
      last_change = now;
    }
    if (now - last_change >= static_cast<ULONGLONG>(config.settle_ms) || now - start >= static_cast<ULONGLONG>(config.max_wait_ms)) {
      break;
    }
  }

  for (const std::string& file : list_spool_files(config.spool_folder)) {
    std::string text;
    const std::string full = config.spool_folder + SEP + file;
    if (read_text_file(full, &text)) {
      text = trim_line(text);
      if (!text.empty()) {
        result.paths.push_back(text);
      }
    }
    remove_file(full);
  }
  CloseHandle(mutex);
  return result;
}

#else  // not Windows

ExplorerGatherConfig default_explorer_gather_config() {
  ExplorerGatherConfig config;
  const char* temp = std::getenv("TMPDIR");
  config.spool_folder = std::string(temp != nullptr ? temp : "/tmp") + "/video-compare-explorer";
  config.mutex_name = "VideoCompareMod.ExplorerGather";
  return config;
}

ExplorerGatherResult explorer_gather(const ExplorerGatherConfig&, const std::string&) {
  ExplorerGatherResult result;
  result.error = "Only available on Windows";
  return result;
}

#endif
