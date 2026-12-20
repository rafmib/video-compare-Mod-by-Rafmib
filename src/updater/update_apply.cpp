#include "update_apply.h"
#include <algorithm>
#include <cstdio>
#include <set>
#include "../http_get.h"
#include "../shell_launcher_args.h"
#include "../update_url.h"
#include "../utf8_win.h"
#include "sha256.h"
#include "zip_extract.h"

#ifdef _WIN32

namespace {

constexpr const char* STAGING_NAME = "update-staging";

std::string backslashes(std::string path) {
  std::replace(path.begin(), path.end(), '/', '\\');
  return path;
}

bool path_exists(const std::string& path) {
  return GetFileAttributesW(utf8_to_wide(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool rename_path(const std::string& from, const std::string& to) {
  return MoveFileExW(utf8_to_wide(from).c_str(), utf8_to_wide(to).c_str(), MOVEFILE_COPY_ALLOWED) != 0;
}

std::string parent_of(const std::string& path) {
  const size_t pos = path.find_last_of("\\/");
  return pos == std::string::npos ? std::string() : path.substr(0, pos);
}

bool is_hex_digest(const std::string& text) {
  if (text.size() != 64) {
    return false;
  }
  for (const char ch : text) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool default_download(const std::string& url, const std::string& file, const std::function<void(unsigned long long, unsigned long long)>& progress, std::string* error) {
  FILE* out = _wfopen(utf8_to_wide(file).c_str(), L"wb");
  if (out == nullptr) {
    *error = "Cannot write " + file;
    return false;
  }
  HttpGetOptions options;
  options.accept = "application/octet-stream";
  options.timeout_ms = 30000;
  options.max_bytes = 2ULL * 1024 * 1024 * 1024;
  bool write_failed = false;
  const bool ok = http_get(
      url, options,
      [out, &write_failed](const char* data, size_t size) {
        if (std::fwrite(data, 1, size, out) != size) {
          write_failed = true;
          return false;
        }
        return true;
      },
      progress, error);
  const bool closed = std::fclose(out) == 0;
  if (!ok) {
    if (write_failed) {
      *error = "Cannot write " + file + " (the disk may be full)";
    }
    DeleteFileW(utf8_to_wide(file).c_str());
    return false;
  }
  if (!closed) {
    *error = "Cannot write " + file + " (the disk may be full)";
    DeleteFileW(utf8_to_wide(file).c_str());
    return false;
  }
  return true;
}

unsigned long long file_size_of(const std::string& path) {
  WIN32_FILE_ATTRIBUTE_DATA data;
  if (GetFileAttributesExW(utf8_to_wide(path).c_str(), GetFileExInfoStandard, &data) == 0) {
    return 0;
  }
  return (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

struct ReplacedFile {
  std::string target;
  std::string old_path;
  bool had_old{false};
};

void undo_replacements(const std::vector<ReplacedFile>& done, std::string* problems) {
  for (auto it = done.rbegin(); it != done.rend(); ++it) {
    DeleteFileW(utf8_to_wide(it->target).c_str());
    if (it->had_old && !rename_path(it->old_path, it->target)) {
      *problems += (problems->empty() ? "" : ", ") + it->target;
    }
  }
}

}  // namespace

bool is_protected_update_file(const std::string& relative_path) {
  std::string name = relative_path;
  std::replace(name.begin(), name.end(), '\\', '/');
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch); });
  return name == "installed.txt" || name == "portable.txt" || name == "uninstall.exe";
}

int delete_old_files_in(const std::string& folder) {
  int failed = 0;
  WIN32_FIND_DATAW data;
  const HANDLE handle = FindFirstFileW(utf8_to_wide(backslashes(folder) + "\\*.old").c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    return 0;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      if (DeleteFileW((utf8_to_wide(backslashes(folder)) + L"\\" + data.cFileName).c_str()) == 0) {
        ++failed;
      }
    }
  } while (FindNextFileW(handle, &data) != 0);
  FindClose(handle);
  return failed;
}

bool delete_staging_folder(const std::string& folder) {
  if (folder.find(STAGING_NAME) == std::string::npos) {
    return false;  // never delete anything else
  }
  const std::wstring root = utf8_to_wide(backslashes(folder));
  WIN32_FIND_DATAW data;
  const HANDLE handle = FindFirstFileW((root + L"\\*").c_str(), &data);
  bool ok = true;
  if (handle != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      const std::wstring full = root + L"\\" + name;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        // A link is removed itself, never followed.
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
          ok = RemoveDirectoryW(full.c_str()) != 0 && ok;
        } else {
          ok = DeleteFileW(full.c_str()) != 0 && ok;
        }
      } else if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        ok = delete_staging_folder(wide_to_utf8(full)) && ok;
      } else {
        SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
        ok = DeleteFileW(full.c_str()) != 0 && ok;
      }
    } while (FindNextFileW(handle, &data) != 0);
    FindClose(handle);
  }
  return RemoveDirectoryW(root.c_str()) != 0 && ok;
}

