#pragma once
#include <string>
#include <vector>

// The video file extensions of the Explorer context menu (with the dot, lower case). Header only: video-compare.exe uses them for the
// registration, video-compare-shell.exe for the file filter of "Compare with...", and neither needs the code of the other.

// The ones ticked by default.
inline const std::vector<std::string>& explorer_default_extensions() {
  static const std::vector<std::string> list = {".mkv", ".mp4", ".m2ts", ".ts", ".mov", ".webm", ".hevc"};
  return list;
}

// The full list the Windows integration tab offers (also what unregistering cleans).
inline const std::vector<std::string>& explorer_all_extensions() {
  static const std::vector<std::string> list = {".mkv", ".mp4", ".m2ts", ".ts", ".mov", ".webm", ".hevc", ".avi", ".h264", ".y4m"};
  return list;
}
