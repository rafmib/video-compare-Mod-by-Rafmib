#pragma once
#include <string>
#include <vector>

// Unpacking of the downloaded update packages with miniz (third_party/miniz.c, MIT). No other program is run.

// True for the name of a zip entry that may be unpacked: a relative path of plain components, with "/" or "\" separators, with no "..",
// no empty or "." component, no drive letter or colon, no leading separator, no control character, at most 240 characters.
bool is_safe_zip_entry_name(const std::string& name);

// Unpacks every file of the zip below dest_root (UTF-8 path, created when needed). An entry with an unsafe name, an encrypted or
// unsupported entry, a file larger than 1 GiB, or a failed CRC check stops the unpacking with an error. files receives the relative paths
// of the files written, with "/" separators. Directory entries only create the directory.
bool unzip_to_folder(const std::string& zip_path, const std::string& dest_root, std::vector<std::string>* files, std::string* error);

// Creates the folder and its parents (UTF-8 path). True when it exists afterwards.
bool make_directories_utf8(const std::string& folder);
