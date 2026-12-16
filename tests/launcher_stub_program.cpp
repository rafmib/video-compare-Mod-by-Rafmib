// Stand-in for video-compare.exe in the end-to-end test of video-compare-shell.exe (scripts/Test-ShellLauncher.ps1): appends one line
// with its arguments, separated by " | ", to the file named by the environment variable VIDEO_COMPARE_STUB_LOG, then exits.
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <string>

int main() {
  wchar_t log_path[4096];
  if (GetEnvironmentVariableW(L"VIDEO_COMPARE_STUB_LOG", log_path, 4096) == 0) {
    return 2;
  }
  int count = 0;
  wchar_t** args = CommandLineToArgvW(GetCommandLineW(), &count);
  if (args == nullptr) {
    return 3;
  }
  std::string line = "start";
  for (int i = 1; i < count; ++i) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, args[i], -1, nullptr, 0, nullptr, nullptr);
    std::string text(static_cast<size_t>(size > 0 ? size - 1 : 0), '\0');
    if (size > 1) {
      WideCharToMultiByte(CP_UTF8, 0, args[i], -1, &text[0], size, nullptr, nullptr);
    }
    line += " | " + text;
  }
  line += "\n";
  LocalFree(args);
  FILE* file = _wfopen(log_path, L"ab");
  if (file == nullptr) {
    return 4;
  }
  std::fwrite(line.data(), 1, line.size(), file);
  std::fclose(file);
  return 0;
}
