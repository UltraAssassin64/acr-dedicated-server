#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace acr::crypto {
using Md5Digest = std::array<uint8_t, 16>;

class Md5 {
 public:
  Md5();
  void update(const uint8_t* data, size_t len);
  Md5Digest finish();
 private:
  void transform(const uint8_t block[64]);
  uint32_t s_[4];
  uint64_t bits_ = 0;
  uint8_t buf_[64];
  size_t buflen_ = 0;
};

Md5Digest md5(const uint8_t* data, size_t len);
inline Md5Digest md5(const std::vector<uint8_t>& v) { return md5(v.data(), v.size()); }
Md5Digest hmac_md5(const uint8_t* key, size_t keylen, const uint8_t* data, size_t len);
}  // namespace acr::crypto
