#pragma once
#include <cstdlib>
#include <string>

// The addresses the updater may talk to. Header only, shared by the update check (video-compare.exe) and the update helper
// (video-compare-update.exe).
//
// Allowed: https to github.com, githubusercontent.com and their subdomains (the GitHub API, the release assets and the hosts the assets
// are redirected to). For tests only, when the environment variable VIDEO_COMPARE_UPDATE_URL is set (it holds the address that replaces the
// GitHub API request), plain http to the loopback address 127.0.0.1 is allowed too, so a local server can stand in for GitHub.
// Nothing else is ever contacted.

constexpr const char* UPDATE_TEST_URL_VARIABLE = "VIDEO_COMPARE_UPDATE_URL";

struct UpdateUrl {
  bool secure{true};
  std::string host;
  unsigned port{443};
  std::string path;  // starts with '/', includes the query
};

inline bool update_host_is(const std::string& host, const std::string& domain) {
  if (host == domain) {
    return true;
  }
  return host.size() > domain.size() + 1 && host.compare(host.size() - domain.size(), domain.size(), domain) == 0 && host[host.size() - domain.size() - 1] == '.';
}

// Splits "https://host[:port]/path" (or http://). False for anything else: other schemes, a user name, spaces, an empty host.
inline bool parse_update_url(const std::string& url, UpdateUrl* out) {
  UpdateUrl result;
  size_t pos = 0;
  if (url.compare(0, 8, "https://") == 0) {
    result.secure = true;
    result.port = 443;
    pos = 8;
  } else if (url.compare(0, 7, "http://") == 0) {
    result.secure = false;
    result.port = 80;
    pos = 7;
  } else {
    return false;
  }
  for (const char ch : url) {
    if (static_cast<unsigned char>(ch) <= 32 || static_cast<unsigned char>(ch) >= 127 || ch == '\\') {
      return false;
    }
  }
  const size_t authority_end = url.find_first_of("/?#", pos);
  const std::string authority = url.substr(pos, authority_end == std::string::npos ? std::string::npos : authority_end - pos);
  if (authority.empty() || authority.find('@') != std::string::npos) {
    return false;
  }
  const size_t colon = authority.find(':');
  result.host = authority.substr(0, colon);
  if (colon != std::string::npos) {
    const std::string port_text = authority.substr(colon + 1);
    if (port_text.empty() || port_text.size() > 5) {
      return false;
    }
    unsigned long port = 0;
    for (const char ch : port_text) {
      if (ch < '0' || ch > '9') {
        return false;
      }
      port = port * 10 + static_cast<unsigned long>(ch - '0');
    }
    if (port == 0 || port > 65535) {
      return false;
    }
    result.port = static_cast<unsigned>(port);
  }
  if (result.host.empty()) {
    return false;
  }
  for (const char ch : result.host) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
    if (!ok) {
      return false;
    }
  }
  for (char& ch : result.host) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  if (authority_end == std::string::npos) {
    result.path = "/";
  } else {
    const size_t fragment = url.find('#', authority_end);
    result.path = url.substr(authority_end, fragment == std::string::npos ? std::string::npos : fragment - authority_end);
    if (result.path.empty() || result.path[0] != '/') {
      result.path = "/" + result.path;
    }
  }
  *out = result;
  return true;
}

// loopback_allowed: the test variable is set.
inline bool update_url_allowed(const UpdateUrl& url, const bool loopback_allowed) {
  if (url.secure) {
    return update_host_is(url.host, "github.com") || update_host_is(url.host, "githubusercontent.com");
  }
  return loopback_allowed && url.host == "127.0.0.1";
}

inline bool update_url_text_allowed(const std::string& text, const bool loopback_allowed) {
  UpdateUrl url;
  return parse_update_url(text, &url) && update_url_allowed(url, loopback_allowed);
}

// The test variable: its value, or "" when it is not set.
inline std::string update_test_url() {
  const char* value = std::getenv(UPDATE_TEST_URL_VARIABLE);
  return value != nullptr ? std::string(value) : std::string();
}
