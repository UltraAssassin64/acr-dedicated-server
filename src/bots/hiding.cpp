#include "bots/hiding.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace acr::bots {

// {f32 hit, u16 length, u8 type, u8 number, f32 time, state bytes}. Type 1 starts a move, type 0 ends one.
// The first state byte is the state it comes from: 18 = in a hiding spot.
HideMove read_hide_move(const std::vector<uint8_t>& a, std::vector<uint8_t>* jump) {
  if (a.size() < 14) return HideMove::None;
  uint8_t type = a[6], from = a[12], to = a[13];
  if (type == 0 && from == 0x18 && (to == 0x04 || to == 0x02))  // 02: after a leap of faith
    return HideMove::Inside;
  if (type == 0 && from == 0x18 && to == 0x11) return HideMove::Out;
  if (type == 1 && from == 0x18) return HideMove::Leave;
  if (type == 1 && from == 0x04 && to == 0x61) {
    if (jump) jump->assign(a.begin() + 12, a.end());
    return HideMove::Enter;
  }
  if (type == 1 && from == 0x06 && to == 0x0b && a.size() == 61 && a[14] == 0x14 && a[15] == 0x2c) {  // out of the air, ends with the hay's id
    uint32_t id = 0;
    std::memcpy(&id, &a[57], 4);
    if (jump) *jump = hide_enter(id);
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

// The jump ends with the object's id.
bool same_object(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  return a.size() == b.size() && a.size() >= 4 && std::equal(a.end() - 4, a.end(), b.end() - 4);
}

bool add_spot(std::vector<HidingSpot>& spots, const HidingSpot& s) {
  for (auto& k : spots) {
    float d = std::hypot(k.x - s.x, k.y - s.y);
    if (same_object(k.jump, s.jump)) {
      if (d < 0.3f && std::fabs(k.z - s.z) < 0.5f && k.jump == s.jump) return false;
      k = s;
      return true;
    }
    if (d < 1.0f && std::fabs(k.z - s.z) < 2) return false;
  }
  spots.push_back(s);
  return true;
}

std::string spot_text(const HidingSpot& s) {
  char b[64];
  std::snprintf(b, sizeof b, "spot %.2f %.2f %.2f ", s.x, s.y, s.z);
  std::string out = b;
  for (uint8_t v : s.jump) std::snprintf(b, sizeof b, "%02x", v), out += b;
  return out + "\n";
}

std::vector<HidingSpot> read_spots(const std::string& text) {
  std::vector<HidingSpot> out;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) {
    std::istringstream l(line);
    std::string what, hex;
    HidingSpot s;
    if (!(l >> what >> s.x >> s.y >> s.z >> hex) || what != "spot" || hex.size() < 12 || hex.size() > 128 || hex.size() % 2 ||
        hex.compare(0, 4, "0461") || hex.find_first_not_of("0123456789abcdef") != std::string::npos)
      continue;
    for (size_t i = 0; i < hex.size(); i += 2) s.jump.push_back(uint8_t(std::stoul(hex.substr(i, 2), nullptr, 16)));
    add_spot(out, s);
  }
  return out;
}

}  // namespace acr::bots
