#pragma once
#include <string>
#include <vector>

#include "bots/nav.h"

namespace acr::bots {

// A spot of the test tour (`tp tests`): a move that bots can't make yet, because nobody was recorded making it.
struct TestSpot {
  std::string move, todo;  // what it is, and what the player should do there
  float at[3];             // the object
  float ground[3];         // the street below it
  float roof[3];           // where to start from up there
  bool has_roof = false;
};

// Ground at the height of p, a few steps from it, from where nothing solid is in the way.
bool roof_near(const NavMap& map, const float* p, float* out, float* score = nullptr);
// The best spots of this map, the same ones in the same order every time.
std::vector<TestSpot> test_spots(NavMap& map);

}  // namespace acr::bots
