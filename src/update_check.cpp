#include "utf8_win.h"
#include "update_check.h"
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <thread>
#include "http_get.h"
#include "shell_launcher_args.h"
#include "update_url.h"
#include "version.h"
#ifdef _WIN32
#include <shellapi.h>
#endif

namespace {

constexpr const char* UPDATE_HELPER_NAME = "video-compare-update.exe";
constexpr const char* UPDATE_FILE_NAME = "update.json";

#ifdef _WIN32
bool file_exists(const std::string& path) {
  const DWORD attributes = GetFileAttributesW(utf8_to_wide(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// True when a file can be created in the folder (it is deleted again at once).
bool folder_is_writable(const std::string& folder) {
  const std::wstring probe = utf8_to_wide(folder + "update-write-test.tmp");
  const HANDLE handle = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  CloseHandle(handle);
  return true;
}

std::string running_exe_path() {
  std::wstring buffer(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
  buffer.resize(length);
  return wide_to_utf8(buffer);
}

std::vector<std::string> own_arguments() {
  std::vector<std::string> args;
  int count = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
  if (argv != nullptr) {
    for (int i = 1; i < count; ++i) {  // the program name is not an argument
      args.push_back(wide_to_utf8(argv[i]));
    }
    LocalFree(argv);
  }
  return args;
}
#endif

}  // namespace

UpdateEnvironment detect_update_environment(const std::string& exe_path) {
  UpdateEnvironment environment;
  environment.exe_path = exe_path;
#ifdef _WIN32
  const size_t separator = exe_path.find_last_of("\\/");
  if (separator == std::string::npos) {
    environment.reason = "The folder of the program is unknown.";
    return environment;
  }
  environment.folder = exe_path.substr(0, separator + 1);
  if (!file_exists(environment.folder + "installed.txt") && !file_exists(environment.folder + "portable.txt")) {
    environment.reason = "Updates are only for a copy made by the setup program or the portable package (installed.txt or portable.txt is missing next to the program).";
    return environment;
  }
  if (!folder_is_writable(environment.folder)) {
    environment.reason = "The folder of the program cannot be written to.";
    return environment;
  }
  environment.active = true;
#else
  environment.reason = "Updates are available on Windows only.";
#endif
  return environment;
}

UpdateEnvironment detect_update_environment() {
#ifdef _WIN32
  return detect_update_environment(running_exe_path());
#else
  return detect_update_environment(std::string());
#endif
}

void delete_old_update_files(const UpdateEnvironment& environment) {
#ifdef _WIN32
  if (!environment.active) {
    return;
  }
  // "licenses" is the only folder of the packages. Other folders may hold files of the user and are not searched.
  for (const std::string& folder : {environment.folder, environment.folder + "licenses\\"}) {
    WIN32_FIND_DATAW data;
    const HANDLE handle = FindFirstFileW(utf8_to_wide(folder + "*.old").c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) {
      continue;
    }
    do {
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        DeleteFileW(utf8_to_wide(folder).append(data.cFileName).c_str());
      }
    } while (FindNextFileW(handle, &data) != 0);
    FindClose(handle);
  }
#else
  (void)environment;
#endif
}

struct UpdateChecker::Shared {
  UpdateEnvironment environment;
  std::string current_version;
  std::string installed_ffmpeg;
  Fetcher fetcher;

  mutable std::mutex mutex;
  mutable std::condition_variable idle;
  UpdateStatus status;
  UpdateManifest manifest;
  std::string app_url;
  std::string ffmpeg_url;
  bool running{false};
};

namespace {

bool default_fetch(const std::string& url, const std::string& accept, std::string* body, long* http_status, std::string* error) {
  HttpGetOptions options;
  options.accept = accept;
  options.timeout_ms = 10000;
  options.max_bytes = 2ULL * 1024 * 1024;
  return http_get_string(url, options, body, error, http_status);
}

// The check itself, on the background thread. Everything it learns is stored in shared under the lock at the end.
void run_check(const std::shared_ptr<UpdateChecker::Shared>& shared, bool manual);

}  // namespace

UpdateChecker::UpdateChecker(const UpdateEnvironment& environment, const std::string& current_version, const std::string& installed_ffmpeg_version) : shared_(std::make_shared<Shared>()) {
  shared_->environment = environment;
  shared_->current_version = current_version;
  shared_->installed_ffmpeg = installed_ffmpeg_version;
  shared_->fetcher = default_fetch;
}

UpdateChecker::~UpdateChecker() {
  // A check still running keeps the shared state alive through its own reference and ends with the process.
}

bool UpdateChecker::active() const {
  return shared_->environment.active;
}

const UpdateEnvironment& UpdateChecker::environment() const {
  return shared_->environment;
}

void UpdateChecker::set_fetcher(Fetcher fetcher) {
  std::lock_guard<std::mutex> lock(shared_->mutex);
  shared_->fetcher = std::move(fetcher);
}

namespace {

void run_check(const std::shared_ptr<UpdateChecker::Shared>& shared, const bool manual) {
  UpdateStatus result;
  result.manual = manual;
  UpdateManifest manifest;
  std::string app_url;
  std::string ffmpeg_url;
  UpdateChecker::Fetcher fetcher;
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    fetcher = shared->fetcher;
  }

  const std::string test_url = update_test_url();
  const std::string latest_url = !test_url.empty() ? test_url : std::string("https://api.github.com/repos/") + UPDATE_GITHUB_REPO + "/releases/latest";
  std::string body;
  std::string error;
  long http_status = 0;
  bool done = false;

  if (!update_url_text_allowed(latest_url, !test_url.empty())) {
    result.state = UpdateState::Failed;
    result.error = "The update address is not allowed: " + latest_url;
    done = true;
  }
  if (!done && !fetcher(latest_url, "application/vnd.github+json", &body, &http_status, &error)) {
    if (http_status == 404) {
      result.state = UpdateState::UpToDate;  // no release has been published yet
      done = true;
    } else {
      result.state = UpdateState::Failed;
      result.error = "Could not reach the update server: " + error;
      done = true;
    }
  }
  std::vector<ReleaseAsset> assets;
  std::string tag;
  if (!done) {
    if (!parse_release_assets(body, &tag, &assets, &error)) {
      result.state = UpdateState::Failed;
      result.error = "The release answer is not readable: " + error;
      done = true;
    }
  }
  const ReleaseAsset* manifest_asset = done ? nullptr : find_release_asset(assets, UPDATE_FILE_NAME);
  if (!done && manifest_asset == nullptr) {
    result.state = UpdateState::UpToDate;  // a release without update.json is not one this updater can use
    done = true;
  }
  if (!done && !update_url_text_allowed(manifest_asset->url, !test_url.empty())) {
    result.state = UpdateState::Failed;
    result.error = "The address of update.json is not allowed";
    done = true;
  }
  if (!done) {
    if (!fetcher(manifest_asset->url, "application/octet-stream", &body, &http_status, &error)) {
      result.state = UpdateState::Failed;
      result.error = "Could not read update.json: " + error;
      done = true;
    } else if (!parse_update_manifest(body, &manifest, &error)) {
      result.state = UpdateState::Failed;
      result.error = "update.json is not usable: " + error;
      done = true;
    }
  }
  if (!done) {
    if (!is_newer_version(manifest.version, shared->current_version)) {
      result.state = UpdateState::UpToDate;
    } else {
      result.ffmpeg_changes = manifest.has_ffmpeg && !ffmpeg_version_matches(shared->installed_ffmpeg, manifest.ffmpeg.version);
      const ReleaseAsset* app_asset = find_release_asset(assets, manifest.app.file);
      const ReleaseAsset* ffmpeg_asset = result.ffmpeg_changes ? find_release_asset(assets, manifest.ffmpeg.file) : nullptr;
      if (app_asset == nullptr || (result.ffmpeg_changes && ffmpeg_asset == nullptr)) {
        result.state = UpdateState::Failed;
        result.error = "The release " + manifest.version + " does not list every file it needs";
      } else if (!update_url_text_allowed(app_asset->url, !test_url.empty()) || (ffmpeg_asset != nullptr && !update_url_text_allowed(ffmpeg_asset->url, !test_url.empty()))) {
        result.state = UpdateState::Failed;
        result.error = "A package address of the release is not allowed";
      } else {
        result.state = UpdateState::Available;
        result.new_version = manifest.version;
        result.notes = manifest.notes;
        result.download_bytes = manifest.app.size + (result.ffmpeg_changes ? manifest.ffmpeg.size : 0);
        app_url = app_asset->url;
        ffmpeg_url = ffmpeg_asset != nullptr ? ffmpeg_asset->url : std::string();
      }
    }
  }

  result.checked_at = static_cast<long long>(std::time(nullptr));
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    result.generation = shared->status.generation + 1;
    shared->status = result;
    shared->manifest = manifest;
    shared->app_url = app_url;
    shared->ffmpeg_url = ffmpeg_url;
    shared->running = false;
  }
  shared->idle.notify_all();
}

}  // namespace

void UpdateChecker::start_check(const bool manual) {
  std::shared_ptr<Shared> shared = shared_;
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    if (!shared->environment.active || shared->running) {
      return;
    }
    shared->running = true;
    shared->status.state = UpdateState::Checking;
    shared->status.manual = manual;
  }
  std::thread([shared, manual]() { run_check(shared, manual); }).detach();
}

