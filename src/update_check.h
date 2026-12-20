#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "update_helper_args.h"
#include "update_manifest.h"

// The update CHECK of video-compare.exe (Windows only; elsewhere it is never active): a background thread asks the GitHub API for the
// latest release of the fork, reads its update.json and tells whether it is newer than this program. Nothing is downloaded here
// beyond those two small documents. Installing is done by video-compare-update.exe, which launch_install() starts; the download, the
// SHA-256 check, the unpacking and the replacement of the files are not part of this program (see src/updater/).

// The one place that names the GitHub repository that publishes the releases (owner/name).
constexpr const char* UPDATE_GITHUB_REPO = "rafmib/video-compare-Mod-by-Rafmib";

// Whether this copy may update itself: installed.txt (written by the setup program) or portable.txt (in the portable zip) sits next to the
// executable and the folder can be written to. A copy anywhere else, for example inside another tool's folder, never checks and never updates.
struct UpdateEnvironment {
  bool active{false};
  std::string reason;    // when not active: why, in a sentence
  std::string folder;    // the folder of the executable, with a trailing separator
  std::string exe_path;
};

// The environment of the running executable; the overload takes any executable path (for tests).
UpdateEnvironment detect_update_environment();
UpdateEnvironment detect_update_environment(const std::string& exe_path);

// Deletes the "*.old" files next to the executable and in its "licenses" folder that an earlier update left behind (the program that was replaced could not delete
// itself while it ran). Does nothing unless the folder holds installed.txt or portable.txt. Failures are ignored.
void delete_old_update_files(const UpdateEnvironment& environment);

enum class UpdateState { Idle, Checking, UpToDate, Available, Failed };

struct UpdateStatus {
  UpdateState state{UpdateState::Idle};
  std::string new_version;
  std::string notes;
  std::string error;
  bool ffmpeg_changes{false};   // the FFmpeg package would be downloaded too
  unsigned long long download_bytes{0};  // what Install would download
  bool manual{false};           // the last check was asked with "Check now"
  long long checked_at{0};      // seconds since 1970 of the last finished check; 0: none yet
  unsigned generation{0};       // goes up each time a check finishes, so the caller can notice it
};

class UpdateChecker {
 public:
  // The fetcher gets an address and returns the body (injectable for tests; the default is http_get_string).
  using Fetcher = std::function<bool(const std::string& url, const std::string& accept, std::string* body, long* http_status, std::string* error)>;

  UpdateChecker(const UpdateEnvironment& environment, const std::string& current_version, const std::string& installed_ffmpeg_version);
  UpdateChecker(const UpdateChecker&) = delete;
  UpdateChecker& operator=(const UpdateChecker&) = delete;
  ~UpdateChecker();

  bool active() const;
  const UpdateEnvironment& environment() const;
  void set_fetcher(Fetcher fetcher);

  // Starts a check in a background thread; ignored while one runs or when the copy is not active.
  void start_check(bool manual);
  UpdateStatus status() const;
  // For tests: waits until no check is running.
  void wait_idle() const;

  // Starts video-compare-update.exe (next to the running executable) for the release found by the last check, with the arguments of the
  // running program for the restart. True when the helper was started; the caller then quits at once. Only valid while the state is Available.
  bool launch_install(std::string* error);
  // The arguments of launch_install without starting anything (tests): the helper's command line for the current status.
  bool build_install_request(const std::vector<std::string>& restart_arguments, unsigned long pid, UpdateHelperRequest* request, std::string* error) const;

 struct Shared;  // implementation detail, shared with the background thread

 private:
  std::shared_ptr<Shared> shared_;
};
