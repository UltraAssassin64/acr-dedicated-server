#include "bots/crowd.h"

#include <algorithm>
#include <cmath>

namespace acr::bots {

bool read_npc_place(const uint8_t* d, size_t n, float* x, float* y, float* speed) {
  if (n < 6 || d[0] >> 2 != 0x27) return false;
  uint8_t b[5];
  for (int i = 0; i < 5; i++) b[i] = uint8_t(d[i] << 6 | d[i + 1] >> 2);
  *speed = float(b[0]) / 40;
  *x = float(int16_t(b[1] | b[2] << 8)) / 100;
  *y = float(int16_t(b[3] | b[4] << 8)) / 100;
  return true;
}

std::vector<uint8_t> npc_place(float x, float y, float speed) {
  const uint16_t sx = uint16_t(int16_t(std::lround(x * 100))), sy = uint16_t(int16_t(std::lround(y * 100)));
  uint64_t v = 0x27;
  for (uint8_t b : {uint8_t(std::lround(std::min(speed, 6.0f) * 40)), uint8_t(sx), uint8_t(sx >> 8), uint8_t(sy), uint8_t(sy >> 8)}) v = v << 8 | b;
  v <<= 2;
  std::vector<uint8_t> out;
  for (int i = 5; i >= 0; i--) out.push_back(uint8_t(v >> (8 * i)));
  return out;
}

bool Crowd::told(uint32_t npc, Told* out) const {
  auto it = all_.find(npc);
  if (it == all_.end() || !it->second.at) return false;
  const One& o = it->second;
  *out = {o.x, o.y, o.speed, o.dx, o.dy, o.at};
  return true;
}

bool read_npc_group(const uint8_t* d, size_t n, uint32_t* group) {
  if (n < 6 || d[0] >> 2 != 0x26) return false;
  *group = uint32_t(d[1] & 15) << 28 | uint32_t(d[2]) << 20 | uint32_t(d[3]) << 12 | uint32_t(d[4]) << 4 | d[5] >> 4;
  return true;
}

std::vector<uint8_t> blend_update(uint32_t group, bool blended) {
  return {uint8_t(0x90 | group >> 30), uint8_t(group >> 22), uint8_t(group >> 14), uint8_t(group >> 6), uint8_t(group << 2 | (blended ? 2 : 0))};
}

uint32_t Crowd::group_at(float x, float y, float r, uint64_t now) const {
  const uint32_t npc = nearest(x, y, r, now);
  if (!npc) return 0;
  const uint32_t group = all_.at(npc).group;
  if (!group) return 0;
  for (auto& [id, o] : all_) {
    Passer p = guess(o, now);
    if (id != npc && o.at && o.group == group && std::hypot(p.x - x, p.y - y) < 4) return group;
  }
  return 0;
}

void Crowd::on_place(uint32_t npc, const uint8_t* d, size_t n, uint64_t now, bool created) {
  float x, y, speed;
  if (!read_npc_place(d, n, &x, &y, &speed)) return;
  One& o = all_[npc];
  float dx = x - o.x, dy = y - o.y, l = std::hypot(dx, dy);
  if (created || !o.at || l > 12) o.dx = o.dy = 0;
  else if (l > 0.05f) o.dx = dx / l, o.dy = dy / l;
  o.x = x, o.y = y, o.speed = speed, o.at = now;
}

Passer Crowd::guess(const One& o, uint64_t now) {
  constexpr float kAhead = 1.5f, kKnown = 2.5f;  // s after its last place it is taken to have stopped
  Passer p{o.x, o.y, 0, 0};
  if (o.speed > 0.2f && (o.dx != 0 || o.dy != 0)) {
    float t = float(now - o.at) / 1000, s = o.speed * std::min(t, kKnown) - kAhead;
    p.x += o.dx * s, p.y += o.dy * s;
    if (t < kKnown) p.vx = o.dx * o.speed, p.vy = o.dy * o.speed;
  }
  return p;
}

bool Crowd::find(uint32_t npc, uint64_t now, Passer* out) const {
  auto it = all_.find(npc);
  if (it == all_.end() || !it->second.at) return false;
  *out = guess(it->second, now);
  return true;
}

uint32_t Crowd::nearest(float x, float y, float r, uint64_t now) const {
  uint32_t best = 0;
  for (auto& [id, o] : all_) {
    if (!o.at) continue;  // place not told yet
    Passer p = guess(o, now);
    if (float d = std::hypot(p.x - x, p.y - y); d <= r) r = d, best = id;
  }
  return best;
}

std::vector<Passer> Crowd::near_to(float x, float y, float r, uint64_t now) const {
  std::vector<Passer> out;
  for (auto& [id, o] : all_) {
    if (!o.at) continue;
    Passer p = guess(o, now);
    if (std::hypot(p.x - x, p.y - y) <= r) out.push_back(p);
  }
  return out;
}

std::vector<Crowd::Group> Crowd::groups(float x, float y, float r, uint64_t now) const {
  std::vector<Passer> all = near_to(x, y, r + 4, now);
  std::vector<char> used(all.size(), 0);
  std::vector<Group> out;
  for (size_t i = 0; i < all.size(); i++) {
    if (used[i] || std::hypot(all[i].x - x, all[i].y - y) > r) continue;
    std::vector<size_t> in{i};
    used[i] = 1;
    for (size_t k = 0; k < in.size(); k++)
      for (size_t j = 0; j < all.size(); j++) {
        const Passer &a = all[in[k]], &b = all[j];
        const float va = std::hypot(a.vx, a.vy), vb = std::hypot(b.vx, b.vy);
        if (used[j] || std::hypot(a.x - b.x, a.y - b.y) > 2.2f || (va > 0.3f) != (vb > 0.3f) || (va > 0.3f && a.vx * b.vx + a.vy * b.vy < 0.7f * va * vb)) continue;
        used[j] = 1, in.push_back(j);
      }
    if (in.size() < 3) continue;
    Group g;
    for (size_t k : in) g.who.push_back(all[k]), g.x += all[k].x, g.y += all[k].y, g.vx += all[k].vx, g.vy += all[k].vy;
    const float n = float(in.size());
    g.x /= n, g.y /= n, g.vx /= n, g.vy /= n;
    out.push_back(std::move(g));
  }
  return out;
}

bool first_bump(const float* me, const float* way, size_t points, float pace, float look, const std::vector<Passer>& who, Bump* out) {
  if (who.empty() || !points || pace < 0.1f) return false;
  float x = me[0], y = me[1], gone = 0;
  for (size_t i = 0; i < points && gone < look; i++) {
    float dx = way[i * 3] - x, dy = way[i * 3 + 1] - y, l = std::hypot(dx, dy);
    if (l < 0.01f) continue;
    dx /= l, dy /= l;
    for (float s = 0.2f; s < l + 0.2f && gone + s < look; s += 0.2f) {
      float px = x + dx * std::min(s, l), py = y + dy * std::min(s, l), t = (gone + s) / pace;
      for (auto& p : who) {
        float ox = p.x + p.vx * t, oy = p.y + p.vy * t;
        if (std::hypot(ox - px, oy - py) >= kPassRoom) continue;
        // Somebody we already touch: only a matter when we walk further into them.
        if (std::hypot(p.x - me[0], p.y - me[1]) < kPassRoom && (p.x - me[0]) * dx + (p.y - me[1]) * dy < 0.2f) continue;
        *out = {gone + std::min(s, l), px, py, dx, dy, {ox, oy, p.vx, p.vy}};
        return true;
      }
    }
    gone += l;
    x = way[i * 3], y = way[i * 3 + 1];
  }
  return false;
}

}  // namespace acr::bots
