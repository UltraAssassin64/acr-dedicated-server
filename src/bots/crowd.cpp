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
  if (it == all_.end()) return false;
  *out = guess(it->second, now);
  return true;
}

uint32_t Crowd::nearest(float x, float y, float r, uint64_t now) const {
  uint32_t best = 0;
  for (auto& [id, o] : all_) {
    Passer p = guess(o, now);
    if (float d = std::hypot(p.x - x, p.y - y); d <= r) r = d, best = id;
  }
  return best;
}

std::vector<Passer> Crowd::near_to(float x, float y, float r, uint64_t now) const {
  std::vector<Passer> out;
  for (auto& [id, o] : all_) {
    Passer p = guess(o, now);
    if (std::hypot(p.x - x, p.y - y) <= r) out.push_back(p);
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
