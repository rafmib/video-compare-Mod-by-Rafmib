#include "http_get.h"
#include "update_url.h"

#ifdef _WIN32
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <winhttp.h>
#include <vector>

namespace {

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

std::wstring widen(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>(size > 0 ? size : 0), L'\0');
  if (size > 0) {
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &result[0], size);
  }
  return result;
}

struct Handle {
  HINTERNET value{nullptr};
  Handle() = default;
  explicit Handle(HINTERNET handle) : value(handle) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() {
    if (value != nullptr) {
      WinHttpCloseHandle(value);
    }
  }
};

std::string last_error_text(const char* what) {
  return std::string(what) + " (Windows error " + std::to_string(GetLastError()) + ")";
}

}  // namespace

bool http_get(const std::string& url, const HttpGetOptions& options, const std::function<bool(const char*, size_t)>& on_data,
              const std::function<void(unsigned long long, unsigned long long)>& on_progress, std::string* error, long* http_status) {
  if (http_status != nullptr) {
    *http_status = 0;
  }
  UpdateUrl parsed;
  if (!parse_update_url(url, &parsed) || !update_url_allowed(parsed, !update_test_url().empty())) {
    *error = "The address is not allowed: " + url;
    return false;
  }

  Handle session(WinHttpOpen(L"video-compare-mod-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (session.value == nullptr) {
    session.value = WinHttpOpen(L"video-compare-mod-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  }
  if (session.value == nullptr) {
    *error = last_error_text("Cannot start the network session");
    return false;
  }
  WinHttpSetTimeouts(session.value, options.timeout_ms, options.timeout_ms, options.timeout_ms, options.timeout_ms);

  Handle connection(WinHttpConnect(session.value, widen(parsed.host).c_str(), static_cast<INTERNET_PORT>(parsed.port), 0));
  if (connection.value == nullptr) {
    *error = last_error_text("Cannot connect");
    return false;
  }
  Handle request(WinHttpOpenRequest(connection.value, L"GET", widen(parsed.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, parsed.secure ? WINHTTP_FLAG_SECURE : 0));
  if (request.value == nullptr) {
    *error = last_error_text("Cannot create the request");
    return false;
  }
  if (!options.accept.empty()) {
    const std::wstring header = L"Accept: " + widen(options.accept);
    WinHttpAddRequestHeaders(request.value, header.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
  }
  if (WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) == FALSE || WinHttpReceiveResponse(request.value, nullptr) == FALSE) {
    *error = last_error_text("The server did not answer");
    return false;
  }

  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX) == FALSE) {
    *error = last_error_text("No HTTP status");
    return false;
  }
  if (http_status != nullptr) {
    *http_status = static_cast<long>(status);
  }
  if (status != 200) {
    *error = "HTTP status " + std::to_string(status);
    return false;
  }

  unsigned long long total = 0;
  DWORD length = 0;
  DWORD length_size = sizeof(length);
  if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &length, &length_size, WINHTTP_NO_HEADER_INDEX) != FALSE) {
    total = length;
  }
  if (options.max_bytes > 0 && total > options.max_bytes) {
    *error = "The answer is too large";
    return false;
  }

  std::vector<char> buffer(64 * 1024);
  unsigned long long received = 0;
  while (true) {
    DWORD available = 0;
    if (WinHttpQueryDataAvailable(request.value, &available) == FALSE) {
      *error = last_error_text("The transfer was interrupted");
      return false;
    }
    if (available == 0) {
      break;
    }
    if (available > buffer.size()) {
      available = static_cast<DWORD>(buffer.size());
    }
    DWORD read = 0;
    if (WinHttpReadData(request.value, buffer.data(), available, &read) == FALSE) {
      *error = last_error_text("The transfer was interrupted");
      return false;
    }
    if (read == 0) {
      break;
    }
    received += read;
    if (options.max_bytes > 0 && received > options.max_bytes) {
      *error = "The answer is too large";
      return false;
    }
    if (!on_data(buffer.data(), read)) {
      *error = "The transfer was stopped";
      return false;
    }
    if (on_progress) {
      on_progress(received, total);
    }
  }
  if (total > 0 && received != total) {
    *error = "The transfer ended early";
    return false;
  }
  return true;
}

#else  // not Windows

bool http_get(const std::string&, const HttpGetOptions&, const std::function<bool(const char*, size_t)>&, const std::function<void(unsigned long long, unsigned long long)>&, std::string* error, long* http_status) {
  if (http_status != nullptr) {
    *http_status = 0;
  }
  *error = "Updates are available on Windows only";
  return false;
}

#endif

bool http_get_string(const std::string& url, const HttpGetOptions& options, std::string* body, std::string* error, long* http_status) {
  HttpGetOptions limited = options;
  if (limited.max_bytes == 0) {
    limited.max_bytes = 4ULL * 1024 * 1024;
  }
  body->clear();
  return http_get(
      url, limited,
      [body](const char* data, size_t size) {
        body->append(data, size);
        return true;
      },
      nullptr, error, http_status);
}
