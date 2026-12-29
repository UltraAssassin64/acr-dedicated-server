#include "bots/move.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace acr::bots {

namespace {

struct BitWriter {
  std::vector<uint8_t> b;
  size_t n = 0;
  void bit(bool v) {
    if ((n & 7) == 0) b.push_back(0);
    if (v) b.back() |= uint8_t(0x80 >> (n & 7));
    n++;
  }
  void small(uint32_t v, int bits) {  // fewer than 8 bits: the value's low bits, high first
    for (int i = bits - 1; i >= 0; i--) bit((v >> i) & 1);
  }
  void bytes(const void* p, size_t count) {  // whole bytes in memory order
    auto* c = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < count; i++) small(c[i], 8);
  }
  void u8(uint8_t v) { bytes(&v, 1); }
  void u16(uint16_t v) {
    uint8_t c[2] = {uint8_t(v), uint8_t(v >> 8)};
    bytes(c, 2);
  }
  void f32(float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    uint8_t c[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    bytes(c, 4);
  }
  void skip(uint32_t n_) {
    int k = 0;
    uint32_t base = 0;
    while (n_ != 0 && 2 * base < n_) {
      k++;
      base = (1u << k) - 1;
    }
    for (int i = 0; i < k; i++) bit(false);
    bit(true);
    small(n_ - base, k);
  }
};

struct BitReader {
  const std::vector<uint8_t>& b;
  size_t n = 0;
  bool bad = false;
  explicit BitReader(const std::vector<uint8_t>& d) : b(d) {}
  bool bit() {
    if (n >= b.size() * 8) {
      bad = true;
      return false;
    }
    bool v = (b[n >> 3] >> (7 - (n & 7))) & 1;
    n++;
    return v;
  }
  uint32_t small(int bits) {
    uint32_t v = 0;
    for (int i = 0; i < bits; i++) v = (v << 1) | uint32_t(bit());
    return v;
  }
  uint16_t u16() {
    uint32_t lo = small(8), hi = small(8);
    return uint16_t(lo | (hi << 8));
  }
  float f32() {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= small(8) << (8 * i);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
  uint32_t skip() {
    int k = 0;
    while (!bit()) {
      if (bad || ++k > 16) {
        bad = true;
        return 0;
      }
    }
    return small(k) + ((1u << k) - 1);
  }
};

int16_t clamp16(double v) {
  long iv = std::lround(v);
  return int16_t(int(std::max(-0x8000L, std::min(0x7fffL, iv))));
}
int8_t dir8(float v) {  // the game: v > 0.9921875 -> 127, else (int)(v * 128)
  if (v > 0.9921875f) return 127;
  return int8_t(std::max(-128, int(v * 128.0)));
}

}  // namespace

std::vector<uint8_t> player_ds1(const BodyFrame& f) {
  BitWriter w;
  // member 0: NetPos
  w.bit(true);
  w.skip(0);
  w.u16(uint16_t(clamp16(double(f.x) * 100.0)));
  w.u16(uint16_t(clamp16(double(f.y) * 100.0)));
  int iz = int(std::lround(double(f.z) * 100.0)) + 1;
  iz = std::max(-0x4000, std::min(0x3fff, iz));
  w.u16(uint16_t((iz & 0x7fff) | (f.camera ? 0x8000 : 0)));
  w.f32(f.acting ? -f.t : f.t);
  if (f.camera) {
    w.u16(uint16_t(clamp16(double(f.cam_x) * 100.0)));
    w.u16(uint16_t(clamp16(double(f.cam_y) * 100.0)));
    double deg = std::atan2(double(f.y - f.cam_y), double(f.x - f.cam_x)) * 180.0 / 3.14159265358979;
    w.u8(uint8_t(int((180.0 - deg) * 256.0 / 360.0) & 0xff));
    w.u8(uint8_t(f.cam_pitch));
  }
  w.bit(!f.event.empty());
  if (!f.event.empty()) {  // u3 count, u10 length (low byte first), u32 time of the hit, bytes
    w.small(1, 3);
    w.u8(uint8_t(f.event.size()));
    w.small(uint32_t(f.event.size() >> 8), 2);
    w.f32(f.event_hit);
    for (uint8_t b : f.event) w.u8(b);
  }
  if (f.falling) {
    // member 3: HumanRagdollData
    w.bit(true);
    w.skip(2);
    for (float v : {f.fall_z[0], f.fall_z[1], f.fall_z[2], f.fall_z[3], f.fall_z[4], f.hips_x, f.hips_y, f.hips_z})
      w.u16(uint16_t(clamp16(double(v) * 100.0)));
    uint32_t ms = uint32_t(std::lround(double(f.t) * 1000.0));
    w.bytes(&ms, 4);
    ms = 0;
    w.bytes(&ms, 4);
  } else if (f.beam) {
    // member 2: HumanNarrowObjectData
    w.bit(true);
    w.skip(1);
    const bool stands = f.beam_speed < 0.01f;
    const uint32_t blend = 128u | (stands ? 128u << 20 : f.beam_run ? 0x44u << 24 : 0);
    w.bytes(&blend, 4);
    w.u16(uint16_t(stands ? 2 : std::min(65535, int((f.beam_run ? 2.25f : f.beam_speed) * 2048.0f))));
    for (float v : {f.fx, f.fy, 0.0f}) w.u8(uint8_t(dir8(v)));
    w.f32(f.t);
  } else if (f.ground) {
    // member 1: HumanGroundData, right after NetPos (skip 0)
    w.bit(true);
    w.skip(0);
    uint8_t sp = uint8_t(std::max(0, std::min(127, int(f.speed * 127.0f))));
    w.u8(sp);
    w.u8(sp);
    w.u8(f.gait);
    w.u8(uint8_t(dir8(f.fx)));
    w.u8(uint8_t(dir8(f.fy)));
    w.u8(0);
    w.f32(f.t);
  } else if (f.in_air) {
    // member 4: NetPosInAir, and right after it member 5: NetRot, clockwise from +x
    w.bit(true);
    w.skip(3);
    w.u16(uint16_t(clamp16(double(f.x) * 100.0)));
    w.u16(uint16_t(clamp16(double(f.y) * 100.0)));
    w.u16(uint16_t(iz));
    w.bit(true);
    w.skip(0);
    w.f32(-std::atan2(f.fy, f.fx));
  }
  w.bit(false);  // end of members
  return w.b;
}

void fall_down(BodyFrame& f, uint64_t ms) {
  // Heights above the ground every 0.2 s: head, hands, feet, hips (the average of six recorded deaths).
  static const float kFall[][6] = {{1.50f, 0.95f, 0.89f, 0.11f, 0.11f, 0.91f}, {1.50f, 0.93f, 0.89f, 0.11f, 0.11f, 0.90f},
                                   {1.48f, 0.91f, 0.87f, 0.11f, 0.11f, 0.87f}, {1.43f, 0.86f, 0.83f, 0.12f, 0.14f, 0.79f},
                                   {1.36f, 0.75f, 0.78f, 0.14f, 0.15f, 0.69f}, {1.18f, 0.60f, 0.64f, 0.15f, 0.14f, 0.52f},
                                   {1.00f, 0.47f, 0.50f, 0.14f, 0.12f, 0.38f}};
  const size_t last = sizeof kFall / sizeof *kFall - 1;
  size_t i = std::min(size_t(ms / 200), last), j = std::min(i + 1, last);
  float part = float(ms % 200) / 200;
  auto at = [&](int k) { return f.z + kFall[i][k] + (kFall[j][k] - kFall[i][k]) * part; };
  f.falling = true;
  for (int k = 0; k < 5; k++) f.fall_z[k] = at(k);
  f.hips_x = f.x, f.hips_y = f.y, f.hips_z = at(5);
}

NetPosRead read_player_ds1(const std::vector<uint8_t>& d) {
  NetPosRead r;
  BitReader rd(d);
  if (!rd.bit()) return r;
  uint32_t idx = rd.skip();
  if (rd.bad || idx != 0) return r;
  int16_t x = int16_t(rd.u16()), y = int16_t(rd.u16());
  uint16_t zr = rd.u16();
  int z15 = zr & 0x7fff;
  if (z15 & 0x4000) z15 -= 0x8000;
  float t = rd.f32();
  if (rd.bad) return r;
  r.has_pos = true;
  r.x = x / 100.0f;
  r.y = y / 100.0f;
  r.z = (z15 - 1) / 100.0f;
  r.acting = std::signbit(t);
  r.t = std::fabs(t);
  return r;
}

float change_speed(float v, float want, float dt) {
  float rate = want > v ? (want > 2.5f ? 5.0f : 2.2f) : (v > 2.5f ? 7.0f : 4.5f);
  return want > v ? std::min(want, v + rate * dt) : std::max(want, v - rate * dt);
}

float knifed_speed(uint64_t ms, uint64_t slow_ms) {
  if (ms < 2000) return 0;
  if (ms >= slow_ms + 2000) return 100;
  return ms < 2800 ? 1.2f * float(ms - 2000) / 800.0f : ms < 3200 ? 1.2f : 1.5f;
}

HitMotion hit_motion(bool stun, bool behind) {
  if (stun) return {600, 1100, 1550, 0.8f, 1600};
  return behind ? HitMotion{700, 1500, 2000, 0.8f, 2200} : HitMotion{900, 2000, 2400, 0.3f, 2600};
}

HitMotion finish_motion() { return {700, 1650, 2000, 0.45f, 2000}; }

HitMotion drop_motion() { return {1100, 1100, 1750, -1.5f, 2300, true}; }

HitMotion grab_motion() { return {830, 1450, 1450, 0, 1450}; }

float drop_height(float from, float to, uint64_t ms) {
  float t = float(ms) / 1000, top = from + 0.47f;
  if (t < 0.3f) return from + 0.47f * std::min(1.0f, t / 0.2f);
  return top - (top - to) * std::pow(std::min(1.0f, (t - 0.3f) / 0.8f), 1.5f);
}

float hit_offset(const HitMotion& m, float d, uint64_t ms) {
  if (!m.reach_ms) return 0;
  if (ms < m.reach_ms) return d * float(ms) / float(m.reach_ms);
  if (ms < m.leave_ms) return d;
  if (ms >= m.left_ms) return d - m.back;
  return d - m.back * float(ms - m.leave_ms) / float(m.left_ms - m.leave_ms);
}

void Trail::add(float x, float y, float z) {
  size_t n = pts_.size() / 3;
  if (n) {
    const float* p = at(n - 1);
    float dx = x - p[0], dy = y - p[1], dz = z - p[2];
    if (dx * dx + dy * dy + dz * dz < 1.0f) return;
  }
  if (n >= 8000) pts_.erase(pts_.begin(), pts_.begin() + 3 * 1000);
  pts_.push_back(x);
  pts_.push_back(y);
  pts_.push_back(z);
}

bool Trail::farthest_from(float hx, float hy, size_t* idx, float* dist) const {
  size_t n = pts_.size() / 3;
  if (!n) return false;
  float best = -1;
  for (size_t i = 0; i < n; i++) {
    float dx = at(i)[0] - hx, dy = at(i)[1] - hy, d = dx * dx + dy * dy;
    if (d > best) {
      best = d;
      *idx = i;
    }
  }
  *dist = std::sqrt(best);
  return true;
}

void Trail::walk(double& pos, int& dir, float metres, float* x, float* y, float* z, float* fx, float* fy) const {
  size_t n = pts_.size() / 3;
  if (!n) return;
  double last = double(n - 1);
  pos = std::max(0.0, std::min(last, pos));
  if (dir != 1 && dir != -1) dir = 1;
  for (int guard = 0; metres > 0 && n > 1 && guard < 10000; guard++) {
    if (dir > 0 && pos >= last) dir = -1;
    else if (dir < 0 && pos <= 0) dir = 1;
    size_t i = size_t(std::floor(pos));
    double fr = pos - double(i);
    if (dir < 0 && fr == 0) {
      i--;
      fr = 1;
    }
    if (i + 1 >= n) i = n - 2;
    const float *a = at(i), *b = at(i + 1);
    float len = std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) + (b[2] - a[2]) * (b[2] - a[2]));
    double left = dir > 0 ? (1 - fr) * len : fr * len;
    if (len < 1e-3f || metres >= left) {
      pos = dir > 0 ? double(i + 1) : double(i);
      metres -= float(left);
    } else {
      pos += dir * metres / len;
      metres = 0;
    }
  }
  size_t i = std::min(size_t(std::floor(pos)), n - 1);
  size_t j = std::min(i + 1, n - 1);
  double fr = pos - double(i);
  const float *a = at(i), *b = at(j);
  *x = float(a[0] + (b[0] - a[0]) * fr);
  *y = float(a[1] + (b[1] - a[1]) * fr);
  *z = float(a[2] + (b[2] - a[2]) * fr);
  if (j != i) {
    float hx = (b[0] - a[0]) * dir, hy = (b[1] - a[1]) * dir, l = std::sqrt(hx * hx + hy * hy);
    if (l > 1e-3f) {
      *fx = hx / l;
      *fy = hy / l;
    }
  }
}

}  // namespace acr::bots