bool replace_files(const std::string& folder, const std::string& new_root, const std::vector<std::string>& files, const UpdateApplyHooks& hooks, std::string* error) {
  std::vector<ReplacedFile> done;
  const std::string base = backslashes(folder);
  const std::string source_base = backslashes(new_root);
  for (size_t index = 0; index < files.size(); ++index) {
    const std::string relative = backslashes(files[index]);
    ReplacedFile entry;
    entry.target = base + "\\" + relative;
    std::string problem;
    if (hooks.before_replace && !hooks.before_replace(index)) {
      problem = "The replacement of " + relative + " was stopped";
    } else if (!parent_of(entry.target).empty() && !make_directories_utf8(parent_of(entry.target))) {
      problem = "Cannot create the folder of " + relative;
    } else {
      entry.had_old = path_exists(entry.target);
      entry.old_path = entry.target + ".old";
      if (entry.had_old) {
        if (path_exists(entry.old_path) && DeleteFileW(utf8_to_wide(entry.old_path).c_str()) == 0) {
          problem = "Cannot remove the old file " + relative + ".old (it is in use)";
        } else if (!rename_path(entry.target, entry.old_path)) {
          problem = "Cannot rename " + relative + " (Windows error " + std::to_string(GetLastError()) + ")";
        }
      }
      if (problem.empty() && !rename_path(source_base + "\\" + relative, entry.target)) {
        problem = "Cannot put the new " + relative + " in place (Windows error " + std::to_string(GetLastError()) + ")";
        if (entry.had_old) {
          rename_path(entry.old_path, entry.target);  // this file is back at once; the ones before it are undone below
        }
        entry.had_old = false;
        entry.target.clear();
      }
    }
    if (!problem.empty()) {
      std::string not_restored;
      undo_replacements(done, &not_restored);
      *error = problem + (not_restored.empty() ? ". The previous files were restored." : ". Some previous files could not be restored: " + not_restored + ".");
      return false;
    }
    done.push_back(entry);
  }
  return true;
}

