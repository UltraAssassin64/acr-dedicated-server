#include "bots/skill.h"

#include <sstream>

namespace acr::bots {

struct Dial {
  const char* name;
  int Skill::*value;
  int easy, normal, hard;
};
static const Dial kDials[] = {
    {"breakers", &Skill::breakers, 15, 50, 90}, {"climbs", &Skill::climbs, 15, 50, 90},
    {"hide", &Skill::hide, 5, 30, 60},          {"check", &Skill::check, 15, 50, 85},
    {"notice", &Skill::notice, 25, 50, 80},     {"abilities", &Skill::abilities, 20, 50, 90},
    {"stealth", &Skill::stealth, 15, 50, 80},   {"reaction", &Skill::reaction, 20, 50, 85},
};

bool set_skill(const std::string& text, Skill* s, std::string* error) {
  std::string t = text;
  for (char& c : t) {
    if (c == '=' || c == ',') c = ' ';
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  }
  Skill out = *s;
  std::istringstream in(t);
  for (std::string w; in >> w;) {
    int set = w == "easy" ? 0 : w == "normal" ? 1 : w == "hard" ? 2 : -1;
    const Dial* dial = nullptr;
    for (auto& d : kDials) {
      if (set >= 0) out.*d.value = set == 0 ? d.easy : set == 1 ? d.normal : d.hard;
      if (w == d.name) dial = &d;
    }
    if (set >= 0) continue;
    if (!dial) {
      *error = "'" + w + "' is neither easy, normal, hard nor a dial (breakers climbs hide check notice abilities stealth reaction)";
      return false;
    }
    int v = -1;
    if (!(in >> v) || v < 0 || v > 100) {
      *error = w + " takes a number from 0 to 100";
      return false;
    }
    out.*dial->value = v;
  }
  *s = out;
  return true;
}

std::string skill_text(const Skill& s) {
  std::string out;
  for (auto& d : kDials) out += (out.empty() ? "" : " ") + std::string(d.name) + "=" + std::to_string(s.*d.value);
  return out;
}

const std::vector<DialValue>& page_dials() {
  static const std::vector<DialValue> dials = {{"notice", &Skill::notice},     {"stealth", &Skill::stealth},
                                               {"reaction", &Skill::reaction}, {"abilities", &Skill::abilities},
                                               {"breakers", &Skill::breakers}, {"climbs", &Skill::climbs},
                                               {"hide", &Skill::hide},         {"check", &Skill::check}};
  return dials;
}

int skill_level(const Skill& s) {
  bool same[3] = {true, true, true};
  for (auto& d : kDials) {
    const int sets[3] = {d.easy, d.normal, d.hard};
    for (int i = 0; i < 3; i++) same[i] &= s.*d.value == sets[i];
  }
  for (int i = 0; i < 3; i++)
    if (same[i]) return i;
  return 3;
}

}  // namespace acr::bots
