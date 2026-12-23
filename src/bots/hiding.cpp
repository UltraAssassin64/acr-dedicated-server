#include "bots/hiding.h"

#include <cmath>
#include <cstring>

namespace acr::bots {

// {f32 hit, u16 length, u8 type, u8 number, f32 time, state bytes}. Type 1 starts a move, type 0 ends one.
// The first state byte is the state it comes from: 18 = in a hiding spot.
HideMove read_hide_move(const std::vector<uint8_t>& a, std::vector<uint8_t>* jump) {
  if (a.size() < 14) return HideMove::None;
  uint8_t type = a[6], from = a[12], to = a[13];
  if (type == 0 && from == 0x18 && to == 0x04) return HideMove::Inside;
  if (type == 0 && from == 0x18 && to == 0x11) return HideMove::Out;
  if (type == 1 && from == 0x18) return HideMove::Leave;
  if (type == 1 && from == 0x04 && to == 0x61) {
    if (jump) jump->assign(a.begin() + 12, a.end());
    return HideMove::Enter;
  }
  return HideMove::None;
}

std::vector<uint8_t> hide_enter(uint32_t id) {
  // The recordings have one haystack (Siena, 23.6 21.5); its id in the map file is what the message ends with.
  std::vector<uint8_t> a = {0x04, 0x61, 0x07, 0x07, 0x00, 0x01, 0x24, 0x00};
  for (int i = 0; i < 4; i++) a.push_back(uint8_t(id >> (8 * i)));
  return a;
}

std::vector<uint8_t> hide_inside() { return {0x18, 0x04}; }
std::vector<uint8_t> hide_out() { return {0x18, 0x11}; }

std::vector<uint8_t> hide_leave(float dx, float dy) {
  float len = std::hypot(dx, dy);
  if (len < 0.01f) dx = 1, dy = 0, len = 1;
  dx /= len, dy /= len;
  std::vector<uint8_t> a{0x18, 0x0f, 0x07, 0x12, 0x00, 0x01, 0x14};
  for (float f : {dx, dy}) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    for (int i = 0; i < 4; i++) a.push_back(uint8_t(v >> (8 * i)));
  }
  a.insert(a.end(), 8, 0);
  return a;
}

}  // namespace acr::bots
