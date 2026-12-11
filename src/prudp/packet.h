#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace acr::prudp {

// Quazal PRUDP "v0" as used by the PC/X360 Rendez-Vous SDK (verified against captures).
// Layout: src vport, dst vport, type|flags<<3, session, signature(4), seq(u16 LE),
//         [conn signature(4) for SYN/CONNECT], [fragment id for DATA], [u16 size if HAS_SIZE],
//         payload, checksum(1).
enum Type : uint8_t { SYN = 0, CONNECT = 1, DATA = 2, DISCONNECT = 3, PING = 4, USER = 5 };
enum Flags : uint8_t { F_ACK = 1, F_RELIABLE = 2, F_NEED_ACK = 4, F_HAS_SIZE = 8 };

struct Packet {
  uint8_t src = 0, dst = 0;
  uint8_t type = 0, flags = 0;
  uint8_t session = 0;
  uint32_t signature = 0;
  uint16_t seq = 0;
  uint32_t conn_signature = 0;
  uint8_t fragment = 0;
  std::vector<uint8_t> payload;  // still encrypted on the wire

  std::vector<uint8_t> encode(const std::string& access_key) const;
  static std::optional<Packet> decode(const uint8_t* data, size_t len, const std::string& access_key,
                                      bool* checksum_ok = nullptr);
  const char* type_name() const;
};

uint8_t checksum(const std::string& access_key, const uint8_t* data, size_t len);

// Payload layer: RC4 with the fixed key "CD&ML", then a compression byte (0 = raw, else zlib).
std::vector<uint8_t> encode_payload(const std::vector<uint8_t>& plain, bool compress = false);
std::optional<std::vector<uint8_t>> decode_payload(const std::vector<uint8_t>& wire);

}  // namespace acr::prudp
