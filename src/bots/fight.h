#pragma once
// Bots attacking: the hit message, and how a bot notices the player hunting it.
#include <cstdint>
#include <vector>

namespace acr::bots {

struct Spot {
  float x = 0, y = 0, z = 0;
};

// M2All_WantsKill (RMC 40) on the attacker's player: a kill, or a stun of a pursuer. `fx, fy` is the way
// the victim faces; its game picks the animation from it and from the flags.
// `poison_s`: poisoned, so it dies that much later.
std::vector<uint8_t> hit_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx,
                              float fy, bool stun, bool in_spot = false, float poison_s = 0);
// The Animus Hack kills whoever it hits. Its flags can still say stun, when a target used it on its pursuer.
constexpr uint8_t kHitHack = 0x30, kHitHackSilent = 0x32;  // args[18]
// A ground finish: somebody else killed our target, and we stab the body. The host gives every hunter of the victim
// a contract for it that lasts 5 s.
constexpr uint8_t kHitFinish = 6;
// A shot with the hidden gun.
constexpr uint8_t kHitShot = 0x25;
std::vector<uint8_t> shot_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy);
// A kill from above: the attacker jumps down onto its victim.
constexpr uint8_t kHitDrop = 2;
// From a wall, onto somebody on a ledge or a beam next to it.
constexpr uint8_t kHitGrab = 0x16;
std::vector<uint8_t> grab_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy);
std::vector<uint8_t> charge_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy, bool stun);
std::vector<uint8_t> drop_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& victim_at, float fx, float fy);
std::vector<uint8_t> finish_args(uint32_t victim, float now_s, const Spot& attacker, const Spot& body, float fx, float fy);
// Where a body lies after a kill, and which way it faces there: the animation throws it 1.5 m on, away from the
// killer (seven of eight recorded bodies).
struct Body {
  Spot at;
  float fx = 1, fy = 0;
};
Body body_after(const std::vector<uint8_t>& wants_kill_args);
// The victim, facing (fx, fy), has its back to the attacker.
bool from_behind(const Spot& attacker, const Spot& victim_at, float fx, float fy);
// How long after the hit the victim drops: 0, or the delay of a poison.
float hit_delay(const std::vector<uint8_t>& wants_kill_args);

// One of the players a bot has a contract on.
struct TargetView {
  uint32_t player = 0;
  float metres = 1e4f;  // 1e4 = not in the world, as far as we know
  bool down = false;    // killed or stunned a moment ago
  bool real = false;    // not one of our bots
  int hunters = 0;      // other bots after it
};
// Whom to go after. In a team mode every hunter has a contract on each player of the other team: the bots share
// them out, stay with one for 45 to 75 s, then change. Elsewhere there is only one to pick. `old` is the target so
// far, `acting` that a hit on it is under way, `until` when it is time for another (kept by the caller).
uint32_t choose_target(const std::vector<TargetView>& all, uint32_t old, bool acting, uint64_t now, uint64_t* until, uint32_t* seed);

// m_BlendData alone in a NetPlayer ds2 update: 100100, then u32 (0 = not blended). False = another update.
bool read_blend(const std::vector<uint8_t>& ds2, bool* blended);
// m_BitField in a NetPlayer ds2 update, alone or with the chased player after it: 04 running, 80 ran in
// the last 3 s.
bool read_bit_field(const std::vector<uint8_t>& ds2, uint8_t* bits);

// What a bot can see of its pursuer at one moment.
struct Sighting {
  Spot at;
  bool in_view = false;   // clear ground between, and near enough
  bool ahead = false;     // in front of the bot (behind it, a bot notices less)
  bool running = false;   // the game's own flag
  bool blended = false;   // in a blend group or spot
  bool off_ground = false;  // climbing, jumping, on a roof
  bool anybody = false;     // Assassinate: every player may be a target, so one close by and not blended is found out in time
};

// How sure a bot is that someone is its pursuer, 0..1. It rises while the pursuer does what no civilian
// does (runs, climbs, turns about, follows closely) in view, and falls while it is blended, walks calmly
// or is out of sight.
class Suspicion {
 public:
  void see(const Sighting& s, const Spot& me, float dt);
  void chased() { level_ = 1; }  // an open chase: no doubt left
  void reset() { *this = Suspicion(); }
  float level() const { return level_; }

 private:
  float level_ = 0;
  Spot last_;
  bool seen_ = false;
  float window_ = 0;            // seconds since last_
  float speed_ = 0;             // m/s
  float hx_ = 0, hy_ = 0;       // heading
  float turning_ = 0;           // sharp turns lately, fades
  float following_ = 0;         // seconds spent coming straight at us
};

// Assassinate: nobody is told a target. A player picks one by its behaviour, looks at it for a moment and has it locked, which
// makes it the contract. Times as recorded on 2026-12-26.
class TargetLock {
 public:
  struct View {
    uint32_t player;
    float sure;    // Suspicion::level()
    float metres;
    bool in_view;
  };
  enum class Say { Nothing, Look, Seen, Locked, LetGo, Free };  // what to tell the others, see Peer::lock_tick
  // Call often. `free`: we may start a lock now.
  Say step(uint64_t now, const std::vector<View>& all, bool free);
  uint32_t target() const { return target_; }      // looked at or locked
  uint32_t locked() const { return step_ == 3 ? target_ : 0; }
  void reset() { *this = TargetLock(); }

 private:
  uint32_t target_ = 0;
  int step_ = 0;  // 1 looks, 2 seen, 3 locked, 4 letting go
  uint64_t at_ = 0, seen_at_ = 0, next_ = 0;
};
constexpr uint32_t kModeEscort = 7, kModeCorruption = 16;
// Chest Capture, Escort, Manhunt, Artifact Assault: a team comes before the character.
inline bool team_match(uint32_t mode) { return mode == 2 || mode == kModeEscort || mode == 12 || mode == 14; }
constexpr uint32_t kModeDeathmatch = 9, kModeEasyDeathmatch = 1;  // Wanted without a compass, on a part of the map
constexpr uint32_t kModeAssassinate = 6;   // idGameMode
constexpr uint32_t kModeArtifact = 14;    // Artifact Assault
constexpr uint32_t kModeSteal = 15;
// Which rule the host picks a spawn point by, as the Deck asked in each mode on 2026-12-26 (0 = not recorded). A rule of another
// mode can put a team beside the enemy's artifact.
constexpr uint32_t spawn_rule(uint32_t mode, bool after_death) {
  switch (mode) {
    case kModeArtifact: return after_death ? 0x12 : 0x0f;
    case kModeSteal: return after_death ? 0x0b : 0x0c;
    case kModeAssassinate: return after_death ? 0x0b : 0;
    case kModeDeathmatch:
    case kModeEasyDeathmatch: return 5;
  }
  return 0;
}
constexpr float kLockMax = 15;             // recorded locks were from up to 15 m
constexpr uint64_t kLockLostMs = 5060;     // out of sight for so long: the lock is gone

}  // namespace acr::bots
