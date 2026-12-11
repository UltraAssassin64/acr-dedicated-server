#include "crypto/rc4.h"

namespace acr::crypto {
void rc4(const uint8_t* key, size_t keylen, uint8_t* data, size_t len) {
  uint8_t S[256];
  for (int i = 0; i < 256; i++) S[i] = (uint8_t)i;
  uint8_t j = 0;
  for (int i = 0; i < 256; i++) {
    j = (uint8_t)(j + S[i] + key[i % keylen]);
    uint8_t t = S[i]; S[i] = S[j]; S[j] = t;
  }
  uint8_t i = 0;
  j = 0;
  for (size_t n = 0; n < len; n++) {
    i++;
    j = (uint8_t)(j + S[i]);
    uint8_t t = S[i]; S[i] = S[j]; S[j] = t;
    data[n] ^= S[(uint8_t)(S[i] + S[j])];
  }
}
}  // namespace acr::crypto
