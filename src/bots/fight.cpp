#include "bots/fight.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace acr::bots {

static void put(std::vector<uint8_t>& b, uint32_t v, int bytes) {
  for (int i = 0; i < bytes; i++) b.push_back(uint8_t(v >> (8 * i)));
}

bool from_behind(const Spot& attacker, const Spot& victim_at, float fx, float fy) {
  return fx * (victim_at.x - attacker.x) + fy * (victim_at.y - attacker.y) > 0;
}

std::vector<uint8_t> hit_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx,
                              float fy, bool stun, bool in_spot, float poison_s) {
  float len = std::hypot(fx, fy);
  if (len < 0.01f) fx = 1, fy = 0, len = 1;
  fx /= len, fy /= len;
  // Flags of the recorded hits (bits 27.. = 18 kill, 19 stun): one set for a victim facing its attacker,
  // one for a victim hit from behind.
  bool behind = from_behind(attacker, victim_at, fx, fy);
  uint32_t flags = stun ? 0x98100008u : behind ? 0x90140105u : 0x90140507u;
  if (in_spot) flags = 0x90140401u;  // the victim sits in a hiding spot, the attacker stands beside it
  if (poison_s > 0) flags = 0x90109000u;
  if (victim >> 22 == 24) flags = behind ? 0xe0100010u : 0xe0100000u;  // a VIP of Escort
  std::vector<uint8_t> a;
  put(a, victim, 4);
  put(a, 43, 2);
  uint32_t t;
  std::memcpy(&t, &now_s, 4);
  put(a, t, 4);
  put(a, 0, 4);
  float end_s = poison_s > 0 ? now_s + poison_s : 0;
  std::memcpy(&t, &end_s, 4);
  put(a, t, 4);
  put(a, poison_s > 0 ? 0x26 : stun ? 1 : in_spot ? 0x11 : 0, 1);  // kind
  put(a, in_spot ? 0x40 : 0, 1);
  put(a, flags, 4);
  put(a, 0, 4);
  for (const Spot* s : {&attacker, &victim_at})
    for (float v : {s->x, s->y, s->z}) put(a, uint32_t(int32_t(std::lround(v * 100))), 2);
  put(a, 0xff, 1);
  put(a, uint32_t(int32_t(std::lround(fx * 127))), 1);
  put(a, uint32_t(int32_t(std::lround(fy * 127))), 1);
  put(a, 0, 4);
  put(a, 1, 2);
  return a;
}

std::vector<uint8_t> finish_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& body, float fx, float fy) {
  auto a = hit_args(victim, now_s, attacker, body, fx, fy, false);
  a[18] = kHitFinish, a[19] = 0x80;
  for (int i = 0; i < 4; i++) a[20 + i] = uint8_t(0x10100008u >> 8 * i);  // the most common of the recorded ones
  return a;
}

std::vector<uint8_t> shot_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy) {
  auto a = hit_args(victim, now_s, attacker, victim_at, fx, fy, false);
  a[18] = kHitShot;
  for (int i = 0; i < 4; i++) a[20 + i] = uint8_t(0x90140001u >> 8 * i);
  return a;
}

// The end of a charge. The recorded kill had 5 more bytes, a player's id, that aren't understood.
std::vector<uint8_t> charge_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy, bool stun) {
  auto a = hit_args(victim, now_s, attacker, victim_at, fx, fy, stun);
  a[19] = stun ? 0 : 0x70;
  for (int i = 0; i < 4; i++) a[20 + i] = uint8_t((stun ? 0x9a100200u : 0x92108001u) >> 8 * i);
  return a;
}

std::vector<uint8_t> drop_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy) {
  auto a = hit_args(victim, now_s, attacker, victim_at, fx, fy, false);
  a[16] = 0x80, a[17] = 0xbf;  // -1 where others have the time of a late hit
  a[18] = kHitDrop;
  for (int i = 0; i < 4; i++) a[20 + i] = uint8_t(0x90100201u >> 8 * i);
  return a;
}

