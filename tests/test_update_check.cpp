// Unit test of the update CHECK of video-compare.exe, with an injected fetcher (no network): the copies that may update themselves and the
// ones that may not, the answers of the server (no release, up to date, newer, bad answers), when the FFmpeg package is needed, and the
// request handed to the helper. The loopback address used by the end-to-end test is not contacted here.
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include "update_check.h"
#include "update_url.h"
#include "utf8_win.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << what << std::endl;
  }
}

const std::string SHA = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
const std::string API = "https://api.github.com/repos/";

std::string manifest_json(const std::string& version, const std::string& ffmpeg_version) {
  return "{\"schema\": 1, \"version\": \"" + version + "\", \"released\": \"2026-12-20T10:00:00Z\", \"notes\": \"Better things\", "
         "\"app\": {\"file\": \"video-compare-" + version + "-win64-app.zip\", \"size\": 2000, \"sha256\": \"" + SHA + "\"}, "
         "\"ffmpeg\": {\"file\": \"video-compare-ffmpeg-" + ffmpeg_version + "-win64.zip\", \"size\": 90000, \"sha256\": \"" + SHA + "\", \"version\": \"" + ffmpeg_version + "\"}}";
}

std::string release_json(const std::string& version, const std::string& ffmpeg_version, const bool with_manifest = true, const bool with_ffmpeg_asset = true) {
  const std::string base = "https://github.com/o/r/releases/download/" + version + "/";
  std::string assets = "[";
  if (with_manifest) {
    assets += "{\"name\": \"update.json\", \"browser_download_url\": \"" + base + "update.json\"},";
  }
  assets += "{\"name\": \"video-compare-" + version + "-win64-app.zip\", \"browser_download_url\": \"" + base + "app.zip\"}";
  if (with_ffmpeg_asset) {
    assets += ",{\"name\": \"video-compare-ffmpeg-" + ffmpeg_version + "-win64.zip\", \"browser_download_url\": \"" + base + "ffmpeg.zip\"}";
  }
  assets += "]";
  return "{\"tag_name\": \"" + version + "\", \"assets\": " + assets + "}";
}

struct FakeServer {
  std::map<std::string, std::pair<long, std::string>> answers;  // url -> status, body
  int requests{0};
  UpdateChecker::Fetcher fetcher() {
    return [this](const std::string& url, const std::string&, std::string* body, long* status, std::string* error) {
      ++requests;
      const auto it = answers.find(url);
      if (it == answers.end()) {
        *status = 0;
        *error = "no route to " + url;
        return false;
      }
      *status = it->second.first;
      if (it->second.first != 200) {
        *error = "HTTP status " + std::to_string(it->second.first);
        return false;
      }
      *body = it->second.second;
      return true;
    };
  }
  void publish(const std::string& version, const std::string& ffmpeg_version) {
    answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {200, release_json(version, ffmpeg_version)};
    answers["https://github.com/o/r/releases/download/" + version + "/update.json"] = {200, manifest_json(version, ffmpeg_version)};
  }
};

UpdateEnvironment active_environment() {
  UpdateEnvironment environment;
  environment.active = true;
  environment.folder = "D:\\Apps\\video-compare\\";
  environment.exe_path = "D:\\Apps\\video-compare\\video-compare.exe";
  return environment;
}

UpdateStatus run_check(UpdateChecker& checker, const bool manual = true) {
  checker.start_check(manual);
  checker.wait_idle();
  return checker.status();
}

