#pragma once
#include <functional>
#include <string>

// A plain HTTPS GET (WinHTTP, Windows only) for the updater: the update check reads two small JSON documents with it and the update
// helper downloads the packages. Only the addresses of update_url.h are accepted. Redirects are followed (https to https).
struct HttpGetOptions {
  std::string accept;                          // Accept header; empty: none
  int timeout_ms{15000};                       // connect, send and each receive
  unsigned long long max_bytes{0};             // stop with an error when the body is longer; 0: no limit
};

// on_data gets each chunk of the body in order and returns false to abort. on_progress (may be empty) gets the bytes received so far and
// the length announced by the server (0 when unknown). Returns true when the status is 200 and the whole body was delivered; otherwise
// false with *error set, and *http_status (when given) holds the status, 0 when there was none.
bool http_get(const std::string& url, const HttpGetOptions& options, const std::function<bool(const char* data, size_t size)>& on_data,
              const std::function<void(unsigned long long received, unsigned long long total)>& on_progress, std::string* error, long* http_status = nullptr);

// The whole body in memory (for small documents; max_bytes of the options applies, 4 MiB when it is 0).
bool http_get_string(const std::string& url, const HttpGetOptions& options, std::string* body, std::string* error, long* http_status = nullptr);
