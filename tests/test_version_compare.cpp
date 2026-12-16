// Tests of the fork version string and its comparison (the date part first, then the counter after "-mod."). version.cpp is included
// directly so the test links with nothing else (the makefile links a plain test with its own object only).
#include <iostream>
#include <string>
#include "version.cpp"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

// expected: -1, 0 or 1 for a < b, a == b, a > b; 2 for "does not compare" (a text that does not parse).
void check_compare(const std::string& a, const std::string& b, const int expected) {
  int result = 99;
  const bool ok = compare_versions(a, b, result);
  if (expected == 2) {
    check(!ok, "[" + a + "] vs [" + b + "] must not compare");
    check(result == 99, "a failed comparison leaves the result alone for [" + a + "] vs [" + b + "]");
    return;
  }
  check(ok, "[" + a + "] vs [" + b + "] must compare");
  const int sign = result < 0 ? -1 : (result > 0 ? 1 : 0);
  check(sign == expected, "[" + a + "] vs [" + b + "] expected " + std::to_string(expected) + ", got " + std::to_string(result));
}

void test_parse() {
  ParsedVersion v;
  check(parse_version("20261123-mod.1", v) && v.date == 20261123 && v.counter == 1, "parse 20261123-mod.1");
  check(parse_version("20261216-mod.12", v) && v.date == 20261216 && v.counter == 12, "parse 20261216-mod.12");
  check(parse_version("v20261216-mod.3", v) && v.date == 20261216 && v.counter == 3, "parse with a leading v");
  check(parse_version("20261123-sarajevo", v) && v.date == 20261123 && v.counter == 0, "the upstream tag parses with counter 0");
  check(parse_version("20261123", v) && v.date == 20261123 && v.counter == 0, "a bare date parses");
  check(parse_version("20261123-mod.2-rc1", v) && v.counter == 2, "a suffix after the counter is ignored");
  check(!parse_version("", v), "empty text");
  check(!parse_version("latest", v), "no digits");
  check(!parse_version("2026112-mod.1", v), "seven digits");
  check(!parse_version("202611231-mod.1", v), "nine digits");
  check(!parse_version("20261123mod.1", v), "no dash after the date");
  check(!parse_version("20261123-mod.", v), "no counter after mod.");
  check(!parse_version("20261123-mod.x", v), "non numeric counter");
  check(!parse_version("20261123-mod.1x", v), "garbage glued to the counter");
}

void test_order() {
  check_compare("20261123-mod.1", "20261123-mod.1", 0);
  check_compare("20261123-mod.1", "20261123-mod.2", -1);
  check_compare("20261123-mod.10", "20261123-mod.9", 1);  // numeric, not text, comparison
  check_compare("20261123-mod.9", "20261201-mod.1", -1);  // the date decides before the counter
  check_compare("20261201-mod.1", "20261123-mod.99", 1);
  check_compare("20270101-mod.1", "20261231-mod.5", 1);
  check_compare("20261123-sarajevo", "20261123-mod.1", -1);  // the plain upstream tag is older than the first fork release
  check_compare("v20261123-mod.2", "20261123-mod.2", 0);
  check_compare("latest", "20261123-mod.1", 2);
  check_compare("20261123-mod.1", "", 2);
}

void test_newer() {
  check(is_newer_version("20261123-mod.2", "20261123-mod.1"), "mod.2 is newer than mod.1");
  check(is_newer_version("20261201-mod.1", "20261123-mod.4"), "a later date is newer");
  check(!is_newer_version("20261123-mod.1", "20261123-mod.1"), "equal is not newer");
  check(!is_newer_version("20261123-mod.1", "20261123-mod.2"), "older is not newer");
  check(!is_newer_version("garbage", "20261123-mod.1"), "an unparsable candidate is never newer");
  check(!is_newer_version("20261123-mod.2", "garbage"), "an unparsable current version is never updated");
}

void test_built_in_version() {
  ParsedVersion mod, upstream;
  check(parse_version(VersionInfo::mod_version, mod), "the built-in fork version parses: " + VersionInfo::mod_version);
  check(VersionInfo::mod_version.find("-mod.") == 8, "the built-in fork version has the form YYYYMMDD-mod.<n>");
  check(mod.counter >= 1, "the built-in fork counter starts at 1");
  check(parse_version(VersionInfo::version, upstream), "the upstream version parses: " + VersionInfo::version);
  check(mod.date >= upstream.date, "the fork date is the upstream date or later");
}

}  // namespace

int main() {
  test_parse();
  test_order();
  test_newer();
  test_built_in_version();
  if (failures != 0) {
    std::cerr << "test_version_compare: " << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_version_compare: all checks passed" << std::endl;
  return 0;
}