void test_checks() {
  FakeServer server;
  UpdateChecker checker(active_environment(), "20261123-mod.1", "9.1-full_build-www.gyan.dev");
  checker.set_fetcher(server.fetcher());
  check(checker.status().state == UpdateState::Idle, "a new checker is idle");

  // No release has been published: the API answers 404, which means "no update".
  server.answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {404, ""};
  UpdateStatus status = run_check(checker);
  check(status.state == UpdateState::UpToDate && status.generation == 1 && status.checked_at > 0 && status.manual, "a 404 is 'no update'");

  // The same version: up to date.
  server.publish("20261123-mod.1", "9.1");
  status = run_check(checker, false);
  check(status.state == UpdateState::UpToDate && status.generation == 2 && !status.manual, "the same version is up to date");

  // An older version (a release that was re-published): not newer.
  server.publish("20261101-mod.9", "9.1");
  check(run_check(checker).state == UpdateState::UpToDate, "an older version is not an update");

  // A newer app with the same FFmpeg: only the app package.
  server.publish("20261201-mod.1", "9.1");
  status = run_check(checker);
  check(status.state == UpdateState::Available && status.new_version == "20261201-mod.1" && status.notes == "Better things" && !status.ffmpeg_changes, "a newer version with the same FFmpeg: app only");
  UpdateHelperRequest request;
  std::string error;
  check(checker.build_install_request({"-v", "left.mkv", "right.mkv"}, 99, &request, &error), "the install request is built: " + error);
  check(request.packages.size() == 1 && request.packages[0].kind == "app" && request.packages[0].url == "https://github.com/o/r/releases/download/20261201-mod.1/app.zip" && request.packages[0].size == 2000 && request.packages[0].sha256 == SHA,
        "the request holds the app package only");
  check(request.folder == "D:\\Apps\\video-compare" && request.version == "20261201-mod.1" && request.wait_pid == 99 && request.restart_arguments.size() == 3, "the request holds the folder, version, pid and the arguments to restart with");

  // A newer app with another FFmpeg: both packages.
  server.publish("20261202-mod.1", "9.2");
  status = run_check(checker);
  check(status.state == UpdateState::Available && status.ffmpeg_changes, "another FFmpeg version: the FFmpeg package too");
  check(checker.build_install_request({}, 1, &request, &error) && request.packages.size() == 2 && request.packages[1].kind == "ffmpeg" && request.packages[1].size == 90000, "the request holds both packages");

  // Bad answers.
  server.answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {500, ""};
  status = run_check(checker);
  check(status.state == UpdateState::Failed && !status.error.empty(), "a server error is a failure");
  check(!checker.build_install_request({}, 1, &request, &error), "no request after a failure");
  server.answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {200, "not json"};
  check(run_check(checker).state == UpdateState::Failed, "an answer that is not JSON is a failure");
  server.answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {200, release_json("20261203-mod.1", "9.1", false)};
  check(run_check(checker).state == UpdateState::UpToDate, "a release without update.json is ignored");
  server.publish("20261203-mod.1", "9.1");
  server.answers["https://github.com/o/r/releases/download/20261203-mod.1/update.json"] = {200, "{\"schema\": 1}"};
  check(run_check(checker).state == UpdateState::Failed, "an update.json that is not usable is a failure");
  server.publish("20261203-mod.1", "9.2");
  server.answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {200, release_json("20261203-mod.1", "9.2", true, false)};
  status = run_check(checker);
  check(status.state == UpdateState::Failed && status.error.find("does not list") != std::string::npos, "a package missing from the release is a failure");
  server.publish("20261203-mod.1", "9.1");
  std::string tampered = release_json("20261203-mod.1", "9.1");
  tampered.replace(tampered.find("https://github.com/o/r/releases/download/20261203-mod.1/app.zip"), 5, "http:");
  server.answers[API + UPDATE_GITHUB_REPO + "/releases/latest"] = {200, tampered};
  check(run_check(checker).state == UpdateState::Failed, "a package address that is not https to GitHub is refused");
}

void test_inactive() {
  FakeServer server;
  UpdateEnvironment environment;  // not active
  environment.reason = "not installed";
  UpdateChecker checker(environment, "20261123-mod.1", "9.1");
  checker.set_fetcher(server.fetcher());
  server.publish("20261201-mod.1", "9.1");
  checker.start_check(true);
  checker.wait_idle();
  check(server.requests == 0 && checker.status().state == UpdateState::Idle, "a copy that may not update never asks the server");
  UpdateHelperRequest request;
  std::string error;
  check(!checker.build_install_request({}, 1, &request, &error), "a copy that may not update builds no install request");
}

