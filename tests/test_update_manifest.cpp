// Unit test of the portable parts of the updater: the JSON reader, update.json, the GitHub release answer, the address rules, the helper's
// command line and the small decisions (daily check, FFmpeg version, notes summary). No network and no files.
#include <cstdlib>
#include <iostream>
#include <string>
#include "update_helper_args.h"
#include "update_manifest.h"
#include "update_url.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << what << std::endl;
  }
}

const std::string SHA = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::string manifest_text(const std::string& version, const std::string& extra_app = "", const std::string& ffmpeg = "") {
  return "{\n  \"schema\": 1,\n  \"version\": \"" + version + "\",\n  \"released\": \"2026-12-20T10:00:00Z\",\n  \"notes\": \"First line\\nSecond \\\"quoted\\\" line \\u00e9\",\n"
         "  \"app\": {\"file\": \"video-compare-" + version + "-win64-app.zip\", \"size\": 2097152, \"sha256\": \"" + SHA + "\"" + extra_app + "}" +
         (ffmpeg.empty() ? std::string() : ",\n  \"ffmpeg\": " + ffmpeg) + "\n}\n";
}

const std::string FFMPEG = "{\"file\": \"video-compare-ffmpeg-9.1-win64.zip\", \"size\": 100663296, \"sha256\": \"" + SHA + "\", \"version\": \"9.1\"}";

void test_json() {
  JsonValue value;
  std::string error;
  check(parse_json("{\"a\": [1, 2.5, -3e2, true, false, null, \"x\"], \"b\": {\"c\": \"\\u00e9\\ud83d\\ude00\\n\"}}", &value, &error), "json: a document is read: " + error);
  const JsonValue* a = value.find("a");
  check(a != nullptr && a->items.size() == 7 && a->items[1].number == 2.5 && a->items[2].number == -300.0 && a->items[3].boolean && a->items[5].type == JsonValue::Type::Null && a->items[6].text == "x", "json: array values");
  const JsonValue* b = value.find("b");
  check(b != nullptr && b->string_or("c") == "\xC3\xA9\xF0\x9F\x98\x80\n", "json: \\u escapes and a surrogate pair become UTF-8");
  check(parse_json("\xEF\xBB\xBF{}", &value, &error), "json: a byte order mark is skipped");
  check(!parse_json("", &value, &error), "json: empty text");
  check(!parse_json("{\"a\": }", &value, &error), "json: a missing value");
  check(!parse_json("{\"a\": 1} x", &value, &error), "json: text after the document");
  check(!parse_json("{\"a\": \"\\ud83d\"}", &value, &error), "json: an unpaired surrogate");
  check(!parse_json("[1, 2", &value, &error), "json: an unterminated array");
  check(!parse_json("{\"a\": \"bad\x01\"}", &value, &error), "json: a control character in a string");
  std::string deep(40, '[');
  deep += std::string(40, ']');
  check(!parse_json(deep, &value, &error), "json: nesting deeper than 32");
}

void test_manifest() {
  UpdateManifest manifest;
  std::string error;
  check(parse_update_manifest(manifest_text("20261201-mod.1"), &manifest, &error), "manifest: app only: " + error);
  check(manifest.version == "20261201-mod.1" && manifest.app.file == "video-compare-20261201-mod.1-win64-app.zip" && manifest.app.size == 2097152 && manifest.app.sha256 == SHA && !manifest.has_ffmpeg, "manifest: app fields");
  check(manifest.notes == "First line\nSecond \"quoted\" line \xC3\xA9", "manifest: notes with escapes");
  check(parse_update_manifest(manifest_text("20261201-mod.2", "", FFMPEG), &manifest, &error), "manifest: with ffmpeg: " + error);
  check(manifest.has_ffmpeg && manifest.ffmpeg.version == "9.1" && manifest.ffmpeg.size == 100663296, "manifest: ffmpeg fields");

  std::string upper = manifest_text("20261201-mod.1");
  upper.replace(upper.find(SHA), SHA.size(), "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF");
  check(parse_update_manifest(upper, &manifest, &error) && manifest.app.sha256 == SHA, "manifest: an upper-case digest is normalised");

  check(!parse_update_manifest("{}", &manifest, &error), "manifest: empty object");
  check(!parse_update_manifest("[]", &manifest, &error), "manifest: not an object");
  std::string schema2 = manifest_text("20261201-mod.1");
  schema2.replace(schema2.find("\"schema\": 1"), 11, "\"schema\": 2");
  check(!parse_update_manifest(schema2, &manifest, &error), "manifest: an unknown schema");
  check(!parse_update_manifest(manifest_text("soon"), &manifest, &error), "manifest: a version that does not parse");
  std::string short_sha = manifest_text("20261201-mod.1");
  short_sha.replace(short_sha.find(SHA), SHA.size(), "abcd");
  check(!parse_update_manifest(short_sha, &manifest, &error), "manifest: a short digest");
  std::string slash = manifest_text("20261201-mod.1");
  slash.replace(slash.find("video-compare-20261201-mod.1-win64-app.zip"), 8, "..\\\\evil/");
  check(!parse_update_manifest(slash, &manifest, &error), "manifest: a file name with separators");
  std::string not_zip = manifest_text("20261201-mod.1");
  not_zip.replace(not_zip.find("-app.zip"), 8, "-app.exe");
  check(!parse_update_manifest(not_zip, &manifest, &error), "manifest: a file that is not a zip");
  check(!parse_update_manifest(manifest_text("20261201-mod.1", "", "{\"file\": \"f.zip\", \"size\": 5, \"sha256\": \"" + SHA + "\"}"), &manifest, &error), "manifest: an ffmpeg package without a version");
  std::string zero_size = manifest_text("20261201-mod.1");
  zero_size.replace(zero_size.find("2097152"), 7, "0");
  check(!parse_update_manifest(zero_size, &manifest, &error), "manifest: a zero size");
}

