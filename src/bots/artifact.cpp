#include "bots/artifact.h"

#include <cmath>
#include <cstring>

namespace acr::bots {

static uint32_t bits32(const std::vector<uint8_t>& d, size_t at) {
  uint32_t v = 0;
  for (int k = 0; k < 4; k++) {
    uint8_t b = 0;
    for (int i = 0; i < 8; i++, at++) b = uint8_t(b << 1 | ((d[at / 8] >> (7 - at % 8)) & 1));
    v |= uint32_t(b) << (8 * k);
  }
  return v;
}

static float real(uint32_t v) {
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

static bool read_at(const std::vector<uint8_t>& d, size_t bit, Artifact* out) {
  if (bit + 5 * 32 + 1 > d.size() * 8) return false;
  Artifact a;
  a.holder = bits32(d, bit);
  a.taken_at = real(bits32(d, bit + 32));
  for (int i = 0; i < 3; i++) a.at[i] = real(bits32(d, bit + 64 + 32 * size_t(i)));
  size_t end = bit + 5 * 32;
  a.scored = (d[end / 8] >> (7 - end % 8)) & 1;  // just brought home
  if (a.holder && a.holder >> 22 != 0x17) return false;
  for (float h : a.at)
    if (!std::isfinite(h) || std::fabs(h) > 5000) return false;
  *out = a;
  return true;
}

bool read_artifact_create(const std::vector<uint8_t>& data, Artifact* out) { return read_at(data, 37, out); }

bool read_artifact(const std::vector<uint8_t>& ds2, Artifact* out) {
  return ds2.size() == 21 && ds2[0] >> 4 == 0xa && read_at(ds2, 4, out);
}

static void put(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; i++) v.push_back(uint8_t(x >> (8 * i)));
}

static void put(std::vector<uint8_t>& v, float f) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  put(v, x);
}

std::vector<uint8_t> artifact_take_args(uint32_t player, const float* at, float now_s) {
  std::vector<uint8_t> v;
  put(v, player), put(v, at[0]), put(v, at[1]), put(v, at[2]), put(v, now_s);
  return v;
}

std::vector<uint8_t> artifact_score_args(uint32_t player, float now_s) {
  std::vector<uint8_t> v;
  put(v, player), put(v, now_s);
  return v;
}

std::vector<uint8_t> artifact_drop_args(uint32_t player, const float* at) {
  std::vector<uint8_t> v;
  put(v, player), put(v, at[0]), put(v, at[1]), put(v, at[2]);
  return v;
}

ArtifactJob artifact_job(const ArtifactView& v) {
  if (v.carrying) return ArtifactJob::Bring;
  bool thief = v.place * 2 < v.mates;  // the odd one out steals
  if (v.dropped && (!thief || !v.free || v.dropped_near)) return ArtifactJob::Return;
  if (v.friend_carrying) return thief || v.friend_near ? ArtifactJob::Escort : ArtifactJob::Guard;
  return thief && v.free ? ArtifactJob::Steal : ArtifactJob::Guard;
}

// 8e, u32 id, 00, u32 who had it, u32 who got it from there, u8 how, f32 x y z, 00, f32 time, 00. how: 0 = the first of the two
// picked it up; else (killed, dead without a killer) the second has it, or nobody.
bool read_prize(const std::vector<uint8_t>& d, Prize* out) {
  if (d.size() != 33 || d[0] != 0x8e) return false;
  Prize p;
  auto u32 = [&](size_t o) { return bits32(d, o * 8); };
  p.id = u32(1);
  p.by_kill = d[14] != 0;
  p.holder = u32(p.by_kill ? 10 : 6);
  for (size_t i = 0; i < 3; i++) p.at[i] = real(u32(15 + 4 * i));
  p.since = real(u32(28));
  if (!p.id || (p.holder && p.holder >> 22 != 0x17)) return false;
  for (float v : p.at)
    if (!std::isfinite(v) || std::fabs(v) > 5000) return false;
  *out = p;
  return true;
}

std::vector<uint8_t> prize_take_args(uint32_t id, uint32_t player, const float* at) {
  std::vector<uint8_t> v;
  put(v, id), put(v, player), put(v, 0u), v.push_back(0);
  put(v, at[0]), put(v, at[1]), put(v, at[2]);
  return v;
}

static std::vector<uint8_t> feat(uint8_t kind, uint32_t player, float now_s) {
  std::vector<uint8_t> v(23, 0);
  v[0] = 0x25, v[6] = kind;
  put(v, now_s);
  for (uint8_t b : {1, 0, 0, 1, 0, 0, 0, 1}) v.push_back(b);
  put(v, player);
  return v;
}

std::vector<uint8_t> survivor_args(uint32_t player, float now_s) { return feat(0x2a, player, now_s); }

std::vector<uint8_t> prize_taken_args(uint32_t player, float now_s) { return feat(0x1b, player, now_s); }

std::vector<uint8_t> prize_held_args(uint32_t player, float now_s, float held_s, int n) {
  auto v = feat(0x1a, player, now_s);
  put(v, held_s);
  v.push_back(uint8_t(n >> 1)), v.push_back(uint8_t(n << 7));  // 0000, 0080, 0100, ...
  return v;
}

}  // namespace acr::bots