std::vector<uint8_t> grab_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy) {
  auto a = hit_args(victim, now_s, attacker, victim_at, fx, fy, false);
  a[18] = kHitGrab, a[19] = 0x21;
  for (int i = 0; i < 4; i++) a[20 + i] = uint8_t(0x90100009u >> 8 * i);
  return a;
}

Body body_after(const std::vector<uint8_t>& args) {
  Body b;
  if (args.size() < 43) return b;
  float v[6];
  for (int i = 0; i < 6; i++) v[i] = float(int16_t(args[28 + 2 * i] | args[29 + 2 * i] << 8)) / 100;
  float dx = v[3] - v[0], dy = v[4] - v[1], d = std::hypot(dx, dy);
  b.at = {v[3], v[4], v[5]};
  if (d < 0.1f) return b;
  dx /= d, dy /= d;
  uint8_t kind = args[18];
  if (kind == 0) b.at.x += dx * 1.5f, b.at.y += dy * 1.5f;  // others drop where they stand
  bool behind = float(int8_t(args[41])) * dx + float(int8_t(args[42])) * dy > 0;
  b.fx = behind ? dx : -dx, b.fy = behind ? dy : -dy;
  return b;
}

float hit_delay(const std::vector<uint8_t>& args) {
  if (args.size() < 18) return 0;
  float at, end;
  std::memcpy(&at, &args[6], 4);
  std::memcpy(&end, &args[14], 4);
  return end > at && end - at < 30 ? end - at : 0;
}

uint32_t choose_target(const std::vector<TargetView>& all, uint32_t old, bool acting, uint64_t now, uint64_t* until, uint32_t* seed) {
  if (all.size() < 2) return all.empty() ? 0 : all[0].player;
  auto random = [&](uint32_t n) {
    *seed = *seed * 1103515245u + 12345u;
    return (*seed >> 16) % n;
  };
  const TargetView* had = nullptr;
  for (auto& t : all)
    if (t.player == old) had = &t;
  bool late = now >= *until;
  if (had && !had->down) {
    // Nearly there: finish it, unless that has been the case for a long time (no way to get to it).
    if ((acting || had->metres < 12) && now < *until + 30000) return old;
    bool change = late;
    for (auto& t : all) {
      if (&t == had || t.down) continue;
      // A real player nobody is after comes before a shared target or another bot; so does one close by.
      change |= t.real && !t.hunters && t.metres < 1e4f && (!had->real || had->hunters);
      change |= t.metres < 10 && had->metres > 25;
    }
    if (!change) return old;
  }
  const TargetView* pick = nullptr;
  float best = 0;
  for (auto& t : all) {
    float cost = std::min(t.metres, 200.0f) + 40.0f * float(t.hunters) + float(random(20));
    if (t.metres < 10) cost -= 60;
    if (t.real && !t.hunters) cost -= 60;
    if (t.down) cost += 500;
    if (&t == had && late) cost += 200;  // time for somebody else
    if (!pick || cost < best) best = cost, pick = &t;
  }
  *until = now + 45000 + random(30000);
  return pick->player;
}

bool read_blend(const std::vector<uint8_t>& d, bool* blended) {
  if (d.size() < 5 || (d[0] & 0xfc) != 0x90) return false;
  uint32_t id = uint32_t(d[0] & 3) << 30 | uint32_t(d[1]) << 22 | uint32_t(d[2]) << 14 | uint32_t(d[3]) << 6 | d[4] >> 2;
  *blended = id != 0 || (d[4] & 2);  // a hiding spot has no group
  return true;
}

bool read_bit_field(const std::vector<uint8_t>& d, uint8_t* bits) {
  if ((d.size() != 2 && d.size() != 7) || (d[0] & 0xf0) != 0xb0) return false;
  *bits = uint8_t(d[0] << 4 | d[1] >> 4);
  return true;
}

