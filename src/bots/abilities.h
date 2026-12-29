#pragma once
// Abilities in the peer messages, as recorded between two real players: throwing knives, smoke bombs,
// firecrackers, tripwire bombs, Disguise, Closure, Morph, Teleport, Mute and the Hidden Gun. Who uses one tells the host (RMC 129), then announces what it does: a cloud is an object of its own
// (class 29) and each game works out by itself whether its player stands in it; knives name their victim.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "bots/fight.h"

namespace acr::bots {

enum : uint32_t {
  kAbilityBodyguard = 156733800u,
  kAbilityClosure = 2308572797u,
  kAbilityTeleport = 2308572798u,
  kAbilityTripwire = 2308572799u,
  kAbilityDecoy = 2364408404u,
  kAbilityDisguise = 2364408405u,
  kAbilityFirecrackers = 2364408410u,
  kAbilityGun = 2364408411u,
  kAbilityMorph = 2364408414u,
  kAbilityPoison = 2364408417u,
  kAbilityCharge = 2364408419u,
  kAbilityMute = 2364408423u,
  kAbilitySmoke = 2364408427u,
  kAbilityKnives = 2364408432u,
  // Streaks are switched on and off like abilities.
  kStreakTracker = 2351491837u,
  kStreakLuckyShot = 2308572795u,
  kStreakCooldowns = 3359707201u,
  kStreakThreeKills = 3828100794u,
  kStreakFiveKills = 3828100792u,
};

// The values of one ability at one crafting level (0 = as unlocked, 1 and 2 = crafted).
struct AbilityInfo {
  uint32_t id;
  const char* name;
  int level;              // a player unlocks it at this level
  float cooldown;         // s
  float seconds;          // how long it works; Teleport: how long the user stands still first
  float strength;         // knives: speed left in %; clouds, Closure, Morph: radius of the full effect; poison, Teleport, gun: reach
  uint64_t on_ms;         // from the "on" message to the "off" one
  uint64_t cloud_ms;      // how long its object exists; 0 = has none. A tripwire bomb: once it went off
};
const AbilityInfo* ability_info(uint32_t id, int craft = 0);  // null = one bots can't use

// The server's rules for it, as the players' games have them; -1 = as standard.
void ability_rule(uint32_t id, int craft, float cooldown, float seconds, float strength);

// A bot's ability set for one match, as a player would build it in the menus.
struct Loadout {
  const char* name;
  uint32_t abilities[2];  // 0 = that slot is still locked, or empty
  uint32_t suits = 3;     // kinds of game mode it is best in: bit 0 = everyone for themselves, bit 1 = teams
  bool resilient = false; // with the Resilience perk, from kResilienceLevel on
};
// One that a player of this level could have, picked by `seed` and rather not one of `taken`. `level` 0 = not known.
// In a mode of a known kind (see mode_kind) most bots take a set that suits it, some another one.
// Never null: below the first unlock it is an empty set.
const Loadout* pick_loadout(int level, uint32_t seed, const std::vector<const Loadout*>& taken, uint32_t kind = 0);
// The kind (as in Loadout::suits) of a game mode, by the id the session settings give (117). 0 = not known.
uint32_t mode_kind(uint32_t mode);
const Loadout* find_loadout(const std::string& name);  // by name in any case, or its first letters; null = none
std::string loadout_names();
// The sets by number from 1, as the game's BOTS pages count them (kSets in client/menu/levels.as). 0 = none, null.
int loadout_number(const Loadout* set);
const Loadout* loadout_at(int number);
int loadout_count();
// Crafting opens at level 30.
int craft_level(int level);
// Bots play up to 10 levels above the average real player of the match, so beginners don't meet the best sets.
int playing_level(int bot_level, int players_level);

// What only some abilities carry in their "on" message.
struct AbilityUse {
  uint32_t target = 0;             // knives
  float now_s = 0;                 // Closure, Mute: session time
  std::vector<uint32_t> breakers;  // Closure: ids of the chase breakers it shuts
  std::vector<uint32_t> players;   // Mute: whom it hits
  uint32_t npc = 0;                // Decoy, Bodyguard: the civilian
};
// What the user of a decoy or a bodyguard sends to the civilian that is to run for it or to guard it (RMC 63, then
// 20): against whom.
std::vector<uint8_t> civilian_args(uint32_t ability);
std::vector<uint8_t> decoy_args(uint32_t ability, uint32_t user, uint32_t from);
// The first move of a charge, in this direction.
std::vector<uint8_t> charge_state(float fx, float fy);
// R2M_AbilityActivation (RMC 129).
std::vector<uint8_t> ability_args(uint32_t id, bool on, uint32_t user, const AbilityUse& use = {}, int craft = 0);

// A player's kill streak and loss streak, as recorded: the bonus of a streak of five kills comes on with the fourth success
// (a stun is one too) and is spent by the next kill or lost with a death; a loss streak comes on with the fifth failure since
// the last kill (killed, stunned, target lost, kill called off) and stays until a kill.
struct Streaks {
  enum Event { Kill, Stun, Fail, Death };
  uint32_t loss = 0, kills = 0;  // which ones they have; 0 = none unlocked
  int lost = 0, won = 0;
  bool loss_on = false, kills_on = false;
  std::vector<std::pair<uint32_t, bool>> count(Event e);  // what is switched on or off by it
};
Streaks pick_streaks(int level, uint32_t seed);  // level 0 = not known

// The host's list of what is switched on right now, perks too (ds2 of the ability manager, without its header).
struct ActiveAbility {
  uint32_t id = 0, user = 0;
  uint32_t npc = 0;                // Decoy
  std::vector<uint32_t> breakers;  // Closure
  std::vector<uint32_t> players;   // Mute: whom it hits
  float seconds = 0, radius = 0, at = 0;  // Mute: how long, how far, and the session time it began
};
bool read_active_abilities(const std::vector<uint8_t>& ds2, std::vector<ActiveAbility>* out);  // false: not such a list

// A smoke bomb, firecrackers or a tripwire bomb on the ground.
struct Cloud {
  uint8_t kind = 1;  // 1 smoke, 3 firecrackers, 5 tripwire bomb
  Spot at;
  uint32_t user = 0;
  float radius = 3.2f, inner = 3.2f, seconds = 3.0f, slow = 0, delay = 0.65f;  // tripwire: inner = who sets it off
  // When it was thrown: session time in ms, low 16 bits (0 for firecrackers). Every game takes the time since then
  // off the delay. Without it the delay is over at once, and the game never shows the cloud.
  uint16_t thrown_ms = 0;
};
constexpr uint8_t kSmokeCloud = 1, kFirecrackerCloud = 3, kTripwireCloud = 5;
Cloud make_cloud(uint32_t ability, const Spot& at, uint32_t user, int craft = 0, float now_s = 0);
std::vector<uint8_t> cloud_data(const Cloud& c);                       // the create message, after its master and flag
bool read_cloud(const std::vector<uint8_t>& data, Cloud* c);  // false: something else

std::vector<uint8_t> knife_hit_args(uint32_t user, int craft = 0);  // RMC 30, to the victim's player
std::vector<uint8_t> knife_slow_args(uint32_t user);   // RMC 31, from the victim's game; 0 = over
// RMC 128, on the user's sound object.
std::vector<uint8_t> ability_sound_args(uint16_t sound, uint32_t at);
constexpr uint16_t kGunSound = 4, kKnifeSound = 7, kChargeSound = 8, kChargeOverSound = 9, kClosureSound = 14;
// The Resilience perk of who is hit makes these shorter by this part (the game's own settings).
constexpr int kResilienceLevel = 21;
constexpr float kResilienceSmoke = 0.2f, kResilienceFirecrackers = 0.2f, kResilienceTrap = 0.2f, kResilienceKnives = 0.35f, kResilienceMute = 0.165f;
constexpr float kMutedSpeed = 0.85f;  // of the usual one

// NetPlayer ds2 member 24, alone: stunned from `now_s` on by `user`'s smoke or tripwire bomb.
std::vector<uint8_t> smoke_stun_update(float now_s, float seconds, uint32_t user, uint8_t kind = kSmokeCloud);
// NetPlayer ds2 member 8, alone: the character a body shows from now on, in a disguise or back in its own.
std::vector<uint8_t> disguise_update(uint8_t character, bool on);

// State bytes of the S2C_Transitions that go with them.
std::vector<uint8_t> throw_state(uint32_t ability, uint32_t target, float dx, float dy, float dz);
std::vector<uint8_t> smoke_victim_state();
std::vector<uint8_t> gun_aim_state(uint32_t target);
std::vector<uint8_t> gun_shot_state(uint32_t target, const Spot& chest);
std::vector<uint8_t> gun_lost_state();  // called off before the shot, then put away
std::vector<uint8_t> gun_away_state();  // puts it away: 2 s after the shot

}  // namespace acr::bots
