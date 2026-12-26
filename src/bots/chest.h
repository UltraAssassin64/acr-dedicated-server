#pragma once
// Chest Capture: three chests stand open on the map. The team that is hunted opens them by staying near one, the other team
// hunts them; after a round they swap. The host watches who is near, a thief's game sends nothing for it. Messages as
// recorded on 2026-12-26, times and distances from the game's settings.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace acr::bots {

constexpr uint32_t kClsChest = 27;
constexpr float kChestReach = 6;  // near enough to open it: 18 s alone, 15, 12 and 10 s for two, three and four

struct Chest {
  float at[3] = {0, 0, 0};
  bool open = false;               // there to be taken; false = emptied, until all three are and new ones come
  std::vector<uint32_t> thieves;   // player handles of who is at it
};
bool read_chest_create(const std::vector<uint8_t>& data, Chest* out);  // `data` follows the message's 13-byte header
bool read_chest(const std::vector<uint8_t>& ds2, Chest* chest);        // an update, without its header: changes what it names

// Which chest to go for: the nearest, but rather one that no teammate has. `mates`: how many are at or on the way to each.
// `now` = the one we are after, kept unless another is much better; -1 = none.
int choose_chest(const std::vector<float>& metres, const std::vector<int>& mates, int now);

}  // namespace acr::bots
