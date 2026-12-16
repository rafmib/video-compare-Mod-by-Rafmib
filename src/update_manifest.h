#pragma once
#include <string>
#include <utility>
#include <vector>

// Reading the two documents of the update check: update.json (written by scripts/Publish-Release.ps1) and the answer of the GitHub API
// for the latest release (the list of its files). Portable code with no network or file access, so it is unit tested everywhere.

// A small JSON tree, enough for those documents.
struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type{Type::Null};
  bool boolean{false};
  double number{0.0};
  std::string text;
  std::vector<JsonValue> items;
  std::vector<std::pair<std::string, JsonValue>> members;

  const JsonValue* find(const std::string& key) const;  // the first member with that key; nullptr when absent or not an object
  std::string string_or(const std::string& key, const std::string& fallback = std::string()) const;
};

// Parses a whole document (UTF-8, optional byte order mark, nesting limited to 32 levels). False with *error set when it is not valid JSON.
bool parse_json(const std::string& text, JsonValue* out, std::string* error);

struct UpdatePackageInfo {
  std::string file;                 // the file name of the zip, also the name of the release asset
  unsigned long long size{0};
  std::string sha256;               // 64 lower-case hexadecimal digits
  std::string version;              // the FFmpeg package only: the FFmpeg version it carries
};

struct UpdateManifest {
  std::string version;              // "<YYYYMMDD>-mod.<n>"
  std::string released;
  std::string notes;
  UpdatePackageInfo app;
  UpdatePackageInfo ffmpeg;
  bool has_ffmpeg{false};
};

// Checks the schema (1), that the version parses, and that every package has a plain file name ending in ".zip", a size and a SHA-256.
bool parse_update_manifest(const std::string& text, UpdateManifest* out, std::string* error);

struct ReleaseAsset {
  std::string name;
  std::string url;                  // browser_download_url
};

// The answer of GET /repos/<owner>/<repo>/releases/latest: the tag and the assets (name and download address).
bool parse_release_assets(const std::string& text, std::string* tag, std::vector<ReleaseAsset>* assets, std::string* error);

const ReleaseAsset* find_release_asset(const std::vector<ReleaseAsset>& assets, const std::string& name);

// True when the FFmpeg that is installed (av_version_info(), for example "9.1-full_build-www.gyan.dev") is the version the package
// carries (update.json "9.1"): equal, or the same text followed by '-'.
bool ffmpeg_version_matches(const std::string& installed, const std::string& package_version);

// A short summary of the release notes for the About tab: at most max_lines non-empty lines, Markdown markers (#, *, -, backticks) removed
// from the start of each line, each cut to max_chars characters with "..."; "..." as a last line when more text follows.
std::string summarize_release_notes(const std::string& notes, size_t max_lines, size_t max_chars);

// True when the last check is old enough for a new automatic one: never checked (last_check <= 0), or more than 24 hours ago, or the
// clock went back (last_check in the future by more than a day). Times are seconds since 1970.
bool update_check_due(long long last_check, long long now);
