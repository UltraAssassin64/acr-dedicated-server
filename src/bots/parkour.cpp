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

std::vector<uint8_t> rope_step_on(const float* at, const float* on) {
  Bytes m;
  m.raw({0x04, 0x34, 0x07, 0x23, 0x00, 0x02, 0x14}).at(at[0], at[1], at[2]).zeros(4).raw({0x14}).at(on[0], on[1], on[2]).zeros(4);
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

// ---- corner lantern ----

namespace {

// After the hands' place: seconds, metres along the new way, metres along the old one.
const Air kTurn[] = {{0, 0, 0},           {0.11f, 0.09f, 0.62f}, {0.21f, 0.25f, 1.23f}, {0.31f, 0.65f, 1.85f}, {0.42f, 1.08f, 2.18f},
                     {0.52f, 1.44f, 2.13f}, {0.62f, 1.74f, 1.84f}, {0.72f, 1.91f, 1.32f}, {0.81f, 2.08f, 0.86f}};
// Seconds, metres on, height (the body hangs at 0).
const Air kFar[] = {{0, 0, 0.07f},        {0.04f, 0.27f, 0.14f}, {0.14f, 0.99f, 0.32f}, {0.24f, 1.56f, 0.62f}, {0.34f, 2.07f, 1.14f},
                    {0.44f, 2.59f, 1.60f}, {0.54f, 3.14f, 1.86f}, {0.64f, 3.73f, 1.95f}, {0.74f, 4.37f, 1.79f}, {0.84f, 5.04f, 1.42f},
                    {0.94f, 5.80f, 0.94f}, {1.04f, 6.42f, 0.47f}, {1.14f, 7.04f, -0.08f}, {1.24f, 7.66f, -0.73f}, {1.34f, 8.28f, -1.47f},
                    {1.44f, 8.90f, -2.31f}, {1.54f, 9.52f, -3.26f}, {1.6f, 9.96f, -3.81f}};
constexpr float kFarOnward = 6.2f, kFarFall = 9.6f;  // m/s from there on

template <size_t N>
void air_at(const Air (&a)[N], float t, float* on, float* z) {
  size_t i = 1;
  while (i + 1 < N && a[i].t < t) i++;
  const float f = std::max(0.0f, std::min(1.0f, (t - a[i - 1].t) / (a[i].t - a[i - 1].t)));
  *on = mix(a[i - 1].on, a[i].on, f), *z = mix(a[i - 1].z, a[i].z, f);
}

// The hands' place in the lantern's axes, up, and the way from the lantern to where one comes from in both.
void put_lantern(Bytes& m, const HayPlace& l, const float* from) {
  float d[2] = {from[0] - l.at[0], from[1] - l.at[1]};
  const float n = std::max(0.01f, std::hypot(d[0], d[1]));
  d[0] /= n, d[1] /= n;
  m.at(kLanternOut, 0, -kLanternDown).way(0, 0, 1).way(d[0], d[1], 0);
  m.way(d[0] * l.x[0] + d[1] * l.x[1], d[1] * l.x[0] - d[0] * l.x[1], 0);
}

}  // namespace

void lantern_hands(const HayPlace& l, float* out) {
  out[0] = l.at[0] + l.x[0] * kLanternOut, out[1] = l.at[1] + l.x[1] * kLanternOut, out[2] = l.at[2] - kLanternDown;
}

void turn_place(float t, const float* hands, const float* in, const float* on, const float* beam, float* out) {
  float a, b;
  air_at(kTurn, t, &a, &b);
  for (int k = 0; k < 2; k++) out[k] = hands[k] + on[k] * a + in[k] * b;
  out[2] = hands[2] - kLanternBody;
  if (t <= kTurnLeave) return;
  const float f = std::min(1.0f, (t - kTurnLeave) / (kTurnLand - kTurnLeave));
  for (int k = 0; k < 3; k++) out[k] = mix(out[k], beam[k], f);
}

void far_place(float t, const float* hands, const float* in, float* out) {
  float on, z;
  air_at(kFar, t, &on, &z);
  if (const float more = t - kFar[sizeof kFar / sizeof *kFar - 1].t; more > 0) on += more * kFarOnward, z -= more * kFarFall;
  for (int k = 0; k < 2; k++) out[k] = hands[k] + in[k] * on;
  out[2] = hands[2] - kLanternBody + z;
}

float far_time(float drop) {
  const float z = kLanternBody - drop;
  constexpr size_t n = sizeof kFar / sizeof *kFar;
  for (size_t i = 8; i < n; i++)
    if (kFar[i].z <= z) return mix(kFar[i - 1].t, kFar[i].t, std::max(0.0f, (kFar[i - 1].z - z) / (kFar[i - 1].z - kFar[i].z)));
  return kFar[n - 1].t + (kFar[n - 1].z - z) / kFarFall;
}

std::vector<uint8_t> beam_jump(const EdgePoint& p) {
  const float w[3] = {p.at[0] - p.m[9], p.at[1] - p.m[10], p.at[2] - p.m[11]};
  auto in = [&](const float* v, int k) { return v[0] * p.m[k * 3] + v[1] * p.m[k * 3 + 1] + v[2] * p.m[k * 3 + 2]; };
  const float out[3] = {p.out[0], p.out[1], 0};
  Bytes m;
  m.raw({0x04, 0x47, 0x02, 0x61, 0, 1, 0, 0, 0, 0, 0, 0, 0x80, 0}).at(p.at[0], p.at[1], p.at[2]).at(in(w, 0), in(w, 1), in(w, 2));
  m.way(0, 0, 1).way(out[0], out[1], 0).way(in(out, 0), in(out, 1), in(out, 2)).raw({2, p.end ? 0x10 : 8, 1, 0, 0, 0, 0}).id(p.id);
  m.zeros(33).raw({1, 1}).zeros(9);
  return m.b;
}

std::vector<uint8_t> beam_reached(const EdgePoint& p) {
  Bytes m;
  m.raw({0x06, 0x09, 0x18, 0x45, 0, 0, 8, 0, 1}).at(p.at[0], p.at[1], p.at[2]).way(p.out[0], p.out[1], 0).raw({0}).id(p.id).raw({1}).zeros(44);
  return m.b;
}

std::vector<uint8_t> beam_stand(const float* at, const float* a, const float* b) {
  const float dx = b[0] - a[0], dy = b[1] - a[1], l = std::max(0.01f, std::hypot(dx, dy));
  Bytes m;
  m.raw({0x0a, 0x0a, 0x09, 0x31, 0, 4}).at(at[0], at[1], at[2]).at(dx / l, dy / l, 0).at(a[0], a[1], a[2]).at(b[0], b[1], b[2]);
  return m.b;
}

std::vector<uint8_t> beam_off(const float* to) {
  Bytes m;
  m.raw({0x0a, 0x29, 0x02, 0x07, 0x67, 0, 5, 0x15}).at(to[0], to[1], to[2]).zeros(21).raw({1, 1, 1}).zeros(8);
  m.raw({0x16, 1, 0, 0, 0, 0x15}).zeros(33).raw({1, 1}).zeros(9).raw({0x16, 0, 0, 0, 0x80, 0, 0});
  return m.b;
}

std::vector<uint8_t> drop_off(const float* from, const float* dir, bool jump) {
  const float over[3] = {from[0] + dir[0] * 1.08f, from[1] + dir[1] * 1.08f, from[2] - 3.16f};
  if (!jump) return beam_off(over);
  Bytes m;  // the edge itself, a metre below the body
  m.raw({0x04, 0x02, 0x36, 0x2d, 0, 1}).at(from[0] + dir[0], from[1] + dir[1], from[2] - 1.03f).zeros(21).raw({1, 1, 1}).zeros(8);
  return m.b;
}

std::vector<uint8_t> gap_jump(const float* to) {
  Bytes m;
  m.raw({0x04, 0x47, 0x02, 0x61, 0, 1, 0, 0, 0, 0, 0, 0, 0x80, 0}).at(to[0], to[1], to[2]).zeros(65).raw({1, 1}).zeros(9);
  return m.b;
}

std::vector<uint8_t> drop_land(float fallen, bool roll) {
  return {0x06, 0x0a, 0x0e, 0x08, 0, uint8_t(!roll ? 0x00 : fallen > 10 ? 0x64 : 0x31), 0, 0, 0, 0, 0, 0, 0};
}

std::vector<uint8_t> lantern_grab(const HayPlace& l, const float* from, bool on_beam) {
  float hands[3];
  lantern_hands(l, hands);
  Bytes m;
  if (on_beam) m.raw({0x0a, 0x29, 0x02});
  else m.raw({0x0a, 0x07});
  m.raw({0x07, 0x67, 0, 5, 0x15}).at(hands[0], hands[1], hands[2]);
  put_lantern(m, l, from);
  m.raw({1, 1, 0, 0, 4, 0, 0}).id(l.id).raw({0x16, 0, 0, 4, 0, 0x15}).zeros(33).raw({1, 1}).zeros(9).raw({0x16, 0, 0, 0, 0x80, 0, 0});
  return m.b;
}

std::vector<uint8_t> lantern_leave(const float* aim, const float* on) {
  Bytes m;
  m.raw({0x06, 0x0d, 0x34, 0x0a, 0, 0xe5});
  for (int k = 0; k < 3; k++) {
    const uint16_t v = uint16_t(int16_t(std::lround(aim[k] * 100)));
    m.raw({v & 0xff, v >> 8});
  }
  m.way(-on[0], -on[1], 0);
  return m.b;
}

std::vector<uint8_t> lantern_far(const HayPlace& l, const float* from, const float* in) {
  Bytes m;
  m.raw({0x06, 0x0c, 0x33, 0x2d, 0}).at(from[0] + in[0] * kFarOn, from[1] + in[1] * kFarOn, from[2]);
  put_lantern(m, l, from);
  m.raw({1, 1, 1}).zeros(8).raw({1});
  return m.b;
}

// ---- swing pole ----

void pole_hands(const HayPlace& p, float* out) {
  out[0] = p.at[0] + p.x[0] * kPoleOut, out[1] = p.at[1] + p.x[1] * kPoleOut, out[2] = p.at[2];
}

float pole_jump_time(const float* from, const float* hands) {
  return std::max(0.44f, std::hypot(hands[0] - from[0], hands[1] - from[1]) / 6);
}

float pole_swing_time(const float* hands, const float* to) {
  const float drop = std::max(0.0f, hands[2] - kPoleBody - to[2]);
  return kPoleWind + std::max({0.4f, 0.15f + std::sqrt(drop / 7.4f), std::hypot(to[0] - hands[0], to[1] - hands[1]) / 6.8f});
}

void pole_jump_place(float t, const float* from, const float* hands, float* out) {
  const float time = pole_jump_time(from, hands), f = std::max(0.0f, std::min(1.0f, t / time));
  const float caught = hands[2] - 0.69f;  // the feet, when the hands touch it
  for (int k = 0; k < 2; k++) out[k] = mix(from[k], hands[k], f);
  out[2] = mix(from[2], caught, f) + 0.8f * f * (1 - f);
  if (t > time) out[2] = mix(caught, hands[2] - kPoleBody, std::min(1.0f, (t - time) / kPoleHang));
}

void pole_swing_place(float t, const float* hands, const float* to, float* out) {
  const float hang = hands[2] - kPoleBody, high = to[2] - hang;
  const float f = std::max(0.0f, std::min(1.0f, (t - kPoleWind) / (pole_swing_time(hands, to) - kPoleWind)));
  for (int k = 0; k < 2; k++) out[k] = mix(hands[k], to[k], f);
  out[2] = hang + (high < 0 ? high * f * f : high * f) + (high < 0 ? 2.6f : 1.0f) * f * (1 - f);
}

std::vector<uint8_t> pole_jump(const HayPlace& p, const float* in, bool from_edge) {
  float hands[3];
  pole_hands(p, hands);
  const float side = in[1] * p.x[0] - in[0] * p.x[1] > 0 ? -1.0f : 1.0f;  // which side of it one comes from
  Bytes m;
  if (from_edge) m.raw({0x0a, 0x07, 0x07, 0x67, 0, 5, 0x15});
  else m.raw({0x04, 0x47, 0x02, 0x61, 0, 1, 0, 0, 0, 0, 0, 0, 0x80, 0});
  m.at(hands[0], hands[1], hands[2]).at(kPoleOut, side * 0.05f, 0);
  m.way(0, 0, 1).way(-p.x[1] * side, p.x[0] * side, 0).way(0, side, 0).raw({0x20, 0x10, 0x80, 0, 0, 0, 0}).id(p.id);
  if (!from_edge) {
    m.zeros(33).raw({1, 1}).zeros(9);
    return m.b;
  }
  m.raw({0x16, 0x80, 0, 0, 0, 0x15}).zeros(33).raw({1, 1}).zeros(9).raw({0x16, 0, 0, 0, 0x80, 0, 0});
  return m.b;
}

std::vector<uint8_t> pole_catch(const HayPlace& p, const float* in) {
  float hands[3];
  pole_hands(p, hands);
  const float side = in[1] * p.x[0] - in[0] * p.x[1] > 0 ? -1.0f : 1.0f;
  Bytes m;
  auto cm = [&](float v) {
    const uint16_t c = uint16_t(int16_t(std::lround(v * 100)));
    m.raw({c & 0xff, c >> 8});
  };
  m.raw({0x10, 0x65, 0x92, 0x02, 0, 0, 0, 0x1f}).zeros(7).raw({0x80, 0x3f, 0, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0x15, 0x44, 0x1a, 0x3e});
  cm(hands[0]), cm(hands[1]), cm(hands[2] - kPoleBody + 0.01f);
  m.way(in[0], in[1], 0).way(0, 0, 1);
  for (float hand : {side * 0.3f, side * -0.3f}) {  // the left one first
    cm(kPoleOut + hand), cm(side * 0.05f), cm(0);
    m.way(0, side, 0).id(p.id).raw({5});
  }
  m.raw({0x4d}).zeros(8);
  return m.b;
}

std::vector<uint8_t> pole_hang() {
  return {0x60, 0x0c, 0x3e, 0x02, 0, 0, 0, 0x1a, 0, 0, 0, 0, 0, 0, 0, 0x80, 0x3f, 0, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0x0d};
}

std::vector<uint8_t> pole_swing(const float* to) {
  Bytes m;
  m.raw({0x07, 0x30, 0x0f, 0x60, 0}).at(to[0], to[1], to[2]).zeros(21).raw({1, 1, 1}).zeros(8).raw({1}).zeros(36).raw({1, 1}).zeros(12).raw({0x80});
  return m.b;
}

}  // namespace acr::bots
