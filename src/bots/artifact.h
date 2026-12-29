#pragma once
// Artifact Assault: each team has an artifact at home in its circle. Taking the enemy's to one's own circle scores.
// Without it, a player hunts on its own side of the map and is hunted on the other. Who carries one is every enemy's
// target everywhere, until it is killed or home. Messages as recorded on 2026-12-26.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace acr::bots {

constexpr uint32_t kClsArtifact = 45;
constexpr float kArtifactReach = 4.9f;             // to take it, and to score: 5 m in the game's settings
constexpr float kArtifactJam = 25;                 // this close to its own artifact a player's compass shows nothing useful
constexpr uint64_t kArtifactScoredMs = 3000;       // one that was brought home can't be taken for so long

struct Artifact {
  uint32_t holder = 0;                             // player handle
  float taken_at = -1;                             // session time
  float at[3] = {0, 0, 0};                         // its home, or where it lies on the ground
  bool scored = false;
  // Its carrier died by a shot or by poison: it lies there until a defender's touch sends it home. After any other kill it is home at once.
  bool dropped() const { return !holder && !scored && taken_at >= 0; }
};
bool read_artifact_create(const std::vector<uint8_t>& data, Artifact* out);  // `data` follows the message's 13-byte header
bool read_artifact(const std::vector<uint8_t>& ds2, Artifact* out);          // an update, without its header

std::vector<uint8_t> artifact_take_args(uint32_t player, const float* at, float now_s);  // RMC 156, to all
std::vector<uint8_t> artifact_score_args(uint32_t player, float now_s);                  // RMC 159, to the host; 160 (sends it home) has the same
std::vector<uint8_t> artifact_drop_args(uint32_t player, const float* at);                 // RMC 157; killed from close by it is 158, without any

enum class ArtifactJob { None, Bring, Steal, Escort, Guard, Return };
struct ArtifactView {
  bool carrying = false;       // we have theirs
  uint32_t friend_carrying = 0;
  bool free = false;           // theirs can be taken now
  bool dropped = false;        // ours lies somewhere
  bool dropped_near = false;   // close enough for a thief to turn back for it
  bool friend_near = false;  // the mate who carries is nearly here
  int place = 0, mates = 0;    // our number among the team's players, and how many there are
};
// What to do when nobody is there to hunt: half of a team steals, the other half stays by its own artifact
// and sends it home when it was dropped.
ArtifactJob artifact_job(const ArtifactView& v);

// Steal the Artifact: one artifact for everybody, and all hunt who has it. A kill from close by hands it to the killer; shot or
// poisoned, or when it leaves the match, its carrier drops it. The host keeps this in its game info. Where it starts isn't told:
// its number is that of an object of the map file.
struct Prize {
  uint32_t id = 0;
  uint32_t holder = 0;  // 0: on the ground, at `at`
  bool by_kill = false;
  float at[3] = {0, 0, 0};
  float since = 0;
};
bool read_prize(const std::vector<uint8_t>& ds2, Prize* out);
constexpr float kPrizeReach = 2;           // taken from 1 to 2.5 m
constexpr uint64_t kPrizeEveryMs = 5030;   // points for holding it
std::vector<uint8_t> prize_take_args(uint32_t id, uint32_t player, const float* at);        // RMC 72, to the host
std::vector<uint8_t> survivor_args(uint32_t player, float now_s);  // Corruption: 5 s more without being corrupted
std::vector<uint8_t> prize_taken_args(uint32_t player, float now_s);                        // RMC 75, to all
std::vector<uint8_t> prize_held_args(uint32_t player, float now_s, float held_s, int n);    // RMC 76, to all; n from 0

}  // namespace acr::bots
