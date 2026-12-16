#include "zip_extract.h"
#include <cstdio>
#include <cstring>
#include "../utf8_win.h"
#include "miniz.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {

FILE* open_file(const std::string& path, const char* mode) {
#ifdef _WIN32
  return _wfopen(utf8_to_wide(path).c_str(), utf8_to_wide(mode).c_str());
#else
  return std::fopen(path.c_str(), mode);
#endif
}

bool is_directory(const std::string& path) {
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesW(utf8_to_wide(path).c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
  struct stat info;
  return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

void make_one_directory(const std::string& path) {
#ifdef _WIN32
  CreateDirectoryW(utf8_to_wide(path).c_str(), nullptr);
#else
  mkdir(path.c_str(), 0777);
#endif
}

size_t write_to_file(void* opaque, mz_uint64, const void* data, size_t size) {
  return std::fwrite(data, 1, size, static_cast<FILE*>(opaque));
}

}  // namespace

bool make_directories_utf8(const std::string& folder) {
  if (folder.empty()) {
    return false;
  }
  for (size_t i = 1; i < folder.size(); ++i) {
    if ((folder[i] == '/' || folder[i] == '\\') && folder[i - 1] != ':') {
      make_one_directory(folder.substr(0, i));
    }
  }
  make_one_directory(folder);
  return is_directory(folder);
}

bool is_safe_zip_entry_name(const std::string& name) {
  if (name.empty() || name.size() > 240) {
    return false;
  }
  if (name[0] == '/' || name[0] == '\\') {
    return false;
  }
  size_t start = 0;
  while (start <= name.size()) {
    size_t end = name.find_first_of("/\\", start);
    if (end == std::string::npos) {
      end = name.size();
    }
    const std::string part = name.substr(start, end - start);
    if (end == name.size() && part.empty() && start > 0) {
      break;  // a trailing separator (a directory entry)
    }
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    start = end + 1;
  }
  for (const char ch : name) {
    if (static_cast<unsigned char>(ch) < 32 || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
      return false;
    }
  }
  return true;
}

bool unzip_to_folder(const std::string& zip_path, const std::string& dest_root, std::vector<std::string>* files, std::string* error) {
  files->clear();
  FILE* archive = open_file(zip_path, "rb");
  if (archive == nullptr) {
    *error = "Cannot open " + zip_path;
    return false;
  }
  mz_zip_archive zip;
  std::memset(&zip, 0, sizeof(zip));
  if (!mz_zip_reader_init_cfile(&zip, archive, 0, 0)) {
    *error = std::string("Not a valid zip file: ") + mz_zip_get_error_string(mz_zip_get_last_error(&zip));
    std::fclose(archive);
    return false;
  }
  bool ok = true;
  const mz_uint count = mz_zip_reader_get_num_files(&zip);
  if (!make_directories_utf8(dest_root)) {
    *error = "Cannot create " + dest_root;
    ok = false;
  }
  for (mz_uint i = 0; ok && i < count; ++i) {
    mz_zip_archive_file_stat stat;
    if (!mz_zip_reader_file_stat(&zip, i, &stat)) {
      *error = "Cannot read the list of files of the zip";
      ok = false;
      break;
    }
    const std::string name = stat.m_filename;
    if (!is_safe_zip_entry_name(name)) {
      *error = "The zip holds an unsafe file name: " + name;
      ok = false;
      break;
    }
    std::string relative = name;
    for (char& ch : relative) {
      if (ch == '\\') {
        ch = '/';
      }
    }
    if (mz_zip_reader_is_file_a_directory(&zip, i)) {
      make_directories_utf8(dest_root + "/" + relative);
      continue;
    }
    if (!stat.m_is_supported || stat.m_is_encrypted) {
      *error = "The zip holds a file that cannot be unpacked: " + name;
      ok = false;
      break;
    }
    if (stat.m_uncomp_size > (1ULL << 30)) {
      *error = "The zip holds a file that is too large: " + name;
      ok = false;
      break;
    }
    const size_t slash = relative.find_last_of('/');
    if (slash != std::string::npos && !make_directories_utf8(dest_root + "/" + relative.substr(0, slash))) {
      *error = "Cannot create the folder of " + name;
      ok = false;
      break;
    }
    FILE* out = open_file(dest_root + "/" + relative, "wb");
    if (out == nullptr) {
      *error = "Cannot write " + name;
      ok = false;
      break;
    }
    const bool extracted = mz_zip_reader_extract_to_callback(&zip, i, write_to_file, out, 0) != 0;
    const bool closed = std::fclose(out) == 0;
    if (!extracted || !closed) {
      *error = "Cannot unpack " + name + (extracted ? " (the disk may be full)" : " (damaged data)");
      ok = false;
      break;
    }
    files->push_back(relative);
  }
  mz_zip_reader_end(&zip);
  std::fclose(archive);
  return ok;
}