UpdateStatus UpdateChecker::status() const {
  std::lock_guard<std::mutex> lock(shared_->mutex);
  return shared_->status;
}

void UpdateChecker::wait_idle() const {
  std::unique_lock<std::mutex> lock(shared_->mutex);
  shared_->idle.wait(lock, [this]() { return !shared_->running; });
}

bool UpdateChecker::build_install_request(const std::vector<std::string>& restart_arguments, const unsigned long pid, UpdateHelperRequest* request, std::string* error) const {
  std::lock_guard<std::mutex> lock(shared_->mutex);
  if (!shared_->environment.active || shared_->status.state != UpdateState::Available) {
    *error = "There is no update to install.";
    return false;
  }
  UpdateHelperRequest result;
  result.folder = shared_->environment.folder;
  while (!result.folder.empty() && (result.folder.back() == '\\' || result.folder.back() == '/')) {
    result.folder.pop_back();
  }
  result.version = shared_->status.new_version;
  result.wait_pid = pid;
  result.restart_arguments = restart_arguments;
  result.packages.push_back({"app", shared_->app_url, shared_->manifest.app.size, shared_->manifest.app.sha256});
  if (shared_->status.ffmpeg_changes) {
    result.packages.push_back({"ffmpeg", shared_->ffmpeg_url, shared_->manifest.ffmpeg.size, shared_->manifest.ffmpeg.sha256});
  }
  *request = result;
  return true;
}