void test_no_two_checks() {
  FakeServer server;
  UpdateChecker checker(active_environment(), "20261123-mod.1", "9.1");
  server.publish("20261201-mod.1", "9.1");
  UpdateChecker::Fetcher inner = server.fetcher();
  int running = 0;
  int peak = 0;
  checker.set_fetcher([&](const std::string& url, const std::string& accept, std::string* body, long* status, std::string* error) {
    ++running;
    peak = running > peak ? running : peak;
#ifdef _WIN32
    Sleep(50);
#endif
    const bool ok = inner(url, accept, body, status, error);
    --running;
    return ok;
  });
  checker.start_check(true);
  checker.start_check(true);  // ignored while the first runs
  checker.start_check(false);
  checker.wait_idle();
  check(peak == 1 && checker.status().generation == 1, "a second check is not started while one runs");
}

#ifdef _WIN32
std::string temp_folder(const std::string& name) {
  wchar_t buffer[MAX_PATH + 2];
  const DWORD length = GetTempPathW(MAX_PATH + 1, buffer);
  std::string base = wide_to_utf8(std::wstring(buffer, length));
  return base + name + "_" + std::to_string(GetCurrentProcessId());
}

void write_file(const std::string& path, const std::string& text) {
  FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"wb");
  if (file != nullptr) {
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
  }
}

bool exists(const std::string& path) {
  return GetFileAttributesW(utf8_to_wide(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

void test_environment() {
  const std::string folder = temp_folder("vc_update_check_test");
  CreateDirectoryW(utf8_to_wide(folder).c_str(), nullptr);
  const std::string exe = folder + "\\video-compare.exe";
  write_file(exe, "x");

  UpdateEnvironment environment = detect_update_environment(exe);
  check(!environment.active && !environment.reason.empty(), "a folder without a marker is not active (a copy inside another tool's folder never checks)");

  write_file(folder + "\\installed.txt", "");
  environment = detect_update_environment(exe);
  check(environment.active && environment.folder == folder + "\\", "installed.txt makes the copy active");
  check(!exists(folder + "\\update-write-test.tmp"), "the write test leaves no file behind");
  DeleteFileW(utf8_to_wide(folder + "\\installed.txt").c_str());

  write_file(folder + "\\portable.txt", "");
  check(detect_update_environment(exe).active, "portable.txt makes the copy active");

  // The old files of an earlier update are deleted, other files stay.
  write_file(folder + "\\video-compare.exe.old", "old");
  write_file(folder + "\\avcodec-63.dll.old", "old");
  write_file(folder + "\\notes.txt", "keep");
  CreateDirectoryW(utf8_to_wide(folder + "\\licenses").c_str(), nullptr);
  CreateDirectoryW(utf8_to_wide(folder + "\\mine").c_str(), nullptr);
  write_file(folder + "\\licenses\\a.txt", "keep");
  write_file(folder + "\\licenses\\a.txt.old", "old");
  write_file(folder + "\\mine\\film.old", "keep");
  delete_old_update_files(detect_update_environment(exe));
  check(!exists(folder + "\\video-compare.exe.old") && !exists(folder + "\\avcodec-63.dll.old") && exists(folder + "\\notes.txt") && exists(exe), "*.old files are deleted, nothing else");
  check(!exists(folder + "\\licenses\\a.txt.old") && exists(folder + "\\licenses\\a.txt"), "*.old files of the licenses folder are deleted too");
  check(exists(folder + "\\mine\\film.old"), "other folders are not searched");

  // Without a marker the *.old files are not touched.
  DeleteFileW(utf8_to_wide(folder + "\\portable.txt").c_str());
  write_file(folder + "\\x.old", "old");
  delete_old_update_files(detect_update_environment(exe));
  check(exists(folder + "\\x.old"), "a copy without a marker deletes nothing");

  const char* names[] = {"\\video-compare.exe", "\\x.old", "\\notes.txt", "\\licenses\\a.txt", "\\mine\\film.old"};
  for (const char* name : names) {
    DeleteFileW(utf8_to_wide(folder + name).c_str());
  }
  RemoveDirectoryW(utf8_to_wide(folder + "\\licenses").c_str());
  RemoveDirectoryW(utf8_to_wide(folder + "\\mine").c_str());
  RemoveDirectoryW(utf8_to_wide(folder).c_str());
  check(!exists(folder), "the scratch folder is removed");
}
#endif

}  // namespace

int main() {
  test_checks();
  test_inactive();
  test_no_two_checks();
#ifdef _WIN32
  test_environment();
#endif
  if (failures > 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_update_check: all checks passed" << std::endl;
  return 0;
}