void test_release_assets() {
  const std::string answer =
      "{\"tag_name\": \"20261201-mod.1\", \"assets\": [{\"name\": \"update.json\", \"browser_download_url\": \"https://github.com/o/r/releases/download/t/update.json\", \"size\": 5},"
      " {\"name\": \"a.zip\", \"browser_download_url\": \"https://github.com/o/r/releases/download/t/a.zip\"}, {\"name\": \"broken\"}]}";
  std::string tag;
  std::vector<ReleaseAsset> assets;
  std::string error;
  check(parse_release_assets(answer, &tag, &assets, &error), "assets: parsed: " + error);
  check(tag == "20261201-mod.1" && assets.size() == 2, "assets: the tag and the two usable files");
  const ReleaseAsset* found = find_release_asset(assets, "a.zip");
  check(found != nullptr && found->url == "https://github.com/o/r/releases/download/t/a.zip", "assets: find by name");
  check(find_release_asset(assets, "nope.zip") == nullptr, "assets: a missing name");
  check(!parse_release_assets("{\"message\": \"Not Found\"}", &tag, &assets, &error), "assets: an answer with no list of files");
}

void test_url() {
  UpdateUrl url;
  check(parse_update_url("https://api.github.com/repos/o/r/releases/latest", &url) && url.secure && url.host == "api.github.com" && url.port == 443 && url.path == "/repos/o/r/releases/latest", "url: the API address");
  check(parse_update_url("http://127.0.0.1:8123/latest", &url) && !url.secure && url.port == 8123 && url.path == "/latest", "url: a loopback address with a port");
  check(parse_update_url("https://GitHub.com", &url) && url.host == "github.com" && url.path == "/", "url: lower-cased host, no path");
  check(!parse_update_url("ftp://github.com/x", &url), "url: another scheme");
  check(!parse_update_url("https://user@github.com/x", &url), "url: a user name");
  check(!parse_update_url("https://github.com:99999/x", &url), "url: a port out of range");
  check(!parse_update_url("https://git hub.com/x", &url), "url: a space");
  check(!parse_update_url("https:///x", &url), "url: no host");

  check(update_url_text_allowed("https://api.github.com/repos/o/r/releases/latest", false), "allowed: api.github.com");
  check(update_url_text_allowed("https://github.com/o/r/releases/download/t/a.zip", false), "allowed: github.com");
  check(update_url_text_allowed("https://release-assets.githubusercontent.com/x?y=1", false), "allowed: githubusercontent.com subdomain");
  check(!update_url_text_allowed("https://evilgithub.com/x", false), "not allowed: a host that merely ends with github.com");
  check(!update_url_text_allowed("https://github.com.evil.com/x", false), "not allowed: github.com as a subdomain of another host");
  check(!update_url_text_allowed("http://github.com/x", false), "not allowed: plain http to github.com");
  check(!update_url_text_allowed("http://127.0.0.1:8000/x", false), "not allowed: loopback without the test variable");
  check(update_url_text_allowed("http://127.0.0.1:8000/x", true), "allowed: loopback with the test variable");
  check(!update_url_text_allowed("http://localhost:8000/x", true), "not allowed: localhost, only 127.0.0.1");
  check(!update_url_text_allowed("http://192.168.1.5/x", true), "not allowed: another local address");
  check(!update_url_text_allowed("https://127.0.0.1/x", true), "not allowed: https to loopback");
}

