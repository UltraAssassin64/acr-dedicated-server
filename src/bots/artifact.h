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
constexpr uint64_t kArtifactBackMs = 15000;        // a dropped one can't be taken for so long
constexpr uint64_t kArtifactScoredMs = 3000;       // nor one that was brought home

struct Artifact {
  uint32_t holder = 0;                             // player handle
  float taken_at = -1;                             // session time
  float home[3] = {0, 0, 0};
  bool scored = false;
};
bool read_artifact_create(const std::vector<uint8_t>& data, Artifact* out);  // `data` follows the message's 13-byte header
bool read_artifact(const std::vector<uint8_t>& ds2, Artifact* out);          // an update, without its header

std::vector<uint8_t> artifact_take_args(uint32_t player, const float* at, float now_s);  // RMC 156, to all
std::vector<uint8_t> artifact_score_args(uint32_t player, float now_s);                  // RMC 159, to the host; dropping it (158) has none

enum class ArtifactJob { None, Bring, Steal, Escort, Guard };
struct ArtifactView {
  bool carrying = false;       // we have theirs
  uint32_t friend_carrying = 0;
  bool free = false;           // theirs can be taken now
  int place = 0, mates = 0;    // our number among the team's players, and how many there are
};
// What to do when nobody is there to hunt: half of a team steals, the other half stays by its own artifact.
ArtifactJob artifact_job(const ArtifactView& v);

}  // namespace acr::bots
