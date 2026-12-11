#include "rmc/stream.h"

namespace acr::rmc {

uint8_t Reader::u8() { need(1); return p_[off_++]; }
uint16_t Reader::u16() {
  need(2);
  uint16_t v = (uint16_t)(p_[off_] | (p_[off_ + 1] << 8));
  off_ += 2;
  return v;
}
uint32_t Reader::u32() {
  need(4);
  uint32_t v = (uint32_t)p_[off_] | ((uint32_t)p_[off_ + 1] << 8) | ((uint32_t)p_[off_ + 2] << 16) |
               ((uint32_t)p_[off_ + 3] << 24);
  off_ += 4;
  return v;
}
uint64_t Reader::u64() {
  uint64_t lo = u32();
  uint64_t hi = u32();
  return lo | (hi << 32);
}
std::vector<uint8_t> Reader::bytes(size_t n) {
  need(n);
  std::vector<uint8_t> v(p_ + off_, p_ + off_ + n);
  off_ += n;
  return v;
}
std::string Reader::string() {
  uint16_t n = u16();
  need(n);
  std::string s(reinterpret_cast<const char*>(p_ + off_), n);
  off_ += n;
  while (!s.empty() && s.back() == '\0') s.pop_back();
  return s;
}
std::vector<uint8_t> Reader::buffer() { return bytes(u32()); }
std::vector<uint8_t> Reader::qbuffer() { return bytes(u16()); }
std::vector<std::string> Reader::string_list() {
  uint32_t n = u32();
  if (n > 4096) throw ParseError("list too long");
  std::vector<std::string> v;
  for (uint32_t i = 0; i < n; i++) v.push_back(string());
  return v;
}
std::vector<uint32_t> Reader::u32_list() {
  uint32_t n = u32();
  if (n > 65536) throw ParseError("list too long");
  std::vector<uint32_t> v;
  for (uint32_t i = 0; i < n; i++) v.push_back(u32());
  return v;
}
std::pair<std::string, std::vector<uint8_t>> Reader::any_data() {
  std::string name = string();
  u32();  // length + 4
  return {name, buffer()};
}

Writer& Writer::u16(uint16_t v) { b_.push_back((uint8_t)v); b_.push_back((uint8_t)(v >> 8)); return *this; }
Writer& Writer::u32(uint32_t v) {
  for (int i = 0; i < 4; i++) b_.push_back((uint8_t)(v >> (8 * i)));
  return *this;
}
Writer& Writer::u64(uint64_t v) { u32((uint32_t)v); return u32((uint32_t)(v >> 32)); }
Writer& Writer::string(const std::string& s) {
  u16((uint16_t)(s.size() + 1));
  b_.insert(b_.end(), s.begin(), s.end());
  b_.push_back(0);
  return *this;
}
Writer& Writer::buffer(const std::vector<uint8_t>& v) { u32((uint32_t)v.size()); return bytes(v); }
Writer& Writer::string_list(const std::vector<std::string>& v) {
  u32((uint32_t)v.size());
  for (auto& s : v) string(s);
  return *this;
}
Writer& Writer::u32_list(const std::vector<uint32_t>& v) {
  u32((uint32_t)v.size());
  for (auto x : v) u32(x);
  return *this;
}

}  // namespace acr::rmc
