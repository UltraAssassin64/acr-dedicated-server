#include "bots/climbs.h"

#include <algorithm>
#include <cmath>

namespace acr::bots {

// S2C_Transition args: f32 hit, u16 length, u8 type, u8 number, f32 time, then the state.
static const size_t kState = 12;

static bool starts_climb(uint16_t method, const std::vector<uint8_t>& a) {
  if (method == 22) return a.size() > 13;
  // Jumps and drops (state 04 with 47, 34 or 02). Others with 04: 61 a hiding spot, bb a stun.
  return method == 21 && a.size() > kState + 1 && a[kState] == 0x04 &&
         (a[kState + 1] == 0x47 || a[kState + 1] == 0x34 || a[kState + 1] == 0x02);
}

static bool something_else(uint16_t method, const std::vector<uint8_t>& a) {
  if (method != 21 || a.size() <= kState + 1) return false;
  return a[kState] == 0x18 || (a[kState] == 0x04 && (a[kState + 1] == 0x61 || a[kState + 1] == 0xbb));
}

void ClimbWatch::on_message(uint64_t now, uint16_t method, const std::vector<uint8_t>& a) {
  if (method != 21 && method != 22 && method != 41) return;
  if (something_else(method, a)) active_ = false;
  if (!active_) {
    if (method == 41) {
      up_ = a, up_at_ = now;
      return;
    }
    if (!street_ || now - last_at_ > 1000 || !starts_climb(method, a)) return;
    active_ = true;
    start_ = now;
    c_ = {};
    c_.from[0] = x_, c_.from[1] = y_, c_.from[2] = c_.top = z_;
    if (!up_.empty() && now - up_at_ < 300) {
      ClimbStep s;
      s.method = 41, s.args = up_;
      c_.steps.push_back(s);
    }
    air_ = true;
  }
  if (method == 22) air_ = true;
  if (method == 41 && a.size() >= 3) air_ = a[2] != 0x81;
  ClimbStep s;
  s.ms = uint32_t(now - start_);
  s.method = method;
  s.args = a;
  c_.steps.push_back(s);
}

bool ClimbWatch::on_position(uint64_t now, float x, float y, float z, bool street, LearnedClimb* out) {
  float moved = std::sqrt((x - x_) * (x - x_) + (y - y_) * (y - y_) + (z - z_) * (z - z_));
  bool done = false;
  if (active_) {
    if (now - last_at_ > 2000 || moved > 6 || now - start_ > kMaxClimbMs) {
      active_ = false;  // a gap, a respawn, or a stay on the roofs
    } else {
      // Standing about on a roof is left out.
      if (!air_ && moved < 0.05f && !c_.steps.empty() && c_.steps.back().method == 0) start_ += now - last_at_;
      ClimbStep s;
      s.ms = uint32_t(now - start_);
      s.ground = !air_;
      s.x = x, s.y = y, s.z = z;
      c_.steps.push_back(s);
      c_.top = std::max(c_.top, z);
      if (street && !air_) {
        active_ = false;
        c_.to[0] = x, c_.to[1] = y, c_.to[2] = z;
        float far = std::hypot(x - c_.from[0], y - c_.from[1]);
        // A hop on the spot is no use to anybody.
        if (c_.top - std::min(c_.from[2], z) > 1.5f || far > 4) *out = c_, done = true;
      }
    }
  }
  x_ = x, y_ = y, z_ = z;
  street_ = street;
  last_at_ = now;
  return done;
}

}  // namespace acr::bots
