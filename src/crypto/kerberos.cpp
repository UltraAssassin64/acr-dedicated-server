#include "crypto/kerberos.h"
#include "crypto/md5.h"
#include "crypto/rc4.h"
#include <cstring>

namespace acr::crypto {

std::array<uint8_t, 16> derive_user_key(const std::string& password, uint32_t pid) {
  uint32_t rounds = 65000 + pid % 1024;
  auto k = md5((const uint8_t*)password.data(), password.size());
  for (uint32_t i = 1; i < rounds; i++) k = md5(k.data(), k.size());
  return k;
}

std::vector<uint8_t> kerberos_encrypt(const uint8_t* key, size_t keylen, const std::vector<uint8_t>& plain) {
  std::vector<uint8_t> out = plain;
  rc4(key, keylen, out.data(), out.size());
  auto mac = hmac_md5(key, keylen, out.data(), out.size());
  out.insert(out.end(), mac.begin(), mac.end());
  return out;
}

std::optional<std::vector<uint8_t>> kerberos_decrypt(const uint8_t* key, size_t keylen,
                                                     const std::vector<uint8_t>& data) {
  if (data.size() < 16) return std::nullopt;
  size_t n = data.size() - 16;
  auto mac = hmac_md5(key, keylen, data.data(), n);
  if (memcmp(mac.data(), data.data() + n, 16) != 0) return std::nullopt;
  std::vector<uint8_t> out(data.begin(), data.begin() + n);
  rc4(key, keylen, out.data(), out.size());
  return out;
}
}  // namespace acr::crypto
