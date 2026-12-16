#pragma once
#include <cstdlib>
#include <string>

struct VersionInfo {
  static const std::string version;
  static const std::string copyright;
  static const std::string mod;          // fork banner shown after the upstream version
  static const std::string mod_version;  // fork release version: upstream date tag + "-mod.<n>", also the git tag of a release
};

// Fork release versions have the form "<YYYYMMDD>-mod.<n>" (for example "20261123-mod.1"). The text after the date is optional when
// parsing, so the upstream tag "20261123-sarajevo" parses as date 20261123, counter 0. Header only (no link dependency), so the updater, the
// release script tests and tests/test_version_compare.cpp can all use it.
struct ParsedVersion {
  long date = 0;  // YYYYMMDD
  int counter = 0;  // the <n> of "-mod.<n>", 0 when absent
};

// Parses "20261123-mod.2" (an optional leading 'v' is ignored). Returns false when the text does not start with exactly 8 digits followed by
// the end of the text or a '-', or when "-mod." is not followed by a number.
inline bool parse_version(const std::string& text, ParsedVersion& out) {
  size_t pos = (!text.empty() && (text[0] == 'v' || text[0] == 'V')) ? 1 : 0;
  size_t digits = 0;
  long date = 0;
  while (pos + digits < text.size() && text[pos + digits] >= '0' && text[pos + digits] <= '9' && digits < 9) {
    date = date * 10 + (text[pos + digits] - '0');
    ++digits;
  }
  if (digits != 8) return false;
  pos += digits;
  int counter = 0;
  if (pos < text.size()) {
    if (text[pos] != '-') return false;
    ++pos;
    static const std::string tag = "mod.";
    if (text.compare(pos, tag.size(), tag) == 0) {
      pos += tag.size();
      size_t end = pos;
      long value = 0;
      while (end < text.size() && text[end] >= '0' && text[end] <= '9' && end - pos < 9) {
        value = value * 10 + (text[end] - '0');
        ++end;
      }
      if (end == pos) return false;
      if (end < text.size() && text[end] != '-' && text[end] != '+') return false;
      counter = static_cast<int>(value);
    }
  }
  out.date = date;
  out.counter = counter;
  return true;
}

// Compares two versions: negative when a is older than b, 0 when equal, positive when a is newer. The date part decides first, then the
// counter. Returns false (and leaves result untouched) when either text does not parse.
inline bool compare_versions(const std::string& a, const std::string& b, int& result) {
  ParsedVersion pa, pb;
  if (!parse_version(a, pa) || !parse_version(b, pb)) return false;
  if (pa.date != pb.date) {
    result = pa.date < pb.date ? -1 : 1;
  } else if (pa.counter != pb.counter) {
    result = pa.counter < pb.counter ? -1 : 1;
  } else {
    result = 0;
  }
  return true;
}

// True only when both texts parse and candidate is strictly newer than current (the updater's question).
inline bool is_newer_version(const std::string& candidate, const std::string& current) {
  int result = 0;
  return compare_versions(candidate, current, result) && result > 0;
}

// "20261123-sarajevo [Mod by Rafmib] 20261123-mod.1": the upstream version, the fork banner and the fork release version, as shown by
// --version, the usage text, the verbose log and the About tab. (Needs version.cpp at link time, like VersionInfo itself.)
inline std::string version_with_mod() {
  return VersionInfo::version + " " + VersionInfo::mod + " " + VersionInfo::mod_version;
}