void test_helper_args() {
  UpdateHelperRequest request;
  request.folder = "D:\\Apps\\video compare";
  request.version = "20261201-mod.2";
  request.wait_pid = 4242;
  request.packages.push_back({"app", "https://github.com/o/r/releases/download/t/app.zip", 2097152, SHA});
  request.packages.push_back({"ffmpeg", "https://github.com/o/r/releases/download/t/ff.zip", 100663296, SHA});
  request.restart_arguments = {"-v", "--", "D:\\a b\\left.mkv", "right.mkv"};
  UpdateHelperRequest parsed;
  std::string error;
  check(parse_update_helper_arguments(build_update_helper_arguments(request), &parsed, &error), "args: round trip parses: " + error);
  check(parsed.folder == request.folder && parsed.version == request.version && parsed.wait_pid == 4242 && parsed.packages.size() == 2, "args: folder, version, pid, packages");
  check(parsed.packages[1].kind == "ffmpeg" && parsed.packages[1].size == 100663296 && parsed.packages[1].sha256 == SHA && parsed.packages[0].url == request.packages[0].url, "args: package fields");
  check(parsed.restart_arguments == request.restart_arguments, "args: the restart arguments, also those that look like options or hold a '--'");
  check(!parse_update_helper_arguments({"--folder", "D:\\x", "--version", "v", "--wait-pid", "1"}, &parsed, &error), "args: no app package");
  check(!parse_update_helper_arguments({"--folder", "D:\\x", "--version"}, &parsed, &error), "args: a missing value");
  check(!parse_update_helper_arguments({"--folder", "D:\\x", "--version", "v", "--bogus", "1", "--app", "u", "1", "s"}, &parsed, &error), "args: an unknown option");
  check(!parse_update_helper_arguments({"--folder", "D:\\x", "--version", "v", "--app", "u", "12x", "s"}, &parsed, &error), "args: a size that is not a number");
}

void test_decisions() {
  check(ffmpeg_version_matches("9.1-full_build-www.gyan.dev", "9.1"), "ffmpeg: the installed build of the same version");
  check(ffmpeg_version_matches("9.1", "9.1"), "ffmpeg: equal");
  check(!ffmpeg_version_matches("9.10-full_build", "9.1"), "ffmpeg: 9.10 is not 9.1");
  check(!ffmpeg_version_matches("9.0.1-full_build", "9.1"), "ffmpeg: another version");
  check(!ffmpeg_version_matches("", "9.1"), "ffmpeg: nothing installed");
  check(!ffmpeg_version_matches("9.1", ""), "ffmpeg: nothing in the package");

  check(summarize_release_notes("# Title\n\n- one\n* two\r\n\n`three`\nfour\nfive", 3, 40) == "Title\none\ntwo\n...", "notes: markers removed, three lines then an ellipsis");
  check(summarize_release_notes("- **Sync**: no click, see `--time-shift`.\n**Bold** 2 * 3\n`a**b` and **c**", 3, 60) == "Sync: no click, see --time-shift.\nBold 2 * 3\na**b and c", "notes: bold markers and backquotes are removed inside a line");
  check(summarize_release_notes("```\ncode\n```", 3, 40) == "code", "notes: a code fence is not a line");
  check(summarize_release_notes("short", 3, 40) == "short", "notes: one short line");
  check(summarize_release_notes("0123456789012345", 3, 10) == "0123456...", "notes: a long line is cut");
  check(summarize_release_notes("", 3, 10).empty(), "notes: empty");
  check(summarize_release_notes("\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", 1, 6) == "\xC3\xA9...", "notes: a UTF-8 character is not cut in two");

  const long long day = 24LL * 3600;
  check(update_check_due(0, 1000000), "due: never checked");
  check(!update_check_due(1000000, 1000000 + day - 1), "due: not yet after 24 hours less a second");
  check(update_check_due(1000000, 1000000 + day), "due: after 24 hours");
  check(!update_check_due(1000000 + 3600, 1000000), "due: the last check is slightly in the future (a small clock correction)");
  check(update_check_due(1000000 + 2 * day, 1000000), "due: the clock went back by more than a day");
}

}  // namespace

int main() {
  test_json();
  test_manifest();
  test_release_assets();
  test_url();
  test_helper_args();
  test_decisions();
  if (failures > 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_update_manifest: all checks passed" << std::endl;
  return 0;
}
