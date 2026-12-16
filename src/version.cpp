#include "version.h"

const std::string VersionInfo::version = "20261123-sarajevo";
const std::string VersionInfo::copyright = "Copyright (c) 2018-2026 Jon Frydensbjerg, the video-compare community";
const std::string VersionInfo::mod = "[Mod by Rafmib]";
// Bump the counter for each release of the fork; reset it to 1 when the upstream date tag above changes (and set the date part to it).
// scripts/Publish-Release.ps1 reads this line, so keep the literal on one line.
const std::string VersionInfo::mod_version = "20261123-mod.1";
