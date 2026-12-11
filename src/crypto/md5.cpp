// Compact RFC 1321 MD5 + RFC 2104 HMAC. Kept dependency-free for embedded/console builds.
#include "crypto/md5.h"
#include <cstring>

namespace acr::crypto {

static inline uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

static const uint32_t K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                          5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                          4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                          6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

Md5::Md5() : s_{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476} {}

void Md5::transform(const uint8_t b[64]) {
  uint32_t w[16];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)b[i * 4] | ((uint32_t)b[i * 4 + 1] << 8) | ((uint32_t)b[i * 4 + 2] << 16) |
           ((uint32_t)b[i * 4 + 3] << 24);
  uint32_t a = s_[0], bb = s_[1], c = s_[2], d = s_[3];
  for (int i = 0; i < 64; i++) {
    uint32_t f;
    int g;
    if (i < 16) { f = (bb & c) | (~bb & d); g = i; }
    else if (i < 32) { f = (d & bb) | (~d & c); g = (5 * i + 1) % 16; }
    else if (i < 48) { f = bb ^ c ^ d; g = (3 * i + 5) % 16; }
    else { f = c ^ (bb | ~d); g = (7 * i) % 16; }
    uint32_t t = d;
    d = c;
    c = bb;
    bb = bb + rol(a + f + K[i] + w[g], R[i]);
    a = t;
  }
  s_[0] += a; s_[1] += bb; s_[2] += c; s_[3] += d;
}

void Md5::update(const uint8_t* data, size_t len) {
  bits_ += (uint64_t)len * 8;
  while (len) {
    size_t n = 64 - buflen_;
    if (n > len) n = len;
    memcpy(buf_ + buflen_, data, n);
    buflen_ += n; data += n; len -= n;
    if (buflen_ == 64) { transform(buf_); buflen_ = 0; }
  }
}

Md5Digest Md5::finish() {
  uint64_t bits = bits_;
  uint8_t pad = 0x80;
  update(&pad, 1);
  uint8_t z = 0;
  while (buflen_ != 56) update(&z, 1);
  uint8_t lb[8];
  for (int i = 0; i < 8; i++) lb[i] = (uint8_t)(bits >> (8 * i));
  update(lb, 8);
  Md5Digest out;
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 4; j++) out[i * 4 + j] = (uint8_t)(s_[i] >> (8 * j));
  return out;
}

Md5Digest md5(const uint8_t* data, size_t len) {
  Md5 m;
  m.update(data, len);
  return m.finish();
}

Md5Digest hmac_md5(const uint8_t* key, size_t keylen, const uint8_t* data, size_t len) {
  uint8_t k[64] = {0};
  if (keylen > 64) {
    auto d = md5(key, keylen);
    memcpy(k, d.data(), 16);
  } else {
    memcpy(k, key, keylen);
  }
  uint8_t ipad[64], opad[64];
  for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
  Md5 in;
  in.update(ipad, 64);
  in.update(data, len);
  auto ih = in.finish();
  Md5 out;
  out.update(opad, 64);
  out.update(ih.data(), 16);
  return out.finish();
}
}  // namespace acr::crypto
