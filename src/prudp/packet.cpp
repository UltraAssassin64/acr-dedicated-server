#include "prudp/packet.h"
#include "crypto/rc4.h"
#include <zlib.h>
#include <cstring>

namespace acr::prudp {

static const uint8_t kRc4Key[] = {'C', 'D', '&', 'M', 'L'};

uint8_t checksum(const std::string& key, const uint8_t* data, size_t len) {
  uint32_t keysum = 0;
  for (unsigned char c : key) keysum += c;
  size_t words = len / 4;
  uint32_t s = 0;
  for (size_t i = 0; i < words; i++) {
    const uint8_t* p = data + i * 4;
    s += (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  }
  uint32_t r = keysum;
  for (size_t i = words * 4; i < len; i++) r += data[i];
  r += (s & 0xff) + ((s >> 8) & 0xff) + ((s >> 16) & 0xff) + ((s >> 24) & 0xff);
  return (uint8_t)r;
}

std::vector<uint8_t> Packet::encode(const std::string& key) const {
  std::vector<uint8_t> o;
  o.reserve(payload.size() + 20);
  o.push_back(src);
  o.push_back(dst);
  o.push_back((uint8_t)(type | (flags << 3)));
  o.push_back(session);
  for (int i = 0; i < 4; i++) o.push_back((uint8_t)(signature >> (8 * i)));
  o.push_back((uint8_t)seq);
  o.push_back((uint8_t)(seq >> 8));
  if (type == SYN || type == CONNECT)
    for (int i = 0; i < 4; i++) o.push_back((uint8_t)(conn_signature >> (8 * i)));
  if (type == DATA) o.push_back(fragment);
  if (flags & F_HAS_SIZE) {
    o.push_back((uint8_t)payload.size());
    o.push_back((uint8_t)(payload.size() >> 8));
  }
  o.insert(o.end(), payload.begin(), payload.end());
  o.push_back(checksum(key, o.data(), o.size()));
  return o;
}

std::optional<Packet> Packet::decode(const uint8_t* d, size_t len, const std::string& key, bool* ok) {
  if (len < 11) return std::nullopt;
  Packet p;
  p.src = d[0];
  p.dst = d[1];
  p.type = d[2] & 7;
  p.flags = d[2] >> 3;
  p.session = d[3];
  p.signature = (uint32_t)d[4] | ((uint32_t)d[5] << 8) | ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 24);
  p.seq = (uint16_t)(d[8] | (d[9] << 8));
  size_t q = 10;
  if (p.type == SYN || p.type == CONNECT) {
    if (len < q + 5) return std::nullopt;
    p.conn_signature = (uint32_t)d[q] | ((uint32_t)d[q + 1] << 8) | ((uint32_t)d[q + 2] << 16) | ((uint32_t)d[q + 3] << 24);
    q += 4;
  }
  if (p.type == DATA) {
    if (len < q + 2) return std::nullopt;
    p.fragment = d[q++];
  }
  size_t end = len - 1;
  if (p.flags & F_HAS_SIZE) {
    if (len < q + 3) return std::nullopt;
    size_t sz = d[q] | (d[q + 1] << 8);
    q += 2;
    if (q + sz > end) return std::nullopt;
    end = q + sz;
  }
  if (q > end) return std::nullopt;
  p.payload.assign(d + q, d + end);
  if (ok) *ok = checksum(key, d, len - 1) == d[len - 1];
  return p;
}

const char* Packet::type_name() const {
  static const char* n[] = {"SYN", "CONNECT", "DATA", "DISCONNECT", "PING", "USER", "?", "?"};
  return n[type & 7];
}

std::vector<uint8_t> encode_payload(const std::vector<uint8_t>& plain, bool compress) {
  std::vector<uint8_t> out;
  if (compress && !plain.empty()) {
    uLongf cap = compressBound((uLong)plain.size());
    std::vector<uint8_t> z(cap);
    if (compress2(z.data(), &cap, plain.data(), (uLong)plain.size(), Z_BEST_COMPRESSION) == Z_OK && cap < plain.size()) {
      z.resize(cap);
      uint8_t ratio = (uint8_t)(plain.size() / cap + 1);
      out.push_back(ratio);
      out.insert(out.end(), z.begin(), z.end());
    }
  }
  if (out.empty()) {
    out.push_back(0);
    out.insert(out.end(), plain.begin(), plain.end());
  }
  crypto::rc4(kRc4Key, sizeof kRc4Key, out.data(), out.size());
  return out;
}

std::optional<std::vector<uint8_t>> decode_payload(const std::vector<uint8_t>& wire) {
  if (wire.empty()) return std::vector<uint8_t>{};
  std::vector<uint8_t> b = wire;
  crypto::rc4(kRc4Key, sizeof kRc4Key, b.data(), b.size());
  if (b[0] == 0) return std::vector<uint8_t>(b.begin() + 1, b.end());
  // zlib stream; the ratio byte only hints at the output size.
  std::vector<uint8_t> out;
  z_stream zs{};
  if (inflateInit(&zs) != Z_OK) return std::nullopt;
  zs.next_in = b.data() + 1;
  zs.avail_in = (uInt)(b.size() - 1);
  uint8_t tmp[16384];
  int rc;
  do {
    zs.next_out = tmp;
    zs.avail_out = sizeof tmp;
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) { inflateEnd(&zs); return std::nullopt; }
    out.insert(out.end(), tmp, tmp + (sizeof tmp - zs.avail_out));
  } while (rc != Z_STREAM_END);
  inflateEnd(&zs);
  return out;
}

}  // namespace acr::prudp
