#include "core/lzo.h"
#include <algorithm>
#include <cstring>
#include <vector>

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

std::string lzo2a_pack(const uint8_t* data, size_t n) {
  std::string out;
  size_t flags = 0;    // the byte that takes the next flag bits...
  uint32_t used = 8;   // ...and how many of them it has
  auto bits = [&](uint32_t v, uint32_t count) {
    for (; count; count--, v >>= 1) {
      if (used == 8) flags = out.size(), used = 0, out.push_back(0);
      out[flags] = (char)(out[flags] | (v & 1) << used++);
    }
  };
  // Earlier places with the same three bytes (by hash), newest first.
  const size_t kNone = SIZE_MAX, kFar = 31 + (255 << 5), kLongest = 2048;
  std::vector<size_t> newest(1 << 13, kNone), older(n, kNone);
  auto hash = [&](size_t i) { return ((data[i] | data[i + 1] << 8 | (uint32_t)data[i + 2] << 16) * 2654435761u) >> 19; };
  for (size_t i = 0; i < n;) {
    size_t len = 0, dist = 0;
    if (i + 2 < n) {
      int tries = 48;
      for (size_t j = newest[hash(i)]; j != kNone && i - j <= kFar && tries--; j = older[j]) {
        size_t l = 0;
        while (i + l < n && l < kLongest && data[j + l] == data[i + l]) l++;
        if (l >= 3 && l > len) len = l, dist = i - j;
      }
    }
    for (size_t d = 1; !len && i + 1 < n && d <= std::min<size_t>(i, 256); d++)
      if (std::memcmp(data + i - d, data + i, 2) == 0) len = 2, dist = d;
    if (len && len <= 5 && dist <= 256) {
      bits(1, 2);
      bits(uint32_t(len - 2), 2);
      out.push_back((char)(dist - 1));
    } else if (len) {
      bits(3, 2);
      out.push_back((char)((len <= 9 ? (len - 2) << 5 : 0) | (dist & 31)));
      out.push_back((char)(dist >> 5));
      if (len > 9) {
        size_t rest = len - 9;
        for (; rest > 255; rest -= 255) out.push_back(0);
        out.push_back((char)rest);
      }
    } else {
      bits(0, 1);
      out.push_back((char)data[i]);
      len = 1;
    }
    for (size_t k = i; k < i + len && k + 2 < n; k++) older[k] = newest[hash(k)], newest[hash(k)] = k;
    i += len;
  }
  bits(3, 2);  // the end: a match at distance 0
  out += std::string("\x20\0", 2);
  return out;
}

}  // namespace acr
