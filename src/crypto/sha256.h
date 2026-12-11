#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace acr::crypto {
using Sha256Digest = std::array<uint8_t, 32>;

// Plain SHA-256 (FIPS 180-4). Shared by the server (client file manifest) and the Windows launcher.
class Sha256 {
 public:
  Sha256();
  void update(const uint8_t* data, size_t len);
  Sha256Digest finish();
 private:
  void transform(const uint8_t block[64]);
  uint32_t s_[8];
  uint64_t bits_ = 0;
  uint8_t buf_[64];
  size_t buflen_ = 0;
};

Sha256Digest sha256(const uint8_t* data, size_t len);
std::string to_hex(const uint8_t* data, size_t len);
inline std::string sha256_hex(const uint8_t* data, size_t len) {
  auto d = sha256(data, len);
  return to_hex(d.data(), d.size());
}
}  // namespace acr::crypto
