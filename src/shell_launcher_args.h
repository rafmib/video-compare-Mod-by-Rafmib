#pragma once
#include <string>

// Quoting of one argument for a Windows command line, so that CommandLineToArgvW (and the C runtime of video-compare.exe) reads it back unchanged.
// Header only, no Windows API, so the launcher and its unit test share it.
inline std::wstring quote_command_line_argument(const std::wstring& argument) {
  // Nothing to quote: a non-empty argument without space, tab, line feed, vertical tab or quote.
  if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    return argument;
  }
  std::wstring result = L"\"";
  for (auto it = argument.begin();; ++it) {
    size_t backslashes = 0;
    while (it != argument.end() && *it == L'\\') {
      ++it;
      ++backslashes;
    }
    if (it == argument.end()) {
      // Backslashes before the closing quote are doubled so that they do not escape it.
      result.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      // Backslashes before a quote are doubled, and the quote itself is escaped.
      result.append(backslashes * 2 + 1, L'\\');
      result.push_back(L'"');
    } else {
      result.append(backslashes, L'\\');
      result.push_back(*it);
    }
  }
  result.push_back(L'"');
  return result;
}
