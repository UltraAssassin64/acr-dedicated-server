#include "bots/chase.h"

#include <algorithm>
#include <cmath>

namespace acr::bots {

void Drift::see(const float* at, uint64_t now) {
  if (at_ && now <= at_) return;
  float dt = float(now - at_) / 1000.0f, dx = at[0] - x_, dy = at[1] - y_;
  if (at_ && dt < 0.09f) return;  // too short to tell
  if (!at_ || dt > 1.5f || std::hypot(dx, dy) > 12 * dt + 1) {
    vx_ = vy_ = 0;  // first seen, or somewhere else at once
  } else {
    float f = std::min(1.0f, dt / 0.4f);  // half a second of steps, so a turn is noticed soon
    vx_ += (dx / dt - vx_) * f, vy_ += (dy / dt - vy_) * f;
  }
  x_ = at[0], y_ = at[1], at_ = now;
}

float Drift::pace() const { return std::hypot(vx_, vy_); }

std::vector<Ahead> run_ahead(const NavGraph* g, const float* p, float vx, float vy, float metres) {
  std::vector<Ahead> out;
  const float v = std::hypot(vx, vy);
  if (!g || v < 0.1f) return out;
  int t = nav_locate(g, p[0], p[1], p[2], 1.5f, true);
  if (t < 0) return out;
  float at[3] = {p[0], p[1], nav_height_in(g, t, p[0], p[1])}, ux = vx / v, uy = vy / v, gone = 0;
  constexpr float kStep = 3;
  while (gone < metres) {
    // Straight on if that is open, else the open side that turns off least; a long view beats a short one a little.
    float best = 1e9f, next[3] = {0, 0, 0}, dx = 0, dy = 0;
    for (float turn : {0.0f, 0.35f, -0.35f, 0.7f, -0.7f, 1.05f, -1.05f, 1.4f, -1.4f, 1.75f, -1.75f}) {
      float c = std::cos(turn), s = std::sin(turn), x = ux * c - uy * s, y = ux * s + uy * c;
      auto reaches = [&](float r, float* q) {
        for (float dz : {0.0f, 0.6f, -0.6f, 1.2f, -1.2f}) {
          q[0] = at[0] + x * r, q[1] = at[1] + y * r;
          int n = nav_locate(g, q[0], q[1], at[2] + dz, 0.6f, false);
          if (n < 0) continue;
          q[2] = nav_height_in(g, n, q[0], q[1]);
          if (nav_walkable(g, at, q)) return true;
        }
        return false;
      };
      float q[3], far[3];
      if (!reaches(kStep, q)) continue;
      float cost = std::fabs(turn) + (reaches(2.5f * kStep, far) ? 0 : 0.5f);
      if (cost < best) best = cost, std::copy(q, q + 3, next), dx = x, dy = y;
      if (cost == 0) break;
    }
    if (best > 1e8f) break;
    std::copy(next, next + 3, at);
    ux = dx, uy = dy, gone += kStep;
    out.push_back({{at[0], at[1], at[2]}, gone});
  }
  return out;
}

int meet_at(const std::vector<Ahead>& ahead, float its_pace, float our_pace, const std::function<float(const float*)>& way) {
  if (its_pace < 0.5f || our_pace < 0.5f) return -1;
  for (size_t i = 0; i < ahead.size(); i++) {
    float m = way(ahead[i].at.data());
    if (m >= 0 && m / our_pace < ahead[i].metres / its_pace + 0.2f) return int(i);
  }
  return -1;
}

}  // namespace acr::bots
