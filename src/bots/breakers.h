#pragma once
// Chase breakers (gates and the like that close behind a runner) in the peer messages. Each is an object of
// class 39; whoever passes through sends OnTrigger (RMC 148) on it: {u32 own station index, u32 step,
// u32 id of the world, u32 id of the breaker, ref own player}. Step 0 = in the passage, 2 = out again, and
// 3 = close it. In the recordings all 5 runners sent the 3 and neither of the 2 walkers did.
#include <cstdint>
#include <string>
#include <vector>

namespace acr::bots {

constexpr uint32_t kClsBreaker = 39;
constexpr uint16_t kOnTrigger = 148;

struct Breaker {
  uint32_t id = 0, world = 0;  // both from the map file, the same in every match
  float x = 0, y = 0, z = 0;
  float wall[4] = {}, h = 0;   // the closed gate: x y of both ends, height; h = 0 when the map file didn't tell
  uint64_t closed_at = 0;      // when somebody closed it last
  uint32_t closed_by = 0;      // player handle
};

struct Trigger {
  uint32_t station = 0, step = 0, world = 0, id = 0, player = 0;
};
bool read_trigger(const std::vector<uint8_t>& args, Trigger& t);
std::vector<uint8_t> trigger_args(const Trigger& t);
// The breaker's id in the message that creates its object (0 = none).
uint32_t created_breaker(const std::vector<uint8_t>& create);

// The breakers whose place is known, shared by all bots. A game with our client reports them when its
// match loads, and maps read from the game's files list them (bot nav import). Without either, a bot learns a
// breaker when a player runs through it.
Breaker* find_breaker(uint32_t id);
void learn_breaker(const Breaker& b);
// "<id>,<x>,<y>,<z>;..." (ids in hex). Returns how many were read, -1 if the text is not such a list.
int learn_breakers(uint32_t world, const std::string& list);

}  // namespace acr::bots
