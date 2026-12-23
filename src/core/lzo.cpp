#include "core/lzo.h"

namespace acr {

bool lzo2a(const uint8_t* src, size_t n, size_t out_len, std::string& out) {
  size_t ip = 0, start = out.size();
  uint32_t b = 0, k = 0;
  bool ok = true;
  auto byte = [&]() -> uint32_t {
    if (ip >= n) { ok = false; return 0; }
    return src[ip++];
  };
  auto bits = [&](uint32_t c) {
    while (k < c) { b |= byte() << k; k += 8; }
    uint32_t v = b & ((1u << c) - 1);
    b >>= c;
    k -= c;
    return v;
  };
  while (ok) {
    if (!bits(1)) {
      out.push_back((char)byte());
      if (out.size() - start > out_len) return false;
      continue;
    }
    size_t len, dist;
    if (!bits(1)) {
      len = 2 + bits(2);
      dist = 1 + byte();
    } else {
      uint32_t t = byte();
      dist = (t & 31) | byte() << 5;
      len = t >> 5;
      if (len == 0) {
        len = 9;
        uint32_t x;
        while ((x = byte()) == 0 && ok) len += 255;
        len += x;
      } else {
        if (dist == 0) break;  // end marker
        len += 2;
      }
    }
    size_t have = out.size() - start;
    if (!ok || dist == 0 || dist > have || have + len > out_len) return false;
    for (size_t i = 0; i < len; i++) out.push_back(out[out.size() - dist]);
  }
  return ok && out.size() - start == out_len;
}

}  // namespace acr
