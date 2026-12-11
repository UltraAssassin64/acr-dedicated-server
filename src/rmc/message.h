#pragma once
#include <cstdint>
#include <optional>
#include <vector>

namespace acr::rmc {

// RMC framing (verified against captures):
//   request : u32 size | proto|0x80 (0x7f => u16 extended id follows) | u32 callID | u32 methodID | params
//   response: u32 size | proto        (0x7f => u16 id)                 | u8 1 | u32 callID | u32 methodID|0x8000 | data
//   error   : u32 size | proto                                           | u8 0 | u32 error | u32 callID
struct Message {
  bool is_request = true;
  uint16_t proto = 0;
  uint32_t call_id = 0;
  uint32_t method = 0;
  bool success = true;
  uint32_t error = 0;
  std::vector<uint8_t> body;
};

std::optional<Message> parse(const std::vector<uint8_t>& raw);
std::vector<uint8_t> build_request(uint16_t proto, uint32_t call_id, uint32_t method, const std::vector<uint8_t>& params);
std::vector<uint8_t> build_response(uint16_t proto, uint32_t call_id, uint32_t method, const std::vector<uint8_t>& data);
std::vector<uint8_t> build_error(uint16_t proto, uint32_t call_id, uint32_t error);

// Quazal result codes we use.
constexpr uint32_t kResultSuccess = 0x00010001;
constexpr uint32_t kErrNotImplemented = 0x80010002;
constexpr uint32_t kErrInvalidUsername = 0x80030064;
constexpr uint32_t kErrInvalidPassword = 0x80030065;
constexpr uint32_t kErrAccessDenied = 0x80030006;

}  // namespace acr::rmc
