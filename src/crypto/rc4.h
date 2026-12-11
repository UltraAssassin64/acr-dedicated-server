#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

namespace acr::crypto {
// RC4 with a fresh key schedule per call (Quazal re-keys for every packet).
void rc4(const uint8_t* key, size_t keylen, uint8_t* data, size_t len);
inline std::vector<uint8_t> rc4(const std::vector<uint8_t>& key, std::vector<uint8_t> data) {
  rc4(key.data(), key.size(), data.data(), data.size());
  return data;
}
}  // namespace acr::crypto
