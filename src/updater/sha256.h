#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// SHA-256 (FIPS 180-4), for checking the downloaded update packages against update.json.
class Sha256 {
 public:
  Sha256();
  void update(const void* data, size_t size);
  // The digest as 64 lower-case hexadecimal digits; the object cannot be used after this.
  std::string finish_hex();

 private:
  void block(const unsigned char* bytes);

  uint32_t state_[8];
  unsigned char buffer_[64];
  size_t buffered_{0};
  uint64_t total_{0};
};

std::string sha256_hex(const std::string& data);
// The digest of a file (UTF-8 path); false when it cannot be read.
bool sha256_file_hex(const std::string& path, std::string* hex);
