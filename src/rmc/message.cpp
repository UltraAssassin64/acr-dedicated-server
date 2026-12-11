#include "rmc/message.h"
#include "rmc/stream.h"

namespace acr::rmc {

std::optional<Message> parse(const std::vector<uint8_t>& raw) {
  try {
    Reader r(raw);
    uint32_t size = r.u32();
    if (size != r.remaining()) return std::nullopt;
    Message m;
    uint8_t p = r.u8();
    m.is_request = (p & 0x80) != 0;
    m.proto = p & 0x7f;
    if (m.proto == 0x7f) m.proto = r.u16();
    if (m.is_request) {
      m.call_id = r.u32();
      m.method = r.u32();
    } else {
      m.success = r.u8() != 0;
      if (m.success) {
        m.call_id = r.u32();
        m.method = r.u32() & ~0x8000u;
      } else {
        m.error = r.u32();
        m.call_id = r.u32();
      }
    }
    m.body = r.rest();
    return m;
  } catch (const ParseError&) {
    return std::nullopt;
  }
}

static void put_proto(Writer& w, uint16_t proto, bool request) {
  if (proto < 0x7f) {
    w.u8((uint8_t)(proto | (request ? 0x80 : 0)));
  } else {
    w.u8((uint8_t)(0x7f | (request ? 0x80 : 0)));
    w.u16(proto);
  }
}

static std::vector<uint8_t> frame(Writer& inner) {
  Writer w;
  w.u32((uint32_t)inner.size());
  w.bytes(inner.data());
  return w.take();
}

std::vector<uint8_t> build_request(uint16_t proto, uint32_t call_id, uint32_t method, const std::vector<uint8_t>& params) {
  Writer w;
  put_proto(w, proto, true);
  w.u32(call_id).u32(method).bytes(params);
  return frame(w);
}

std::vector<uint8_t> build_response(uint16_t proto, uint32_t call_id, uint32_t method, const std::vector<uint8_t>& data) {
  Writer w;
  put_proto(w, proto, false);
  w.u8(1).u32(call_id).u32(method | 0x8000).bytes(data);
  return frame(w);
}

std::vector<uint8_t> build_error(uint16_t proto, uint32_t call_id, uint32_t error) {
  Writer w;
  put_proto(w, proto, false);
  w.u8(0).u32(error).u32(call_id);
  return frame(w);
}

}  // namespace acr::rmc
