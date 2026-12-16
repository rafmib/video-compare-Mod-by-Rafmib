#pragma once
#include <string>

struct VersionInfo {
  static const std::string version;
  static const std::string copyright;
  static const std::string mod;  // fork banner shown after the upstream version
};
