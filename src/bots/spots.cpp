#include "bots/spots.h"

#include <algorithm>
#include <cmath>

namespace acr::bots {

bool roof_near(const NavMap& map, const float* p, float* out, float* score) {
  const NavGraph* g = map.graph();
  if (!g) return false;
  float best = 1e9f;
  for (int t = 0; t < g->tris; t++) {
    const float* c = &g->c[size_t(t) * 3];
    float d = std::hypot(c[0] - p[0], c[1] - p[1]), dz = c[2] - p[2];
    if (d < 2 || d > 10 || dz < -2 || dz > 2.5f) continue;
    float s = std::fabs(d - 5) + 2 * std::fabs(dz);
    if (s >= best) continue;
    float from[3] = {c[0], c[1], c[2] + 1.5f}, to[3] = {p[0], p[1], p[2] + 1};
    if (map.blocked(from, to)) continue;
    best = s;
    std::copy(c, c + 3, out);
  }
  if (score) *score = best;
  return best < 1e9f;
}

std::vector<TestSpot> test_spots(NavMap& map) {
  static const struct {
    const char *kind, *move;
    size_t most;
    bool high;  // starts from a roof
    std::vector<const char*> todo;
  } kTests[] = {
      {"lantern", "corner lantern", 1, true, {"run into it without any extra button: it takes you round the corner",
                                              "run into it with Shove/Stun held: it takes you further, in a longer jump"}},
      {"leap", "leap of faith", 2, true, {"run along the beam and jump into the hay below"}},
      {"rope", "rope", 2, true, {"walk over the rope to the other side, then run back over it"}},
      {"pole", "swing pole", 2, true, {"jump to the pole, swing and let go forwards"}},
      {"ladder", "ladder", 1, false, {"climb up the ladder, then down again"}},
      {"highlift", "high lift", 1, false, {"ride the lift up"}},
  };
  std::vector<TestSpot> out;
  for (auto& test : kTests) {
    auto kind = map.spots().find(test.kind);
    if (kind == map.spots().end()) continue;
    std::vector<std::pair<float, TestSpot>> found;
    for (auto& p : kind->second) {
      TestSpot s;
      s.move = test.move;
      s.at[0] = p.x, s.at[1] = p.y, s.at[2] = p.z;
      if (!map.nearest_main(p.x, p.y, p.z, s.ground)) continue;
      float off = std::hypot(s.ground[0] - p.x, s.ground[1] - p.y);
      if (off > 12) continue;  // scenery outside the streets
      float score = 0;
      if (test.high) s.has_roof = roof_near(map, s.at, s.roof, &score);
      if (test.high && !s.has_roof) score = 20;
      score += off;
      if (test.kind == std::string("leap")) {
        float hay = 30;
        for (auto& h : map.hay())
          if (h.z < p.z - 4) hay = std::min(hay, float(std::hypot(h.x - p.x, h.y - p.y)));
        score += hay > 11 ? 30 : std::fabs(hay - 6);
      }
      found.push_back({score, s});
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < found.size() && i < test.most; i++)
      for (const char* todo : test.todo) {
        found[i].second.todo = todo;
        out.push_back(found[i].second);
      }
  }
  return out;
}

}  // namespace acr::bots
