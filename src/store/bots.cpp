// Bot roster: a plain text file (default data/bots.txt) that server owners can edit and share.
//
//   # comment
//   Name [look=AccountName] [skill=easy|normal|hard]
//
// Every name becomes a bot account the game can look up like a player (profile, stats). Bots can
// never log in. look=AccountName shows that account's avatar and emblem: log in once with
// AccountName, pick a look in the game, and every bot pointing at it uses that look ("profiles").
// look=random picks a random look account listed under "looks:" each time the server starts.
#include <algorithm>
#include <cctype>
#include <fstream>
#include <random>
#include <sstream>
#include "core/log.h"
#include "store/store.h"

namespace acr {

namespace {
const char* kDefaultRoster =
    "# Bot players. One per line:  Name [look=AccountName|random] [skill=easy|normal|hard]\n"
    "# Names must be unique and cannot be used to log in. look= shows another account's avatar and\n"
    "# emblem: log in once as that account, choose a look in the game, and point bots at it.\n"
    "# looks: lists the accounts look=random picks from (space separated).\n"
    "looks:\n"
    "FNSlut\n"
    "UltAss\n"
    "DixieNormous\n"
    "BenDover\n"
    "EzioAuditore\n"
    "MajorNelson\n"
    "BendGen\n";

// The look of the account in the Animus capture: a valid default until owners make their own.
void default_look(Account& a) {
  static const uint32_t vals[] = {0xd2d2fdbe, 0x5fa1f0aa, 0xff000000, 0xca719372, 0xff000000};
  auto& b = a.stats[Store::kLookBoard];
  for (uint8_t i = 0; i < 5; i++) {
    if (b.count((uint8_t)(i + 1))) continue;
    StatRecord r;
    r.value = (int32_t)vals[i];
    b[(uint8_t)(i + 1)] = r;
  }
}

std::string lowercase(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
}  // namespace

size_t Store::load_bots(const std::string& roster_path) {
  {
    std::ifstream probe(roster_path);
    if (!probe) {
      std::ofstream f(roster_path);
      f << kDefaultRoster;
      LOGI("bots: wrote default roster %s", roster_path.c_str());
    }
  }
  std::ifstream f(roster_path);
  std::vector<std::string> looks;
  struct Entry { std::string name, look, skill; };
  std::vector<Entry> entries;
  std::string line;
  while (std::getline(f, line)) {
    line = trim(line.substr(0, line.find('#')));
    if (line.empty()) continue;
    if (line.rfind("looks:", 0) == 0) {
      std::istringstream ls(line.substr(6));
      std::string n;
      while (ls >> n) looks.push_back(n);
      continue;
    }
    std::istringstream ls(line);
    Entry e;
    ls >> e.name;
    std::string opt;
    while (ls >> opt) {
      if (opt.rfind("look=", 0) == 0) e.look = opt.substr(5);
      else if (opt.rfind("skill=", 0) == 0) e.skill = opt.substr(6);
      else LOGW("bots: %s: unknown option '%s'", e.name.c_str(), opt.c_str());
    }
    if (e.name.size() > 32) { LOGW("bots: name too long: %s", e.name.c_str()); continue; }
    entries.push_back(e);
  }
  std::mt19937 rng{std::random_device{}()};
  size_t n = 0;
  for (auto& e : entries) {
    Account* a = by_name(e.name);
    if (a && !a->bot) {
      LOGW("bots: '%s' is already a player account; skipped", e.name.c_str());
      continue;
    }
    if (!a) {
      Account b;
      b.pid = next_pid_++;
      b.name = e.name;
      b.bot = true;
      b.credits = start_credits_;
      uint32_t pid = b.pid;
      by_name_[lowercase(e.name)] = pid;
      accounts_[pid] = std::move(b);
      a = by_pid(pid);
    }
    a->look_from = e.look;
    if (e.look == "random") a->look_from = looks.empty() ? "" : looks[rng() % looks.size()];
    a->skill = e.skill.empty() ? "normal" : e.skill;
    default_look(*a);
    save(a->pid);
    n++;
  }
  save_index();
  LOGI("bots: %zu bot(s) from %s", n, roster_path.c_str());
  return n;
}

std::vector<uint32_t> Store::bot_pids() const {
  std::vector<uint32_t> out;
  for (auto& kv : accounts_)
    if (kv.second.bot) out.push_back(kv.first);
  return out;
}

const Account* Store::look_of(const Account* a) {
  if (!a || !a->bot || a->look_from.empty()) return a;
  const Account* src = by_name(a->look_from);
  if (!src || !src->stats.count(kLookBoard)) return a;
  return src;
}

}  // namespace acr
