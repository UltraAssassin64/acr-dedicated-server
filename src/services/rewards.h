#pragma once
#include <cstdint>
#include <string>

namespace acr {

// What the server does with the XP or credits a match earned, after the game has worked them out.
// ini: xp_bonus = 2 min=100 max=5000. Server window: bonus xp 2 min 100 max 5000
struct RewardRule {
  double times = 1;
  uint32_t min = 0, max = 0;  // of one match, after multiplying; 0 = none

  // Nothing earned stays nothing.
  uint32_t apply(uint32_t earned) const;
  std::string text() const;
};

// "<multiplier>", "min <n>", "max <n>" in any order, with = or a space. False, with `r` unchanged and the
// reason in `error`, for anything else.
bool set_reward(const std::string& text, RewardRule* r, std::string* error);

}  // namespace acr