bool UpdateChecker::launch_install(std::string* error) {
#ifdef _WIN32
  UpdateHelperRequest request;
  if (!build_install_request(own_arguments(), GetCurrentProcessId(), &request, error)) {
    return false;
  }
  const std::wstring helper = utf8_to_wide(shared_->environment.folder + UPDATE_HELPER_NAME);
  if (GetFileAttributesW(helper.c_str()) == INVALID_FILE_ATTRIBUTES) {
    *error = std::string(UPDATE_HELPER_NAME) + " was not found next to the program.";
    return false;
  }
  std::wstring command_line = quote_command_line_argument(helper);
  for (const std::string& argument : build_update_helper_arguments(request)) {
    command_line += L" " + quote_command_line_argument(utf8_to_wide(argument));
  }
  STARTUPINFOW startup;
  ZeroMemory(&startup, sizeof(startup));
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process;
  ZeroMemory(&process, sizeof(process));
  if (CreateProcessW(helper.c_str(), &command_line[0], nullptr, nullptr, FALSE, 0, nullptr, utf8_to_wide(shared_->environment.folder).c_str(), &startup, &process) == 0) {
    *error = "Could not start " + std::string(UPDATE_HELPER_NAME) + " (Windows error " + std::to_string(GetLastError()) + ").";
    return false;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
#else
  *error = "Updates are available on Windows only.";
  return false;
#endif
}