UpdateApplyResult apply_update(const UpdateHelperRequest& request, UpdateApplyHooks hooks) {
  UpdateApplyResult result;
  const auto report = [&hooks](const std::string& text, const int percent) {
    if (hooks.progress) {
      hooks.progress(text, percent);
    }
  };
  if (!hooks.download) {
    hooks.download = default_download;
  }
  const std::string folder = backslashes(request.folder);
  const std::string staging = folder + "\\" + STAGING_NAME;
  const std::string unpacked = staging + "\\new";
  const bool loopback_allowed = !update_test_url().empty();

  const auto fail = [&](const std::string& text) {
    delete_staging_folder(staging);
    result.ok = false;
    result.error = text;
    return result;
  };

  if (folder.empty() || !path_exists(folder + "\\video-compare.exe")) {
    return fail("The installation folder does not hold video-compare.exe: " + folder);
  }
  if (!path_exists(folder + "\\installed.txt") && !path_exists(folder + "\\portable.txt")) {
    return fail("The folder is not an installed or portable copy (installed.txt or portable.txt is missing), so it is not updated.");
  }
  for (const UpdatePackageRequest& package : request.packages) {
    if (!update_url_text_allowed(package.url, loopback_allowed)) {
      return fail("A download address is not allowed: " + package.url);
    }
    if (!is_hex_digest(package.sha256) || package.size == 0) {
      return fail("The request has no valid size or SHA-256 for the " + package.kind + " package.");
    }
  }

  report("Preparing the update", 0);
  if (path_exists(staging)) {
    delete_staging_folder(staging);  // what a failed update left behind
  }
  delete_old_files_in(folder);
  delete_old_files_in(folder + "\\licenses");  // the only folder of the packages
  if (!make_directories_utf8(staging)) {
    return fail("Cannot create the staging folder " + staging);
  }

  // Download and check every package; nothing of the installation is touched yet.
  unsigned long long total_bytes = 0;
  for (const UpdatePackageRequest& package : request.packages) {
    total_bytes += package.size;
  }
  unsigned long long done_bytes = 0;
  std::vector<std::string> zip_files;
  for (const UpdatePackageRequest& package : request.packages) {
    const std::string zip_path = staging + "\\" + package.kind + ".zip";
    const unsigned long long base_bytes = done_bytes;
    report("Downloading the " + std::string(package.kind == "app" ? "program" : "FFmpeg libraries"), total_bytes > 0 ? static_cast<int>(base_bytes * 70 / total_bytes) : 0);
    std::string error;
    const auto progress = [&](unsigned long long received, unsigned long long) {
      report("Downloading the " + std::string(package.kind == "app" ? "program" : "FFmpeg libraries"), total_bytes > 0 ? static_cast<int>(std::min<unsigned long long>(70, (base_bytes + received) * 70 / total_bytes)) : 0);
    };
    if (!hooks.download(package.url, zip_path, progress, &error)) {
      return fail("Download failed: " + error + ". Nothing was changed.");
    }
    if (file_size_of(zip_path) != package.size) {
      return fail("The downloaded " + package.kind + " package has the wrong size (" + std::to_string(file_size_of(zip_path)) + " bytes, expected " + std::to_string(package.size) + "). Nothing was changed.");
    }
    std::string digest;
    report("Checking the download", static_cast<int>(base_bytes * 70 / std::max<unsigned long long>(1, total_bytes)));
    if (!sha256_file_hex(zip_path, &digest) || digest != package.sha256) {
      return fail("The downloaded " + package.kind + " package does not match its SHA-256 checksum, so it was not used. Nothing was changed.");
    }
    done_bytes += package.size;
    zip_files.push_back(zip_path);
  }

  // Unpack into the staging folder.
  report("Unpacking", 75);
  std::vector<std::string> files;
  std::set<std::string> seen;
  for (const std::string& zip_path : zip_files) {
    std::vector<std::string> names;
    std::string error;
    if (!unzip_to_folder(zip_path, unpacked, &names, &error)) {
      return fail("Cannot unpack the update: " + error + ". Nothing was changed.");
    }
    for (const std::string& name : names) {
      if (!is_protected_update_file(name) && seen.insert(name).second) {
        files.push_back(name);
      }
    }
  }
  if (std::find(files.begin(), files.end(), "video-compare.exe") == files.end()) {
    return fail("The update package does not contain video-compare.exe. Nothing was changed.");
  }

  // Wait until the program that started the helper has ended; renaming would work while it runs, but a clean start is better.
  if (request.wait_pid != 0) {
    report("Waiting for video-compare to close", 80);
    wait_for_process_exit(request.wait_pid, 30000);
  }

  report("Installing the new files", 85);
  std::string error;
  if (!replace_files(folder, unpacked, files, hooks, &error)) {
    return fail("The update could not be installed: " + error);
  }
  result.replaced_files = files;
  result.changed = true;
  result.ok = true;
  delete_staging_folder(staging);
  report("Update installed", 100);
  return result;
}

std::string restart_program(const std::string& folder, const std::vector<std::string>& arguments) {
  const std::wstring program = utf8_to_wide(backslashes(folder) + "\\video-compare.exe");
  std::wstring command_line = quote_command_line_argument(program);
  for (const std::string& argument : arguments) {
    command_line += L" " + quote_command_line_argument(utf8_to_wide(argument));
  }
  STARTUPINFOW startup;
  ZeroMemory(&startup, sizeof(startup));
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process;
  ZeroMemory(&process, sizeof(process));
  if (CreateProcessW(program.c_str(), &command_line[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, utf8_to_wide(backslashes(folder)).c_str(), &startup, &process) == 0) {
    return "Could not start video-compare.exe (Windows error " + std::to_string(GetLastError()) + ")";
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return std::string();
}

bool wait_for_process_exit(const unsigned long pid, const unsigned timeout_ms) {
  const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (process == nullptr) {
    return true;  // already gone
  }
  const DWORD waited = WaitForSingleObject(process, timeout_ms);
  CloseHandle(process);
  return waited == WAIT_OBJECT_0;
}

#else  // not Windows: the helper exists for Windows only

bool is_protected_update_file(const std::string&) { return true; }
int delete_old_files_in(const std::string&) { return 0; }
bool delete_staging_folder(const std::string&) { return false; }
bool replace_files(const std::string&, const std::string&, const std::vector<std::string>&, const UpdateApplyHooks&, std::string* error) {
  *error = "Updates are available on Windows only";
  return false;
}
UpdateApplyResult apply_update(const UpdateHelperRequest&, UpdateApplyHooks) {
  UpdateApplyResult result;
  result.error = "Updates are available on Windows only";
  return result;
}
std::string restart_program(const std::string&, const std::vector<std::string>&) { return "Updates are available on Windows only"; }
bool wait_for_process_exit(unsigned long, unsigned) { return true; }

#endif
