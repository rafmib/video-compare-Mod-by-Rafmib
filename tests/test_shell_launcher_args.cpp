// Tests of the argument quoting of video-compare-shell.exe: what the launcher builds must be read back unchanged by CommandLineToArgvW.
#include <iostream>
#include <string>
#include <vector>
#include "shell_launcher_args.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

void check_quoted(const std::wstring& argument, const std::wstring& expected, const std::string& what) {
  if (quote_command_line_argument(argument) != expected) {
    std::wcerr << L"FAIL: " << what.c_str() << L" (got [" << quote_command_line_argument(argument) << L"], expected [" << expected << L"])" << std::endl;
    ++failures;
  }
}

#ifdef _WIN32
// Builds a command line the way the launcher does and parses it with CommandLineToArgvW.
void check_round_trip(const std::vector<std::wstring>& arguments, const std::string& what) {
  std::wstring command_line = quote_command_line_argument(L"C:\\Program Files\\vc\\video-compare.exe");
  for (const std::wstring& argument : arguments) {
    command_line += L" " + quote_command_line_argument(argument);
  }
  int count = 0;
  wchar_t** parsed = CommandLineToArgvW(command_line.c_str(), &count);
  if (parsed == nullptr || count != static_cast<int>(arguments.size()) + 1) {
    check(false, what + ": wrong argument count " + std::to_string(count));
    if (parsed != nullptr) {
      LocalFree(parsed);
    }
    return;
  }
  check(std::wstring(parsed[0]) == L"C:\\Program Files\\vc\\video-compare.exe", what + ": the program path");
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] != parsed[i + 1]) {
      std::wcerr << L"FAIL: " << what.c_str() << L": argument " << i << L" read back as [" << parsed[i + 1] << L"] from [" << arguments[i] << L"]" << std::endl;
      ++failures;
    }
  }
  LocalFree(parsed);
}
#endif

}  // namespace

int main() {
  // Exact forms (the same on every platform).
  check_quoted(L"plain", L"plain", "plain argument is left alone");
  check_quoted(L"--explorer-add", L"--explorer-add", "an option is left alone");
  check_quoted(L"", L"\"\"", "an empty argument is quoted");
  check_quoted(L"a b", L"\"a b\"", "a space gets quotes");
  check_quoted(L"C:\\My Videos\\film.mkv", L"\"C:\\My Videos\\film.mkv\"", "backslashes inside are kept");
  check_quoted(L"C:\\My Videos\\", L"\"C:\\My Videos\\\\\"", "a trailing backslash is doubled before the closing quote");
  check_quoted(L"C:\\Videos\\", L"C:\\Videos\\", "a trailing backslash without space needs no quote");
  check_quoted(L"say \"hi\"", L"\"say \\\"hi\\\"\"", "quotes are escaped");
  check_quoted(L"a\\\"b", L"\"a\\\\\\\"b\"", "backslashes before a quote are doubled and the quote escaped");
  check_quoted(L"tab\there", L"\"tab\there\"", "a tab gets quotes");

#ifdef _WIN32
  const std::vector<std::wstring> arguments = {
      L"--explorer-add",
      L"",
      L"D:\\Films\\Dune Part Two (2024)\\Dune.Part.Two.2024.2160p.UHD.mkv",
      L"D:\\Films\\trailing space dir \\",
      L"D:\\Films\\trailing\\",
      L"\\\\server\\share name\\movie 1.mkv",
      L"\\\\server\\share name\\",
      L"he said \"hello\" and left",
      L"ends with quote\"",
      L"\"",
      L"\\\"",
      L"\\\\\"",
      L"a\\\\\\\"b c",
      L"tab\tinside",
      L"caf\u00e9 \u65e5\u672c\u8a9e \u0442\u0435\u0441\u0442.mkv",
      L"D:\\Vid\u00e9os\\\u00e9t\u00e9 (2023)\\f\u00eate.mkv",
      L"100% $HOME ^& (x) 'y' `z`",
      L"%1",
  };
  check_round_trip(arguments, "all arguments together");
  for (size_t i = 0; i < arguments.size(); ++i) {
    check_round_trip({arguments[i]}, "argument " + std::to_string(i) + " alone");
    check_round_trip({L"first arg", arguments[i], L"last"}, "argument " + std::to_string(i) + " in the middle");
  }
#endif

  if (failures > 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_shell_launcher_args: all checks passed" << std::endl;
  return 0;
}
