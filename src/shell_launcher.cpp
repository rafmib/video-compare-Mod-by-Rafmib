// video-compare-shell.exe: a small GUI-subsystem program that the Explorer context menu starts for all its entries.
//
// A console program started by the Explorer always gets a console window from the loader before main() runs, so video-compare.exe
// cannot hide it by itself. This program has no console. It runs the four commands itself (explorer_gather.cpp):
//   --explorer-add <file>               gathers the files of one multi-selection, then starts video-compare.exe once with all of them
//   --explorer-set-left <file>          remembers the file as the left reference (left-reference.txt next to settings.ini)
//   --explorer-compare-with-left <file> compares the file with the left reference
//   --explorer-compare-with <file>      asks for the left video in a file dialog, then compares
// and starts video-compare.exe (from its own folder, with CREATE_NO_WINDOW) without waiting for it. Messages are message boxes.
// Started without any of these options (the Start menu and desktop shortcuts), it opens a file dialog (several files can be selected,
// filtered to the video extensions of explorer_extensions.h plus All files) and starts video-compare.exe with the files chosen: the first
// on the left, the others on the right, in natural order. One file only gives the "Select two or more videos" message; Cancel exits quietly.
// It links neither SDL nor FFmpeg, and video-compare.exe contains none of this code.
//
// Test hook (for the unit and scratch tests, not for users): when the environment variable VIDEO_COMPARE_SHELL_TEST_DIR names a folder,
// the spool folder is <dir>\spool, the mutex name is derived from the folder, the left reference sits next to <dir>\settings.ini,
// messages are appended to <dir>\messages.txt instead of a message box ("INFO: " or "ERROR: " and the text), and the answer of the
// file dialog of "Compare with..." is the first line of <dir>\pick.txt (missing or empty: cancelled). The answer of the file dialog of the
// start without files is the lines of <dir>\pick-videos.txt (one path per line; missing or empty: cancelled). No dialog is ever shown then.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include "utf8_win.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>
#include "explorer_extensions.h"
#include "explorer_gather.h"
#include "shell_launcher_args.h"

namespace {

const wchar_t* const TEST_DIR_VARIABLE = L"VIDEO_COMPARE_SHELL_TEST_DIR";

std::wstring environment_variable(const wchar_t* name) {
  const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
  if (size == 0) {
    return std::wstring();
  }
  std::wstring value(size, L'\0');
  const DWORD length = GetEnvironmentVariableW(name, &value[0], size);
  value.resize(length);
  return value;
}

std::wstring own_folder() {
  std::wstring buffer(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
  buffer.resize(length);
  const size_t pos = buffer.find_last_of(L"\\/");
  return pos == std::wstring::npos ? std::wstring() : buffer.substr(0, pos + 1);
}

// The settings file of the program (video-compare\settings.ini in the roaming application data): only its folder is used, for left-reference.txt.
std::string default_settings_path() {
  std::wstring folder;
  PWSTR known_folder = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &known_folder)) && known_folder != nullptr) {
    folder = known_folder;
  }
  if (known_folder != nullptr) {
    CoTaskMemFree(known_folder);
  }
  if (folder.empty()) {
    folder = environment_variable(L"APPDATA");
  }
  return folder.empty() ? std::string() : wide_to_utf8(folder) + "\\video-compare\\settings.ini";
}

void append_text_file(const std::string& path, const std::string& text) {
  FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"ab");
  if (file != nullptr) {
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
  }
}

std::string first_line_of_file(const std::string& path) {
  FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"rb");
  if (file == nullptr) {
    return std::string();
  }
  char buffer[4096];
  const size_t count = std::fread(buffer, 1, sizeof(buffer), file);
  std::fclose(file);
  std::string text(buffer, count);
  const size_t end = text.find_first_of("\r\n");
  return end == std::string::npos ? text : text.substr(0, end);
}

std::vector<std::string> lines_of_file(const std::string& path) {
  std::vector<std::string> lines;
  FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"rb");
  if (file == nullptr) {
    return lines;
  }
  std::string text;
  char buffer[4096];
  size_t count = 0;
  while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    text.append(buffer, count);
  }
  std::fclose(file);
  size_t start = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;  // a UTF-8 byte order mark
  while (start < text.size()) {
    size_t end = text.find_first_of("\r\n", start);
    if (end == std::string::npos) {
      end = text.size();
    }
    if (end > start) {
      lines.push_back(text.substr(start, end - start));
    }
    start = end + 1;
  }
  return lines;
}

void show_message(const std::string& message, const bool is_error) {
  MessageBoxW(nullptr, utf8_to_wide(message).c_str(), L"video-compare", MB_OK | (is_error ? MB_ICONERROR : MB_ICONINFORMATION));
}

// The filter of the file dialogs: "Video files" (the extensions of the Explorer menu) and "All files". Filter pairs end with a double NUL:
// "Video files\0*.mkv;*.mp4\0All files (*.*)\0*.*\0\0".
std::wstring video_file_filter() {
  std::wstring filter = L"Video files";
  filter.push_back(L'\0');
  const std::vector<std::string>& extensions = explorer_all_extensions();
  for (size_t i = 0; i < extensions.size(); ++i) {
    filter += (i > 0 ? L";*" : L"*") + utf8_to_wide(extensions[i]);
  }
  filter.push_back(L'\0');
  filter += L"All files (*.*)";
  filter.push_back(L'\0');
  filter += L"*.*";
  filter.push_back(L'\0');
  filter.push_back(L'\0');
  return filter;
}

