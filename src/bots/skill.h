#pragma once
// How good and how willing bots are: one dial from 0 to 100 per behaviour, with three ready-made sets.
// ini: bot_difficulty = normal, or a set and some dials: hard hide=20. Server window: bot difficulty ...
#include <string>
#include <vector>

namespace acr::bots {

struct Skill {
  int breakers = 50;  // chased: how often it runs for a chase breaker
  int climbs = 50;    // how often it takes a climb it knows, on a stroll or chased
  int hide = 30;      // chased: how often it runs for a hiding spot, to jump in out of sight
  int check = 50;     // how often it looks into a hiding spot where its target or pursuer may be
  int notice = 50;    // how fast it notices a pursuer: 0 not at all, 50 as recorded so far, 100 twice as fast
  int abilities = 50; // how often it uses an ability when there is a use for it (0 = never)
  int stealth = 50;   // on the hunt: how often it takes care not to run or rush in its target's view (50 = always)
  int reaction = 50;  // how fast it hits when it can: 0 slow (1.3-3.5 s to kill), 100 quick (0.3-0.7 s)

  // What to multiply the reaction time with.
  float delay() const { return reaction < 50 ? 2.5f - 0.03f * float(reaction) : 1.5f - 0.01f * float(reaction); }
};

// Applies "easy", "normal", "hard" and "dial=0..100" (or "dial 0..100") to `s`, left to right. False, with
// `s` unchanged and the reason in `error`, for anything else.
bool set_skill(const std::string& text, Skill* s, std::string* error);
std::string skill_text(const Skill& s);  // "breakers=50 climbs=50 ..."
// The dials by name, in the order the game's BOTS pages show them (kPageDials in client/injector/profile.cpp).
struct DialValue {
  const char* name;
  int Skill::*value;
};
const std::vector<DialValue>& page_dials();
int skill_level(const Skill& s);  // 0 easy, 1 normal, 2 hard, 3 dials of its own

}  // namespace acr::bots
