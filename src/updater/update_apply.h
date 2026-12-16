#pragma once
#include <functional>
#include <string>
#include <vector>
#include "../update_helper_args.h"

// The APPLY step of the updater, run by video-compare-update.exe (never by video-compare.exe): download the packages, check them, unpack
// them into a staging folder, replace the files of the installation and restart the program.
//
//   <folder>\update-staging\<package>.zip         the downloads (the uninstaller removes the staging folder too)
//   <folder>\update-staging\new\...               the unpacked files
//
// The steps, in this order: delete the "*.old" files of an earlier update; download every package and compare its size and SHA-256 with
// the request; unpack every package into the staging folder; then replace the files: each file of the installation that has a new version
// is renamed to "<name>.old" (Windows lets a running program and a loaded library be renamed) and the new file is moved in. Nothing of the
// installation changes before the replacement starts, and when one step of it fails, every change made so far is undone (the renamed
// files are renamed back and the new files that were moved in are removed). The staging folder is deleted in every case.

struct UpdateApplyHooks {
  // Reports the progress: a short text and 0..100 (or -1 when unknown).
  std::function<void(const std::string& text, int percent)> progress;
  // Downloads url into the file (replacing it) and returns false with *error set. progress gets the bytes received and the total (0: unknown).
  // The default downloads with http_get.
  std::function<bool(const std::string& url, const std::string& file, std::function<void(unsigned long long, unsigned long long)> progress, std::string* error)> download;
  // For tests: called before the n-th file (0-based) of the replacement is renamed; returning false makes that step fail.
  std::function<bool(size_t index)> before_replace;
};

// The files that are never replaced, whatever a package holds: the markers that say how this copy was installed, and the uninstaller.
bool is_protected_update_file(const std::string& relative_path);

struct UpdateApplyResult {
  bool ok{false};
  std::string error;                          // when not ok: what went wrong, and "nothing was changed" or "the previous files were restored"
  bool changed{false};                        // the installation holds the new version
  std::vector<std::string> replaced_files;    // relative paths ("/" separators) of the files replaced or added
};

// Runs every step above for the request (folder, packages). The addresses are checked with update_url.h by the default download.
UpdateApplyResult apply_update(const UpdateHelperRequest& request, UpdateApplyHooks hooks);

// The replacement step on its own: moves the files of new_root (relative paths) into folder, renaming the existing ones to ".old".
// Undoes everything and returns false when one step fails.
bool replace_files(const std::string& folder, const std::string& new_root, const std::vector<std::string>& files, const UpdateApplyHooks& hooks, std::string* error);

// Deletes the "*.old" files of the folder (files only, not below it). Returns the number that could not be deleted.
int delete_old_files_in(const std::string& folder);

// Deletes a folder with everything in it (files and folders; no link is followed). The path must contain "update-staging".
bool delete_staging_folder(const std::string& folder);

// Starts the program of the installation again with the same arguments, without a console window. Returns "" or the error.
std::string restart_program(const std::string& folder, const std::vector<std::string>& arguments);

// Waits (at most timeout_ms) until the process with this id has ended; true when it ended or does not exist.
bool wait_for_process_exit(unsigned long pid, unsigned timeout_ms);