void Suspicion::see(const Sighting& s, const Spot& me, float dt) {
  auto add = [&](float v) { level_ = std::max(0.0f, std::min(1.0f, level_ + v * dt)); };
  // Speed and heading over half a second: positions arrive in small uneven steps.
  if (!seen_) {
    seen_ = true;
    last_ = s.at;
    window_ = 0;
  }
  window_ += dt;
  if (window_ >= 0.5f) {
    float dx = s.at.x - last_.x, dy = s.at.y - last_.y, d = std::hypot(dx, dy);
    speed_ = d / window_;
    if (speed_ > 12) speed_ = 0;  // respawned elsewhere
    if (speed_ > 0.8f) {
      float nx = dx / d, ny = dy / d;
      if (nx * hx_ + ny * hy_ < 0.3f && (hx_ != 0 || hy_ != 0)) turning_ += 1;  // more than ~70 degrees at once
      hx_ = nx, hy_ = ny;
      float tx = me.x - s.at.x, ty = me.y - s.at.y, tl = std::hypot(tx, ty);
      bool at_us = tl < 15 && nx * tx + ny * ty > 0.94f * tl;
      following_ = at_us ? following_ + window_ : 0;
    } else {
      following_ = std::max(0.0f, following_ - window_);
    }
    last_ = s.at;
    window_ = 0;
  }
  turning_ = std::max(0.0f, turning_ - 0.25f * dt);  // forgotten after some 4 s each

  bool fast = s.running || speed_ > 3.2f;
  if (!s.in_view) return add(-0.04f);
  float dist = std::hypot(s.at.x - me.x, s.at.y - me.y);
  float eye = (s.ahead ? 1.0f : 0.35f) * (dist < 10 ? 1.0f : 0.6f);
  if (s.blended && !fast) return add(-0.25f);
  float odd = 0;
  if (fast) odd += 0.45f;
  else if (speed_ > 2.2f) odd += 0.06f;  // civilians stroll at under 2 m/s
  if (s.off_ground) odd += 0.40f;
  if (turning_ > 1.5f) odd += 0.15f;
  if (following_ > 3) odd += 0.12f;
  add(odd > 0 ? odd * eye : s.anybody && dist < 12 ? 0.05f * eye : -0.08f);
}

TargetLock::Say TargetLock::step(uint64_t now, const std::vector<View>& all, bool free) {
  const View *ours = nullptr, *best = nullptr;
  for (auto& v : all) {
    if (v.player == target_) ours = &v;
    if (v.in_view && v.metres < kLockMax && v.sure >= 0.6f && (!best || v.sure - v.metres / 30 > best->sure - best->metres / 30)) best = &v;
  }
  if (step_ && step_ < 4) {
    if (ours && ours->in_view) seen_at_ = now;
    // Gone out of sight, or somebody else is much surer and nearer.
    bool lost = !ours || now - seen_at_ >= (step_ == 3 ? kLockLostMs : 300);
    bool other = step_ == 3 && best && ours && best->player != target_ && best->sure > ours->sure + 0.3f && best->metres * 2 < ours->metres;
    if (lost || other) {
      step_ = 4, at_ = now;
      return Say::LetGo;
    }
  }
  switch (step_) {
    case 0:
      if (!free || !best || now < next_) return Say::Nothing;
      target_ = best->player, step_ = 1, at_ = seen_at_ = now;
      return Say::Look;
    case 1:
      if (now - at_ < 500) return Say::Nothing;
      step_ = 2;
      return Say::Seen;
    case 2:
      if (now - at_ < 850) return Say::Nothing;
      step_ = 3;
      return Say::Locked;
    case 4:
      if (now - at_ < 160) return Say::Nothing;
      target_ = 0, step_ = 0, next_ = now + 1000;
      return Say::Free;
  }
  return Say::Nothing;
}

}  // namespace acr::bots
