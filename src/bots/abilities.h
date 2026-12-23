#pragma once
// Abilities in the peer messages: throwing knives, smoke bombs and firecrackers, as recorded between two real
// players. Who uses one tells the host (RMC 129), then announces what it does: a cloud is an object of its own
// (class 29) and each game works out by itself whether its player stands in it; knives name their victim.
#include <cstdint>
#include <string>
#include <vector>

#include "bots/fight.h"

namespace acr::bots {

enum : uint32_t {
  kAbilityFirecrackers = 2364408410u,
  kAbilitySmoke = 2364408427u,
  kAbilityKnives = 2364408432u,
};

// The values of one ability at one crafting level (0 = as unlocked, 1 and 2 = crafted).
struct AbilityInfo {
  uint32_t id;
  const char* name;
  int level;              // a player unlocks it at this level
  float cooldown;         // s
  float seconds;          // how long it works on its victims
  float strength;         // knives: speed left in %; clouds: radius of the full effect
  uint64_t on_ms;         // from the "on" message to the "off" one
  uint64_t cloud_ms;      // how long its object exists; 0 = has none
};
const AbilityInfo* ability_info(uint32_t id, int craft = 0);  // null = one bots can't use

// A bot's ability set for one match, as a player would build it in the menus.
struct Loadout {
  const char* name;
  uint32_t abilities[2];  // 0 = that slot is still locked, or empty
};
// One that a player of this level could have, picked by `seed` and rather not one of `taken`. `level` 0 = not known.
// Never null: below the first unlock it is an empty set.
const Loadout* pick_loadout(int level, uint32_t seed, const std::vector<const Loadout*>& taken);
const Loadout* find_loadout(const std::string& name);  // by name in any case, or its first letters; null = none
std::string loadout_names();
// Crafting opens at level 30.
int craft_level(int level);
// Bots play up to 10 levels above the average real player of the match, so beginners don't meet the best sets.
int playing_level(int bot_level, int players_level);

// R2M_AbilityActivation (RMC 129). `target` only matters for knives.
std::vector<uint8_t> ability_args(uint32_t id, bool on, uint32_t user, uint32_t target = 0, int craft = 0);

// A smoke bomb or firecrackers on the ground.
struct Cloud {
  uint8_t kind = 1;  // 1 smoke, 3 firecrackers
  Spot at;
  uint32_t user = 0;
  float radius = 3.2f, inner = 3.2f, seconds = 3.0f, slow = 0, delay = 0.65f;
};
constexpr uint8_t kSmokeCloud = 1, kFirecrackerCloud = 3;
Cloud make_cloud(uint32_t ability, const Spot& at, uint32_t user, int craft = 0);
std::vector<uint8_t> cloud_data(const Cloud& c);                       // the create message, after its master and flag
bool read_cloud(const std::vector<uint8_t>& data, Cloud* c);  // false: something else

std::vector<uint8_t> knife_hit_args(uint32_t user, int craft = 0);  // RMC 30, to the victim's player
std::vector<uint8_t> knife_slow_args(uint32_t user);   // RMC 31, from the victim's game; 0 = over
std::vector<uint8_t> knife_sound_args(uint32_t victim);  // RMC 128, on the user's sound object

// NetPlayer ds2 member 24, alone: stunned from `now_s` on by `user`'s smoke.
std::vector<uint8_t> smoke_stun_update(float now_s, float seconds, uint32_t user);

// State bytes of the S2C_Transitions that go with them.
std::vector<uint8_t> throw_state(uint32_t ability, uint32_t target, float dx, float dy, float dz);
std::vector<uint8_t> smoke_victim_state();

}  // namespace acr::bots