// Start without files: the file dialog, several files selectable. With several files the buffer holds the folder, then each file name,
// every one ended by a NUL; with one file it holds the full path.
std::vector<std::string> pick_videos() {
  const std::wstring filter = video_file_filter();
  std::wstring buffer(1 << 17, L'\0');
  const std::wstring title = L"Choose two or more videos to compare (the first one goes on the left)";
  OPENFILENAMEW dialog;
  ZeroMemory(&dialog, sizeof(dialog));
  dialog.lStructSize = sizeof(dialog);
  dialog.lpstrFilter = filter.c_str();
  dialog.nFilterIndex = 1;
  dialog.lpstrFile = &buffer[0];
  dialog.nMaxFile = static_cast<DWORD>(buffer.size());
  dialog.lpstrTitle = title.c_str();
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_ALLOWMULTISELECT;
  if (GetOpenFileNameW(&dialog) == 0) {
    return std::vector<std::string>();
  }
  std::vector<std::string> parts;
  for (const wchar_t* cursor = buffer.c_str(); *cursor != L'\0'; cursor += wcslen(cursor) + 1) {
    parts.push_back(wide_to_utf8(std::wstring(cursor)));
  }
  return explorer_join_picker_selection(parts);
}

// "Compare with...": the file dialog for the left video.
std::string pick_left_video(const std::string& right_file) {
  const size_t name_start = right_file.find_last_of("/\\");
  const std::wstring title = utf8_to_wide("Choose the left video to compare with " + (name_start == std::string::npos ? right_file : right_file.substr(name_start + 1)));
  const std::wstring filter = video_file_filter();
  std::wstring buffer(4096, L'\0');
  OPENFILENAMEW dialog;
  ZeroMemory(&dialog, sizeof(dialog));
  dialog.lStructSize = sizeof(dialog);
  dialog.lpstrFilter = filter.c_str();
  dialog.nFilterIndex = 1;
  dialog.lpstrFile = &buffer[0];
  dialog.nMaxFile = static_cast<DWORD>(buffer.size());
  dialog.lpstrTitle = title.c_str();
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR;
  if (GetOpenFileNameW(&dialog) == 0) {
    return std::string();
  }
  return wide_to_utf8(std::wstring(buffer.c_str()));
}

// Starts video-compare.exe (next to this program) with the arguments, without a console window, and does not wait for it.
std::string start_video_compare(const std::vector<std::string>& arguments) {
  const std::wstring program = own_folder() + L"video-compare.exe";
  if (GetFileAttributesW(program.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return "video-compare.exe was not found next to video-compare-shell.exe:\n" + wide_to_utf8(program);
  }
  std::wstring command_line = quote_command_line_argument(program);
  for (const std::string& argument : arguments) {
    command_line += L" " + quote_command_line_argument(utf8_to_wide(argument));
  }
  STARTUPINFOW startup;
  ZeroMemory(&startup, sizeof(startup));
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process;
  ZeroMemory(&process, sizeof(process));
  if (CreateProcessW(program.c_str(), &command_line[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) == 0) {
    return "Could not start " + wide_to_utf8(program) + " (error " + std::to_string(GetLastError()) + ")";
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return std::string();
}

// A name that is the same for the same folder and differs between folders (FNV-1a), for the test mutex.
std::string folder_hash(const std::string& text) {
  unsigned long long hash = 1469598103934665603ULL;
  for (const char ch : text) {
    hash = (hash ^ static_cast<unsigned char>(ch)) * 1099511628211ULL;
  }
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%016llx", hash);
  return buffer;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  std::vector<std::string> args;
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv != nullptr) {
    for (int i = 0; i < argc; ++i) {
      args.push_back(wide_to_utf8(argv[i]));
    }
    LocalFree(argv);
  }

  ExplorerEnvironment environment;
  environment.gather = default_explorer_gather_config();
  environment.settings_file_path = default_settings_path();
  environment.show_message = show_message;
  environment.pick_left_file = pick_left_video;
  environment.start_compare = start_video_compare;
  environment.pick_videos = pick_videos;

  const std::string test_dir = wide_to_utf8(environment_variable(TEST_DIR_VARIABLE));
  if (!test_dir.empty()) {
    const std::string base = test_dir.back() == '\\' || test_dir.back() == '/' ? test_dir : test_dir + "\\";
    environment.gather.spool_folder = base + "spool";
    environment.gather.mutex_name = "Local\\VideoCompareModTest." + folder_hash(base);
    environment.settings_file_path = base + "settings.ini";
    environment.show_message = [base](const std::string& message, const bool is_error) { append_text_file(base + "messages.txt", std::string(is_error ? "ERROR: " : "INFO: ") + message + "\n"); };
    environment.pick_left_file = [base](const std::string&) { return first_line_of_file(base + "pick.txt"); };
    environment.pick_videos = [base]() { return lines_of_file(base + "pick-videos.txt"); };
  }

  const ExplorerInvocation invocation = parse_explorer_invocation(args);
  if (!invocation.found) {
    // No --explorer-* option: the file dialog. Every argument is passed on to video-compare.exe before the videos.
    std::vector<std::string> other_arguments(args.begin() + (args.empty() ? 0 : 1), args.end());
    return run_picker_launcher(other_arguments, environment);
  }
  return run_explorer_launcher(invocation, environment);
}
