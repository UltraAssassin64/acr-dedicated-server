#include "services/rewards.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace acr {
namespace {
constexpr double kMaxTimes = 100;
constexpr uint32_t kMaxPerMatch = 10000000;
}  // namespace

uint32_t RewardRule::apply(uint32_t earned) const {
  if (!earned) return 0;
  double v = std::min(std::round(double(earned) * times), double(kMaxPerMatch));
  uint32_t out = std::max(uint32_t(v), min);
  return max ? std::min(out, max) : out;
}

std::string RewardRule::text() const {
  char b[32];
  std::snprintf(b, sizeof b, "x%g", times);
  return b + (min ? ", at least " + std::to_string(min) : "") + (max ? ", at most " + std::to_string(max) : "");
}

bool set_reward(const std::string& text, RewardRule* r, std::string* error) {
  std::string t = text;
  std::replace(t.begin(), t.end(), '=', ' ');
  RewardRule out = *r;
  std::istringstream in(t);
  auto number = [](const std::string& s, double most, double* v) {
    char* end = nullptr;
    *v = std::strtod(s.c_str(), &end);
    return !s.empty() && !*end && *v >= 0 && *v <= most;  // false for nan too
  };
  for (std::string w; in >> w;) {
    double v = 0;
    if (w == "min" || w == "max") {
      std::string n;
      in >> n;
      if (!number(n, kMaxPerMatch, &v)) {
        *error = w + " takes a number from 0 (none) to " + std::to_string(kMaxPerMatch);
        return false;
      }
      (w == "min" ? out.min : out.max) = uint32_t(v);
    } else {
      if (w[0] == 'x') w.erase(0, 1);
      if (!number(w, kMaxTimes, &v)) {
        *error = "'" + w + "' is neither a multiplier from 0 to 100, min <n> nor max <n>";
        return false;
      }
      out.times = v;
    }
  }
  if (out.max && out.min > out.max) {
    *error = "min is above max";
    return false;
  }
  *r = out;
  return true;
}

}  // namespace acr
