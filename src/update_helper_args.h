#pragma once
#include <string>
#include <vector>

// The command line of video-compare-update.exe, written by the update check in video-compare.exe and read by the helper. Header only (no
// Windows API), so both programs and the unit test share it. Nothing but the helper's own arguments is trusted from it: the helper checks
// every address with update_url.h and every download against the SHA-256 given here.
//
//   video-compare-update.exe --folder <installation folder> --version <new version> --wait-pid <pid of the running program>
//       --app <url> <size> <sha256> [--ffmpeg <url> <size> <sha256>] [--] [the arguments the program was started with]
struct UpdatePackageRequest {
  std::string kind;    // "app" or "ffmpeg"
  std::string url;
  unsigned long long size{0};
  std::string sha256;  // 64 lower-case hexadecimal digits
};

struct UpdateHelperRequest {
  std::string folder;
  std::string version;
  unsigned long wait_pid{0};
  std::vector<UpdatePackageRequest> packages;
  std::vector<std::string> restart_arguments;  // the arguments of the running program, for the restart
};

inline std::vector<std::string> build_update_helper_arguments(const UpdateHelperRequest& request) {
  std::vector<std::string> args = {"--folder", request.folder, "--version", request.version, "--wait-pid", std::to_string(request.wait_pid)};
  for (const UpdatePackageRequest& package : request.packages) {
    args.push_back("--" + package.kind);
    args.push_back(package.url);
    args.push_back(std::to_string(package.size));
    args.push_back(package.sha256);
  }
  args.push_back("--");
  args.insert(args.end(), request.restart_arguments.begin(), request.restart_arguments.end());
  return args;
}

// args: the arguments after the program name. False with *error set for a missing or unknown option, or when there is no app package.
inline bool parse_update_helper_arguments(const std::vector<std::string>& args, UpdateHelperRequest* out, std::string* error) {
  UpdateHelperRequest request;
  size_t i = 0;
  const auto need = [&](size_t count, const char* option) {
    if (i + count >= args.size()) {
      *error = std::string("Missing value after ") + option;
      return false;
    }
    return true;
  };
  while (i < args.size()) {
    const std::string& option = args[i];
    if (option == "--") {
      request.restart_arguments.assign(args.begin() + static_cast<long>(i) + 1, args.end());
      break;
    }
    if (option == "--folder" || option == "--version" || option == "--wait-pid") {
      if (!need(1, option.c_str())) {
        return false;
      }
      const std::string& value = args[i + 1];
      if (option == "--folder") {
        request.folder = value;
      } else if (option == "--version") {
        request.version = value;
      } else {
        unsigned long pid = 0;
        for (const char ch : value) {
          if (ch < '0' || ch > '9' || value.size() > 10) {
            *error = "--wait-pid is not a number";
            return false;
          }
          pid = pid * 10 + static_cast<unsigned long>(ch - '0');
        }
        request.wait_pid = pid;
      }
      i += 2;
      continue;
    }
    if (option == "--app" || option == "--ffmpeg") {
      if (!need(3, option.c_str())) {
        return false;
      }
      UpdatePackageRequest package;
      package.kind = option.substr(2);
      package.url = args[i + 1];
      const std::string& size = args[i + 2];
      for (const char ch : size) {
        if (ch < '0' || ch > '9' || size.size() > 12) {
          *error = "The size of a package is not a number";
          return false;
        }
        package.size = package.size * 10 + static_cast<unsigned long long>(ch - '0');
      }
      package.sha256 = args[i + 3];
      request.packages.push_back(package);
      i += 4;
      continue;
    }
    *error = "Unknown option " + option;
    return false;
  }
  if (request.folder.empty() || request.version.empty()) {
    *error = "--folder and --version are required";
    return false;
  }
  bool has_app = false;
  for (const UpdatePackageRequest& package : request.packages) {
    has_app = has_app || package.kind == "app";
  }
  if (!has_app) {
    *error = "There is no --app package";
    return false;
  }
  *out = request;
  return true;
}
