#include "bots/climbs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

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

void tidy_climb(LearnedClimb* c, const std::function<bool(const float*, const float*)>& straight) {
  auto& s = c->steps;
  auto far = [&](size_t i, size_t j) { return std::sqrt((s[i].x - s[j].x) * (s[i].x - s[j].x) + (s[i].y - s[j].y) * (s[i].y - s[j].y) + (s[i].z - s[j].z) * (s[i].z - s[j].z)); };
  auto on_foot = [&](size_t i) { return !s[i].method && s[i].ground; };
  // Takes the steps between i and j out; j comes `ms` after i.
  auto cut = [&](size_t i, size_t j, uint32_t ms) {
    uint32_t less = s[j].ms - s[i].ms - ms;
    for (size_t k = j; k < s.size(); k++) s[k].ms -= less;
    s.erase(s.begin() + long(i) + 1, s.begin() + long(j));
  };
  // Whatever happened in between, on foot at the same place again is on foot at the same place.
  for (size_t i = 0; i < s.size(); i++) {
    if (!on_foot(i)) continue;
    for (size_t j = s.size() - 1; j > i + 1; j--)
      if (on_foot(j) && far(i, j) < 0.7f && s[j].ms - s[i].ms > 1500) {
        cut(i, j, uint32_t(far(i, j) / 1.9f * 1000));
        break;
      }
  }
  // Straight on between two places on one roof, at a walk or as fast as they went.
  for (size_t i = 0; i < s.size(); i++) {
    if (!on_foot(i)) continue;
    size_t last = i;
    float way = 0, all = 0;
    for (size_t j = i + 1; j < s.size() && on_foot(j); j++) {
      way += far(j - 1, j);
      float a[3] = {s[i].x, s[i].y, s[i].z}, b[3] = {s[j].x, s[j].y, s[j].z};
      if (far(i, j) > 1 && straight && straight(a, b)) last = j, all = way;
    }
    if (last <= i + 1) continue;
    uint32_t took = s[last].ms - s[i].ms;
    float direct = far(i, last);
    if (direct * 1.1f < all || float(took) > direct / 1.7f * 1000) {
      float pace = std::max(1.9f, all * 1000 / float(std::max(1u, took)));
      cut(i, last, std::min(took, uint32_t(direct / pace * 1000)));
    }
  }
}

bool worth_climbing(const LearnedClimb& c) {
  float across = std::hypot(c.to[0] - c.from[0], c.to[1] - c.from[1]), step = std::fabs(c.to[2] - c.from[2]);
  if (across < 3.5f && step < 2.5f) return false;
  float way = across + step + 2 * std::max(0.0f, c.top - std::max(c.from[2], c.to[2]));
  if (float(c.ms()) / 1000 > 4 + way / 1.5f) return false;
  float x = c.from[0], y = c.from[1], z = c.from[2];
  uint32_t since = 0;
  for (auto& s : c.steps) {
    if (s.method) continue;
    if (std::hypot(s.x - x, s.y - y) + std::fabs(s.z - z) > 0.4f) x = s.x, y = s.y, z = s.z, since = s.ms;
    if (s.ms - since > 1500) return false;
  }
  return true;
}

std::string climb_text(const LearnedClimb& c) {
  char b[160];
  std::snprintf(b, sizeof b, "climb %.2f %.2f %.2f %.2f %.2f %.2f %.2f\n", c.from[0], c.from[1], c.from[2], c.to[0],
                c.to[1], c.to[2], c.top);
  std::string out = b;
  for (auto& s : c.steps) {
    if (!s.method) {
      std::snprintf(b, sizeof b, "at %u %d %.2f %.2f %.2f\n", s.ms, s.ground ? 1 : 0, s.x, s.y, s.z);
      out += b;
      continue;
    }
    out += "say " + std::to_string(s.ms) + " " + std::to_string(s.method) + " ";
    for (uint8_t v : s.args) std::snprintf(b, sizeof b, "%02x", v), out += b;
    out += "\n";
  }
  return out + "end\n";
}

static bool from_hex(const std::string& h, std::vector<uint8_t>* out) {
  if (h.size() % 2 || h.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
  for (size_t i = 0; i < h.size(); i += 2) out->push_back(uint8_t(std::stoul(h.substr(i, 2), nullptr, 16)));
  return true;
}

std::vector<LearnedClimb> read_climbs(const std::string& text) {
  std::vector<LearnedClimb> out;
  LearnedClimb c;
  bool good = false;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) {
    std::istringstream l(line);
    std::string what;
    l >> what;
    ClimbStep s;
    if (what == "climb") {
      c = {};
      good = bool(l >> c.from[0] >> c.from[1] >> c.from[2] >> c.to[0] >> c.to[1] >> c.to[2] >> c.top);
      continue;
    }
    if (what == "end") {
      if (good && !c.steps.empty()) out.push_back(c);
      good = false;
      continue;
    }
    if (what == "at") {
      int ground = 0;
      good = good && l >> s.ms >> ground >> s.x >> s.y >> s.z;
      s.ground = ground != 0;
    } else if (what == "say") {
      std::string hex;
      good = good && l >> s.ms >> s.method >> hex && from_hex(hex, &s.args) &&
             ((s.method == 41 && s.args.size() == 3) || (s.method == 21 && s.args.size() > kState) ||
              (s.method == 22 && s.args.size() > 13)) &&
             s.args.size() < 1000;
    } else {
      continue;
    }
    if (s.ms > kMaxClimbMs || s.ms < c.ms()) good = false;
    if (good) c.steps.push_back(s);
  }
  return out;
}

}  // namespace acr::bots
