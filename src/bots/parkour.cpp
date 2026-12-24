#include "bots/parkour.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace acr::bots {

namespace {

struct Bytes {
  std::vector<uint8_t> b;
  Bytes& raw(std::initializer_list<int> v) {
    for (int c : v) b.push_back(uint8_t(c));
    return *this;
  }
  Bytes& zeros(size_t n) {
    b.resize(b.size() + n);
    return *this;
  }
  Bytes& f32(float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    return id(u);
  }
  Bytes& id(uint32_t u) {
    for (int k = 0; k < 4; k++) b.push_back(uint8_t(u >> (8 * k)));
    return *this;
  }
  Bytes& at(float x, float y, float z) { return f32(x).f32(y).f32(z); }
  Bytes& way(float x, float y, float z) {
    for (float v : {x, y, z}) b.push_back(uint8_t(int8_t(std::lround(v * 127))));
    return *this;
  }
};

// The recorded leaps, both from the same beam into the same cart: per 0.1 s how far along the beam's axis (part of the
// whole way) and how high.
struct Air {
  float t, on, z;
};
const Air kLeap[] = {{0, 0, 0},          {0.12f, 0.10f, 0.40f},  {0.24f, 0.235f, 0.85f}, {0.34f, 0.334f, 1.17f}, {0.44f, 0.423f, 1.40f},
                     {0.54f, 0.493f, 1.50f}, {0.64f, 0.544f, 1.48f}, {0.74f, 0.59f, 1.34f},  {0.84f, 0.633f, 1.10f}, {0.94f, 0.671f, 0.76f},
                     {1.05f, 0.706f, 0.18f}, {1.15f, 0.739f, -0.49f}, {1.25f, 0.771f, -1.28f}, {1.35f, 0.795f, -2.38f}, {1.45f, 0.814f, -3.66f},
                     {1.55f, 0.833f, -5.02f}, {1.65f, 0.849f, -6.42f}, {1.75f, 0.86f, -7.86f}, {1.87f, 0.873f, -9.56f}, {1.97f, 0.895f, -11.06f}};
constexpr float kLeapTime = 1.97f, kFall = 14.4f;  // m/s from there on

float mix(float a, float b, float f) { return a + (b - a) * f; }

// Which way the hay sees the leaper come from.
void toward(const HayPlace& hay, const float* from, float* d) {
  d[0] = from[0] - hay.at[0], d[1] = from[1] - hay.at[1];
  float l = std::max(0.01f, std::hypot(d[0], d[1]));
  d[0] /= l, d[1] /= l;
}

}  // namespace

// ---- leap of faith ----

float leap_time(float drop) {
  float z = kLeapHigh - drop;
  for (size_t i = 6; i < sizeof kLeap / sizeof *kLeap; i++)
    if (kLeap[i].z <= z) return mix(kLeap[i - 1].t, kLeap[i].t, (kLeap[i - 1].z - z) / (kLeap[i - 1].z - kLeap[i].z));
  return kLeapTime + (kLeap[sizeof kLeap / sizeof *kLeap - 1].z - z) / kFall;
}

void leap_place(float t, const float* from, const float* dir, const float* hay, float* out) {
  const float land = leap_time(from[2] - hay[2]), dx = hay[0] - from[0], dy = hay[1] - from[1];
  const float ahead = dx * dir[0] + dy * dir[1], aside = dy * dir[0] - dx * dir[1];
  auto at = [&](float s, float Air::*what) {
    size_t i = 1;
    while (i + 1 < sizeof kLeap / sizeof *kLeap && kLeap[i].t < s) i++;
    return mix(kLeap[i - 1].*what, kLeap[i].*what, std::min(1.0f, (s - kLeap[i - 1].t) / (kLeap[i].t - kLeap[i - 1].t)));
  };
  float on, side, z;
  t = std::max(0.0f, t);
  if (t < land) {
    on = at(t / land * kLeapTime, &Air::on), side = 0.89f * t / land;
    z = t > kLeapTime ? at(t, &Air::z) - (t - kLeapTime) * kFall : at(t, &Air::z);
  } else {  // the last bit, down into the hay
    float f = std::min(1.0f, (t - land) / 0.12f);
    on = mix(0.895f, 1, f), side = mix(0.89f, 1, f), z = mix(kLeapHigh, 0, f) + hay[2] - from[2];
  }
  out[0] = from[0] + dir[0] * ahead * on - dir[1] * aside * side;
  out[1] = from[1] + dir[1] * ahead * on + dir[0] * aside * side;
  out[2] = from[2] + z;
}

std::vector<uint8_t> leap_step_on(const float* beam, const float* dir) {
  Bytes m;
  m.raw({0x04, 0x34, 0x07, 0x23, 0x00, 0x02, 0x14}).at(beam[0] + dir[0] * kLeapStep, beam[1] + dir[1] * kLeapStep, beam[2]).zeros(4);
  m.raw({0x14}).at(dir[0] * (kLeapTip - kLeapStep), dir[1] * (kLeapTip - kLeapStep), 0).zeros(4);
  return m.b;
}

// Both of the others: where it is about, that in the hay's own axes, up, and the way back to the beam in both axes.
static void put_hay(Bytes& m, const HayPlace& hay, const float* d, float off) {
  const float lx = d[0] * hay.x[0] + d[1] * hay.x[1], ly = d[1] * hay.x[0] - d[0] * hay.x[1];
  m.at(hay.at[0] + d[0] * off, hay.at[1] + d[1] * off, hay.at[2] + 1.6f).at(lx * off, ly * off, 1.6f);
  m.way(0, 0, 1).way(d[0], d[1], 0).way(lx, ly, 0).raw({1, 1, 0, 8, 0, 0, 0}).id(hay.id);
}

std::vector<uint8_t> leap_off(const HayPlace& hay, const float* from) {
  float d[2];
  toward(hay, from, d);
  Bytes m;
  m.raw({0x0a, 0x29, 0x02, 0x07, 0x67, 0x00, 0x05, 0x15});
  put_hay(m, hay, d, 0);
  m.raw({0x16, 0, 8, 0, 0, 0x15}).zeros(33).raw({1, 1}).zeros(9).raw({0x16, 0, 0, 0, 0x80, 0, 0});
  return m.b;
}

std::vector<uint8_t> leap_land(const HayPlace& hay, const float* from) {
  float d[2];
  toward(hay, from, d);
  Bytes m;
  m.raw({0x06, 0x0b, 0x14, 0x2c, 0x00});
  put_hay(m, hay, d, 0.5f);
  return m.b;
}

std::vector<uint8_t> leap_in_hay() { return {0x18, 0x02}; }

}  // namespace acr::bots
