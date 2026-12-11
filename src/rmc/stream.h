#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace acr::rmc {

struct ParseError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Little-endian reader for Quazal-serialised data.
class Reader {
 public:
  Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
  explicit Reader(const std::vector<uint8_t>& v) : p_(v.data()), n_(v.size()) {}
  uint8_t u8();
  uint16_t u16();
  uint32_t u32();
  uint64_t u64();
  bool boolean() { return u8() != 0; }
  std::string string();                    // u16 length (incl. NUL) + bytes
  std::vector<uint8_t> buffer();           // u32 length + bytes
  std::vector<uint8_t> qbuffer();          // u16 length + bytes
  std::vector<uint8_t> bytes(size_t n);
  std::vector<std::string> string_list();
  std::vector<uint32_t> u32_list();
  // AnyDataHolder: class name, u32 len+4, u32 len, data.
  std::pair<std::string, std::vector<uint8_t>> any_data();
  size_t remaining() const { return n_ - off_; }
  size_t offset() const { return off_; }
  std::vector<uint8_t> rest() { return bytes(remaining()); }
 private:
  void need(size_t k) const {
    if (n_ - off_ < k) throw ParseError("short read");
  }
  const uint8_t* p_;
  size_t n_;
  size_t off_ = 0;
};

class Writer {
 public:
  Writer& u8(uint8_t v) { b_.push_back(v); return *this; }
  Writer& u16(uint16_t v);
  Writer& u32(uint32_t v);
  Writer& u64(uint64_t v);
  Writer& boolean(bool v) { return u8(v ? 1 : 0); }
  Writer& string(const std::string& s);
  Writer& buffer(const std::vector<uint8_t>& v);
  Writer& bytes(const std::vector<uint8_t>& v) { b_.insert(b_.end(), v.begin(), v.end()); return *this; }
  Writer& bytes(const uint8_t* p, size_t n) { b_.insert(b_.end(), p, p + n); return *this; }
  Writer& string_list(const std::vector<std::string>& v);
  Writer& u32_list(const std::vector<uint32_t>& v);
  std::vector<uint8_t>& data() { return b_; }
  std::vector<uint8_t> take() { return std::move(b_); }
  size_t size() const { return b_.size(); }
 private:
  std::vector<uint8_t> b_;
};

}  // namespace acr::rmc
