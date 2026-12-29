#pragma once
// Climbs, roof jumps and drops, learned from players. A climb is a run of S2C_TransitionToLedgeClimb messages
// (RMC 22: {u64 session ms, f32 time of the last hit, u8 number, climb data}) between S2C_Transition ones, with
// NetPos all along. The climb data starts with a u32 that names the move (the same one on three buildings of a
// recording), then the point the hands go to and the ledge's outline in world coordinates: nothing in it belongs
// to one match. Bots repeat what a player did, from the moment it left the ground until it is back, with their
// own times and numbers.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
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

// Leaves out what a player did on the roofs without getting anywhere: rounds back to a place they had been, and
// bends where one can walk straight (straight(a, b): there is ground all along).
void tidy_climb(LearnedClimb* c, const std::function<bool(const float*, const float*)>& straight);

// It leads somewhere, without hanging about: players also try walls they can't get up, or wait on them, and a bot
// that repeats that looks stuck.
bool worth_climbing(const LearnedClimb& c);

constexpr uint32_t kMaxClimbMs = 150000;

// A climb as text, one line per step, and back. read_climbs skips climbs that don't make sense.
std::string climb_text(const LearnedClimb& c);
std::vector<LearnedClimb> read_climbs(const std::string& text);

}  // namespace acr::bots
