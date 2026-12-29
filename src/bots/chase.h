#pragma once
// Where somebody who runs will be in a moment, and where to meet them: players cut a runner off instead of following it.
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include "bots/navgraph.h"

namespace acr::bots {

// How fast a player moves and where to, from the places its game tells.
class Drift {
 public:
  void see(const float* at, uint64_t now);
  bool known(uint64_t now) const { return at_ && now - at_ < 1500; }
  float vx() const { return vx_; }
  float vy() const { return vy_; }
  float pace() const;

 private:
  float x_ = 0, y_ = 0, vx_ = 0, vy_ = 0;
  uint64_t at_ = 0;
};

struct Ahead {
  std::array<float, 3> at;
  float metres;  // the runner's way there
};
// The way somebody at p who runs along (vx, vy) probably takes: straight on, and where that ends along the side that
// turns off least. A place about every 3 metres, none past a dead end.
std::vector<Ahead> run_ahead(const NavGraph* g, const float* p, float vx, float vy, float metres);

// The first of those places we reach before the runner: way(place) = our metres to it, negative if there is no way.
// -1 = none: follow it.
int meet_at(const std::vector<Ahead>& ahead, float its_pace, float our_pace, const std::function<float(const float*)>& way);

}  // namespace acr::bots
