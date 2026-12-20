// Unit test of the APPLY step of the updater (video-compare-update.exe): SHA-256, safe zip entry names, unpacking with miniz, and apply_update
// on a scratch "installed" folder with the download replaced by a copy of local zip files. Windows only (the helper replaces files by
// renaming them, which only makes sense there).
#include <iostream>
#include <string>

#ifndef _WIN32
int main() {
  std::cout << "test_update_apply: skipped (Windows only)" << std::endl;
  return 0;
}
#else

#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>
#include "miniz.h"
#include "updater/sha256.h"
#include "updater/update_apply.h"
#include "updater/zip_extract.h"
#include "utf8_win.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << what << std::endl;
  }
}

std::string scratch;

void write_file(const std::string& path, const std::string& text) {
  const size_t slash = path.find_last_of("\\/");
  if (slash != std::string::npos) {
    make_directories_utf8(path.substr(0, slash));
  }
  FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"wb");
  if (file != nullptr) {
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
  }
}

bool read_file(const std::string& path, std::string* text) {
  FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"rb");
  if (file == nullptr) {
    return false;
  }
  text->clear();
  char buffer[4096];
  size_t count = 0;
  while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    text->append(buffer, count);
  }
  std::fclose(file);
  return true;
}

bool exists(const std::string& path) {
  return GetFileAttributesW(utf8_to_wide(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::string content_of(const std::string& path) {
  std::string text;
  return read_file(path, &text) ? text : std::string("<missing>");
}

// Every file below the folder (not the staging folder): relative path -> content.
void collect(const std::string& root, const std::string& relative, std::map<std::string, std::string>* out) {
  WIN32_FIND_DATAW data;
  const HANDLE handle = FindFirstFileW(utf8_to_wide(root + (relative.empty() ? "" : "\\" + relative) + "\\*").c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE) {
    return;
  }
  do {
    const std::string name = wide_to_utf8(data.cFileName);
    if (name == "." || name == "..") {
      continue;
    }
    const std::string rel = relative.empty() ? name : relative + "\\" + name;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      collect(root, rel, out);
    } else {
      (*out)[rel] = content_of(root + "\\" + rel);
    }
  } while (FindNextFileW(handle, &data) != 0);
  FindClose(handle);
}

std::map<std::string, std::string> snapshot(const std::string& root) {
  std::map<std::string, std::string> files;
  collect(root, "", &files);
  return files;
}

bool make_zip(const std::string& path, const std::vector<std::pair<std::string, std::string>>& entries) {
  DeleteFileW(utf8_to_wide(path).c_str());
  for (const auto& entry : entries) {
    if (!mz_zip_add_mem_to_archive_file_in_place(path.c_str(), entry.first.c_str(), entry.second.data(), entry.second.size(), nullptr, 0, 6)) {
      return false;
    }
  }
  return true;
}

// A fresh "installed" folder: a program, a library, a settings-like file, a license, and the marker.
std::string make_install(const std::string& name) {
  const std::string folder = scratch + "\\" + name;
  write_file(folder + "\\video-compare.exe", "OLD EXE");
  write_file(folder + "\\video-compare-shell.exe", "OLD SHELL");
  write_file(folder + "\\avcodec-63.dll", "OLD AVCODEC");
  write_file(folder + "\\licenses\\a.txt", "OLD LICENSE");
  write_file(folder + "\\installed.txt", "marker");
  write_file(folder + "\\uninstall.exe", "UNINSTALLER");
  return folder;
}

struct Source {
  std::string url;
  std::string zip;
  unsigned long long size{0};
  std::string sha;
};

Source make_source(const std::string& name, const std::vector<std::pair<std::string, std::string>>& entries) {
  Source source;
  source.url = "https://github.com/o/r/releases/download/t/" + name + ".zip";
  source.zip = scratch + "\\" + name + ".zip";
  make_zip(source.zip, entries);
  std::string text;
  read_file(source.zip, &text);
  source.size = text.size();
  sha256_file_hex(source.zip, &source.sha);
  return source;
}

UpdateHelperRequest request_for(const std::string& folder, const std::vector<std::pair<std::string, Source>>& packages) {
  UpdateHelperRequest request;
  request.folder = folder;
  request.version = "20261201-mod.1";
  for (const auto& package : packages) {
    request.packages.push_back({package.first, package.second.url, package.second.size, package.second.sha});
  }
  return request;
}

// The download of the tests copies the zip the address stands for.
UpdateApplyHooks hooks_for(const std::vector<Source>& sources, int* downloads = nullptr) {
  UpdateApplyHooks hooks;
  hooks.download = [sources, downloads](const std::string& url, const std::string& file, std::function<void(unsigned long long, unsigned long long)> progress, std::string* error) {
    if (downloads != nullptr) {
      ++*downloads;
    }
    for (const Source& source : sources) {
      if (source.url == url) {
        std::string text;
        read_file(source.zip, &text);
        write_file(file, text);
        progress(text.size(), text.size());
        return true;
      }
    }
    *error = "no such address in the test: " + url;
    return false;
  };
  return hooks;
}

void test_sha256() {
  check(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 of the empty string");
  check(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 of abc");
  check(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "sha256 of the two-block vector");
  Sha256 hash;
  const std::string chunk(1000, 'a');
  for (int i = 0; i < 1000; ++i) {
    hash.update(chunk.data(), chunk.size());
  }
  check(hash.finish_hex() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "sha256 of a million a, in pieces");
  write_file(scratch + "\\sha_file.bin", "abc");
  std::string hex;
  check(sha256_file_hex(scratch + "\\sha_file.bin", &hex) && hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 of a file");
  check(!sha256_file_hex(scratch + "\\missing.bin", &hex), "sha256 of a missing file");
}

void test_entry_names() {
  check(is_safe_zip_entry_name("video-compare.exe") && is_safe_zip_entry_name("licenses/a.txt") && is_safe_zip_entry_name("licenses\\a.txt") && is_safe_zip_entry_name("licenses/"), "plain names are safe");
  check(!is_safe_zip_entry_name("") && !is_safe_zip_entry_name("../evil.txt") && !is_safe_zip_entry_name("a/../../evil.txt") && !is_safe_zip_entry_name("..\\evil.txt"), "parent folders are refused");
  check(!is_safe_zip_entry_name("/abs.txt") && !is_safe_zip_entry_name("\\abs.txt") && !is_safe_zip_entry_name("C:/abs.txt") && !is_safe_zip_entry_name("C:abs.txt"), "absolute names and drives are refused");
  check(!is_safe_zip_entry_name("a//b.txt") && !is_safe_zip_entry_name("./a.txt") && !is_safe_zip_entry_name("a/./b.txt"), "empty and dot components are refused");
  check(!is_safe_zip_entry_name("a:stream") && !is_safe_zip_entry_name("a|b") && !is_safe_zip_entry_name(std::string("a\x01") + "b"), "stream names and odd characters are refused");
  check(!is_safe_zip_entry_name(std::string(300, 'a')), "a very long name is refused");
  check(is_protected_update_file("installed.txt") && is_protected_update_file("Portable.TXT") && is_protected_update_file("uninstall.exe") && !is_protected_update_file("licenses/installed.txt") && !is_protected_update_file("video-compare.exe"), "the protected files");
}

void test_unzip() {
  const std::string zip = scratch + "\\unzip.zip";
  check(make_zip(zip, {{"a.txt", "alpha"}, {"licenses/b.txt", "beta"}, {"deep/er/c.bin", std::string(100000, 'c')}}), "a test zip is written");
  std::vector<std::string> files;
  std::string error;
  check(unzip_to_folder(zip, scratch + "\\unzipped", &files, &error), "unzip works: " + error);
  check(files.size() == 3 && content_of(scratch + "\\unzipped\\a.txt") == "alpha" && content_of(scratch + "\\unzipped\\licenses\\b.txt") == "beta" && content_of(scratch + "\\unzipped\\deep\\er\\c.bin") == std::string(100000, 'c'), "the files are unpacked with their folders");
  check(!unzip_to_folder(scratch + "\\nope.zip", scratch + "\\unzipped2", &files, &error), "a missing zip");
  write_file(scratch + "\\notzip.zip", "this is not a zip file at all, just text that is long enough to look at");
  check(!unzip_to_folder(scratch + "\\notzip.zip", scratch + "\\unzipped3", &files, &error), "a file that is not a zip");
  check(make_zip(scratch + "\\evil.zip", {{"ok.txt", "x"}, {"../evil.txt", "bad"}}), "an evil zip is written");
  check(!unzip_to_folder(scratch + "\\evil.zip", scratch + "\\unzipped4", &files, &error) && error.find("unsafe") != std::string::npos, "an entry that leaves the folder stops the unpacking");
  check(!exists(scratch + "\\evil.txt"), "nothing was written outside the folder");
  // A damaged archive: flip one byte inside the stored data (the CRC check must notice).
  std::string text;
  read_file(zip, &text);
  const size_t at = text.find("alpha");
  check(at != std::string::npos, "the test zip stores the small file as it is");
  if (at != std::string::npos) {
    text[at] = 'X';
    write_file(scratch + "\\damaged.zip", text);
    check(!unzip_to_folder(scratch + "\\damaged.zip", scratch + "\\unzipped5", &files, &error), "a damaged file inside the zip fails its CRC check");
  }
}

void test_apply_app_only() {
  const std::string folder = make_install("install_a");
  const Source app = make_source("app_a", {{"video-compare.exe", "NEW EXE"}, {"video-compare-shell.exe", "NEW SHELL"}, {"video-compare-update.exe", "NEW HELPER"}, {"README.md", "NEW README"}, {"licenses/a.txt", "NEW LICENSE"}, {"licenses/new.txt", "ADDED"}, {"installed.txt", "EVIL MARKER"}, {"uninstall.exe", "EVIL UNINSTALLER"}});
  int downloads = 0;
  int last_percent = -2;
  UpdateApplyHooks hooks = hooks_for({app}, &downloads);
  hooks.progress = [&](const std::string&, int percent) { last_percent = percent; };
  const UpdateApplyResult result = apply_update(request_for(folder, {{"app", app}}), hooks);
  check(result.ok && result.changed && result.error.empty(), "an update of the app package works: " + result.error);
  check(downloads == 1, "one download");
  check(content_of(folder + "\\video-compare.exe") == "NEW EXE" && content_of(folder + "\\video-compare.exe.old") == "OLD EXE", "the program is replaced and the old one is kept as .old");
  check(content_of(folder + "\\video-compare-shell.exe") == "NEW SHELL" && content_of(folder + "\\video-compare-update.exe") == "NEW HELPER" && content_of(folder + "\\README.md") == "NEW README", "the other files are replaced or added");
  check(content_of(folder + "\\licenses\\a.txt") == "NEW LICENSE" && content_of(folder + "\\licenses\\new.txt") == "ADDED" && content_of(folder + "\\licenses\\a.txt.old") == "OLD LICENSE", "files in folders");
  check(content_of(folder + "\\avcodec-63.dll") == "OLD AVCODEC" && !exists(folder + "\\avcodec-63.dll.old"), "a library that is not in the package is untouched");
  check(content_of(folder + "\\installed.txt") == "marker" && content_of(folder + "\\uninstall.exe") == "UNINSTALLER", "the markers and the uninstaller are never replaced");
  check(!exists(folder + "\\update-staging"), "the staging folder is gone");
  check(last_percent == 100, "the progress reaches 100");

  // The next update deletes the .old files of this one first (the program has been restarted by then).
  const Source second = make_source("app_a2", {{"video-compare.exe", "NEWER EXE"}});
  const UpdateApplyResult again = apply_update(request_for(folder, {{"app", second}}), hooks_for({second}));
  check(again.ok && content_of(folder + "\\video-compare.exe") == "NEWER EXE" && content_of(folder + "\\video-compare.exe.old") == "NEW EXE" && !exists(folder + "\\video-compare-shell.exe.old") && !exists(folder + "\\licenses\\a.txt.old"), "a second update starts by deleting the .old files of the first");
}

void test_apply_two_packages() {
  const std::string folder = make_install("install_b");
  const Source app = make_source("app_b", {{"video-compare.exe", "NEW EXE"}, {"licenses/a.txt", "APP LICENSE"}});
  const Source ffmpeg = make_source("ffmpeg_b", {{"avcodec-63.dll", "NEW AVCODEC"}, {"avutil-61.dll", "NEW AVUTIL"}, {"licenses/a.txt", "FFMPEG LICENSE"}});
  int downloads = 0;
  const UpdateApplyResult result = apply_update(request_for(folder, {{"app", app}, {"ffmpeg", ffmpeg}}), hooks_for({app, ffmpeg}, &downloads));
  check(result.ok && downloads == 2, "both packages are downloaded: " + result.error);
  check(content_of(folder + "\\avcodec-63.dll") == "NEW AVCODEC" && content_of(folder + "\\avutil-61.dll") == "NEW AVUTIL" && content_of(folder + "\\video-compare.exe") == "NEW EXE", "files of both packages");
  check(content_of(folder + "\\licenses\\a.txt") == "FFMPEG LICENSE" && !exists(folder + "\\licenses\\a.txt.old.old"), "a file in both packages is replaced once");
}

void expect_untouched(const std::string& folder, const std::map<std::string, std::string>& before, const std::string& what) {
  check(snapshot(folder) == before, what + ": the installation is byte for byte as before");
  check(!exists(folder + "\\update-staging"), what + ": the staging folder is gone");
}

void test_apply_failures() {
  const std::string folder = make_install("install_c");
  const std::map<std::string, std::string> before = snapshot(folder);
  const Source good = make_source("app_c", {{"video-compare.exe", "NEW EXE"}, {"video-compare-shell.exe", "NEW SHELL"}, {"licenses/new.txt", "ADDED"}});

  // The SHA-256 does not match (a corrupted package).
  Source corrupt = good;
  corrupt.sha = std::string(64, '0');
  UpdateApplyResult result = apply_update(request_for(folder, {{"app", corrupt}}), hooks_for({good}));
  check(!result.ok && !result.changed && result.error.find("SHA-256") != std::string::npos, "a wrong SHA-256 is refused: " + result.error);
  expect_untouched(folder, before, "wrong SHA-256");

  // The package changed after its hash was recorded (same size, other content).
  Source swapped = good;
  std::string text;
  read_file(good.zip, &text);
  text[text.size() / 2] = static_cast<char>(text[text.size() / 2] ^ 0x55);
  write_file(scratch + "\\swapped.zip", text);
  swapped.zip = scratch + "\\swapped.zip";
  result = apply_update(request_for(folder, {{"app", good}}), hooks_for({swapped}));
  check(!result.ok && result.error.find("SHA-256") != std::string::npos, "a flipped byte is refused: " + result.error);
  expect_untouched(folder, before, "flipped byte");

  // The wrong size.
  Source short_size = good;
  short_size.size += 1;
  result = apply_update(request_for(folder, {{"app", short_size}}), hooks_for({good}));
  check(!result.ok && result.error.find("wrong size") != std::string::npos, "a wrong size is refused: " + result.error);
  expect_untouched(folder, before, "wrong size");

  // The download fails.
  result = apply_update(request_for(folder, {{"app", good}}), hooks_for({}));
  check(!result.ok && result.error.find("Download failed") != std::string::npos, "a failed download is reported: " + result.error);
  expect_untouched(folder, before, "failed download");

  // A zip that leaves its folder.
  const Source evil = make_source("evil_c", {{"video-compare.exe", "NEW EXE"}, {"../evil_c.txt", "bad"}});
  result = apply_update(request_for(folder, {{"app", evil}}), hooks_for({evil}));
  check(!result.ok && !exists(scratch + "\\evil_c.txt"), "an unsafe zip is refused and writes nothing outside: " + result.error);
  expect_untouched(folder, before, "unsafe zip");

  // A package without the program.
  const Source no_exe = make_source("noexe_c", {{"README.md", "x"}});
  result = apply_update(request_for(folder, {{"app", no_exe}}), hooks_for({no_exe}));
  check(!result.ok && result.error.find("video-compare.exe") != std::string::npos, "a package without video-compare.exe is refused: " + result.error);
  expect_untouched(folder, before, "no program in the package");

  // An address that is not GitHub's.
  Source other = good;
  other.url = "https://example.com/app.zip";
  result = apply_update(request_for(folder, {{"app", other}}), hooks_for({other}));
  check(!result.ok && result.error.find("not allowed") != std::string::npos, "an address outside GitHub is refused: " + result.error);
  expect_untouched(folder, before, "other address");

  // A folder that is not an installed or portable copy.
  const std::string plain = scratch + "\\plain";
  write_file(plain + "\\video-compare.exe", "OLD");
  const std::map<std::string, std::string> plain_before = snapshot(plain);
  result = apply_update(request_for(plain, {{"app", good}}), hooks_for({good}));
  check(!result.ok && result.error.find("installed.txt") != std::string::npos && snapshot(plain) == plain_before, "a copy without a marker is never updated: " + result.error);

  // A step of the replacement fails: everything done before it is undone.
  for (const size_t stop : {size_t(0), size_t(1), size_t(2)}) {
    UpdateApplyHooks hooks = hooks_for({good});
    hooks.before_replace = [stop](size_t index) { return index != stop; };
    result = apply_update(request_for(folder, {{"app", good}}), hooks);
    check(!result.ok && !result.changed && result.error.find("restored") != std::string::npos, "a failure at file " + std::to_string(stop) + " is undone: " + result.error);
    expect_untouched(folder, before, "failure at file " + std::to_string(stop));
  }

  // The .old of a file that is being replaced cannot be deleted (a program still runs from it): the earlier replacements are undone.
  write_file(folder + "\\video-compare-shell.exe.old", "LOCKED OLD");
  const HANDLE lock = CreateFileW(utf8_to_wide(folder + "\\video-compare-shell.exe.old").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  std::map<std::string, std::string> with_locked = before;
  with_locked["video-compare-shell.exe.old"] = "LOCKED OLD";
  result = apply_update(request_for(folder, {{"app", good}}), hooks_for({good}));
  CloseHandle(lock);
  check(!result.ok && result.error.find("in use") != std::string::npos && result.error.find("restored") != std::string::npos, "an undeletable .old makes the update fail and restore: " + result.error);
  expect_untouched(folder, with_locked, "locked .old");
}

void test_helpers() {
  const std::string folder = scratch + "\\helpers";
  write_file(folder + "\\a.old", "1");
  write_file(folder + "\\b.old", "2");
  write_file(folder + "\\keep.txt", "3");
  write_file(folder + "\\sub\\c.old", "4");
  check(delete_old_files_in(folder) == 0 && !exists(folder + "\\a.old") && !exists(folder + "\\b.old") && exists(folder + "\\keep.txt") && exists(folder + "\\sub\\c.old"), "delete_old_files_in deletes *.old of the folder only");
  check(!delete_staging_folder(folder), "a folder that is not a staging folder is never deleted");
  write_file(folder + "\\update-staging\\x\\y.bin", "z");
  check(delete_staging_folder(folder + "\\update-staging") && !exists(folder + "\\update-staging"), "a staging folder is deleted with its content");
  check(wait_for_process_exit(0x7FFFFFF0, 1000), "waiting for a process that does not exist returns at once");
}

}  // namespace

int main() {
  wchar_t buffer[MAX_PATH + 2];
  const DWORD length = GetTempPathW(MAX_PATH + 1, buffer);
  scratch = wide_to_utf8(std::wstring(buffer, length)) + "vc_update_apply_test_" + std::to_string(GetCurrentProcessId());
  make_directories_utf8(scratch);

  test_sha256();
  test_entry_names();
  test_unzip();
  test_apply_app_only();
  test_apply_two_packages();
  test_apply_failures();
  test_helpers();

  // Clean up the scratch folder (it holds only what this test wrote).
  const std::string staging_like = scratch + "\\update-staging-cleanup";
  (void)staging_like;
  std::map<std::string, std::string> left = snapshot(scratch);
  for (const auto& file : left) {
    DeleteFileW(utf8_to_wide(scratch + "\\" + file.first).c_str());
  }
  // Folders, deepest first.
  std::vector<std::string> folders;
  for (const auto& file : left) {
    size_t slash = file.first.find_last_of('\\');
    while (slash != std::string::npos) {
      folders.push_back(scratch + "\\" + file.first.substr(0, slash));
      slash = file.first.find_last_of('\\', slash - 1);
      if (slash == 0) {
        break;
      }
    }
  }
  std::sort(folders.begin(), folders.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
  for (const std::string& folder : folders) {
    RemoveDirectoryW(utf8_to_wide(folder).c_str());
  }
  RemoveDirectoryW(utf8_to_wide(scratch).c_str());
  check(!exists(scratch), "the scratch folder is removed");

  if (failures > 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_update_apply: all checks passed" << std::endl;
  return 0;
}

#endif
