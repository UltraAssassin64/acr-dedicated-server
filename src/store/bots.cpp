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
#include <cstdlib>
#include <cctype>
#include <fstream>
#include <random>
#include <sstream>
#include "core/log.h"
#include "store/store.h"

namespace acr {

namespace {
const char* kDefaultRoster =
    "# Bot players. One per line:  Name [look=AccountName|random] [skill=adaptive|easy|normal|hard] [min=N] [max=N]\n"
    "# skill=adaptive (default) learns from each player's results, within min..max (0-100, default 30-90).\n"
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
  struct Entry { std::string name, look, skill; int min = 30, max = 90; };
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
      else if (opt.rfind("min=", 0) == 0) e.min = std::atoi(opt.c_str() + 4);
      else if (opt.rfind("max=", 0) == 0) e.max = std::atoi(opt.c_str() + 4);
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
    a->skill = e.skill.empty() ? "adaptive" : e.skill;
    if (a->skill != "adaptive" && skill_level(a->skill) < 0) {
      LOGW("bots: %s: unknown skill '%s', using adaptive", e.name.c_str(), a->skill.c_str());
      a->skill = "adaptive";
    }
    a->skill_min = std::max(0, std::min(e.min, 100));
    a->skill_max = std::max(a->skill_min, std::min(e.max, 100));
    default_look(*a);
    save(a->pid);
    n++;
  }
  save_index();
  size_t slash = roster_path.find_last_of("/\\");
  bots_state_path_ = (slash == std::string::npos ? std::string() : roster_path.substr(0, slash + 1)) + "bots-state.txt";
  load_bot_ratings();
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

int Store::skill_level(const std::string& skill) {
  if (skill == "easy") return 25;
  if (skill == "normal") return 50;
  if (skill == "hard") return 75;
  return -1;
}

void Store::load_bot_ratings() {
  bot_ratings_.clear();
  std::ifstream f(bots_state_path_);
  std::string line;
  while (std::getline(f, line)) {
    line = trim(line.substr(0, line.find('#')));
    if (line.empty()) continue;
    std::istringstream ls(line);
    std::string bot, player;
    BotRating r;
    if (!(ls >> bot >> player >> r.rating)) continue;
    ls >> r.history;
    if (r.history == "-") r.history.clear();
    bot_ratings_[{lowercase(bot), lowercase(player)}] = r;
  }
}

void Store::save_bot_ratings() {
  if (bots_state_path_.empty()) return;
  std::ofstream f(bots_state_path_, std::ios::trunc);
  f << "# Learned bot ratings, written by the server: bot player rating(0-100) last-results\n";
  for (auto& kv : bot_ratings_) {
    const Account* b = by_name(kv.first.first);
    const Account* p = by_name(kv.first.second);
    f << (b ? b->name : kv.first.first) << " " << (p ? p->name : kv.first.second) << " " << kv.second.rating << " "
      << (kv.second.history.empty() ? "-" : kv.second.history) << "\n";
  }
}

int Store::bot_rating(const Account& bot, const std::string& player) {
  int fixed = skill_level(bot.skill);
  if (fixed >= 0) return fixed;
  auto it = bot_ratings_.find({lowercase(bot.name), lowercase(player)});
  int start = std::max(bot.skill_min, std::min(50, bot.skill_max));
  return it == bot_ratings_.end() ? start : it->second.rating;
}

int Store::record_bot_result(const Account& bot, const std::string& player, int result) {
  if (skill_level(bot.skill) >= 0) return skill_level(bot.skill);
  auto key = std::make_pair(lowercase(bot.name), lowercase(player));
  auto it = bot_ratings_.find(key);
  BotRating r;
  r.rating = bot_rating(bot, player);
  if (it != bot_ratings_.end()) r = it->second;
  r.history += result > 0 ? 'W' : result < 0 ? 'L' : 'D';
  if (r.history.size() > 10) r.history.erase(0, r.history.size() - 10);
  int sum = 0;
  for (char ch : r.history) sum += ch == 'W' ? 1 : ch == 'L' ? -1 : 0;
  // kStep = 6: ten straight wins move the bot up 6 points per match; mixed results barely move it.
  int delta = (6 * sum + (sum >= 0 ? 5 : -5)) / 10;
  r.rating = std::max(bot.skill_min, std::min(bot.skill_max, r.rating + delta));
  bot_ratings_[key] = r;
  save_bot_ratings();
  return r.rating;
}

}  // namespace acr
