#pragma once
// Climbs, roof jumps and drops, learned from players. A climb is a run of S2C_TransitionToLedgeClimb messages
// (RMC 22: {u64 session ms, f32 time of the last hit, u8 number, climb data}) between S2C_Transition ones, with
// NetPos all along. The climb data names the ledges by the game's own ids, so bots can't make one up: they repeat
// what a player did, from the moment it left the ground until it is back, with their own times and numbers.
#include <cstdint>
#include <memory>
#include <vector>

namespace acr::bots {

struct ClimbStep {
  uint32_t ms = 0;      // since the start
  uint16_t method = 0;  // 0 = a position, else the message (21, 22 or 41)
  bool ground = false;  // a position on foot (a roof), not on a wall or in the air
  float x = 0, y = 0, z = 0;
  std::vector<uint8_t> args;
};

struct LearnedClimb {
  float from[3] = {0, 0, 0}, to[3] = {0, 0, 0}, top = 0;
  std::vector<ClimbStep> steps;
  uint32_t ms() const { return steps.empty() ? 0 : steps.back().ms; }
};

// Follows one player.
class ClimbWatch {
 public:
  void on_message(uint64_t now, uint16_t method, const std::vector<uint8_t>& args);
  // street: on the walkable part bots can start from and go on from. True when a climb is complete.
  bool on_position(uint64_t now, float x, float y, float z, bool street, LearnedClimb* out);
  void forget() { active_ = false; }

 private:
  bool active_ = false, air_ = false, street_ = false;
  uint64_t start_ = 0, last_at_ = 0;
  float x_ = 0, y_ = 0, z_ = 0;
  LearnedClimb c_;
  std::vector<uint8_t> up_;  // a 41 just before the start
  uint64_t up_at_ = 0;
};

constexpr uint32_t kMaxClimbMs = 150000;

}  // namespace acr::bots
