#include "services/profile.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <random>
#include "bots/breakers.h"
#include "bots/nav.h"
#include "core/log.h"
#include "core/lzo.h"
#include "net/socket.h"
#include "services/registry.h"

namespace acr {
namespace {

constexpr uint32_t kStatsBoard = 1;
constexpr uint8_t kXpStat = 1, kPrestigeStat = 14;
constexpr uint32_t kMaxCredits = 9999999, kMaxXp = 2000000000;
constexpr int kMaxPrestige = 99;
const uint8_t kEntryMagic[8] = {0x33, 0xaa, 0xfb, 0x57, 0x99, 0xfa, 0x04, 0x10};

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

bool decode_entry(const uint8_t* p, size_t n, std::string& out) {
  if (n < 19 || std::memcmp(p + 4, kEntryMagic, 8) != 0 || p[14] != 2) return false;
  size_t total = le32(p), o = 19;
  if (total > (16u << 20)) return false;
  while (out.size() < total) {
    if (o + 13 > n) return false;
    size_t packed = le32(p + o + 1), plain = le32(p + o + 5);
    if (packed > n - o - 13 || plain > total - out.size() || !plain) return false;
    if (!lzo2a(p + o + 13, packed, plain, out)) return false;
    o += 13 + packed;
  }
  return true;
}

std::string lower(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

bool parse_number(const std::string& s, uint32_t max, uint32_t& v) {
  if (s.empty() || s.size() > 10 || !std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); }))
    return false;
  unsigned long long x = std::strtoull(s.c_str(), nullptr, 10);
  v = (uint32_t)x;
  return x <= max;
}

}  // namespace

std::map<std::string, std::string> parse_query(const std::string& q) {
  std::map<std::string, std::string> m;
  size_t i = 0;
  while (i < q.size()) {
    size_t e = std::min(q.find('&', i), q.size()), eq = q.find('=', i);
    if (eq < e) {
      std::string v;
      for (size_t j = eq + 1; j < e; j++) {
        if (q[j] == '%' && j + 2 < e) {
          v.push_back((char)std::strtol(q.substr(j + 1, 2).c_str(), nullptr, 16));
          j += 2;
        } else {
          v.push_back(q[j]);
        }
      }
      m[q.substr(i, eq - i)] = v;
    }
    i = e + 1;
  }
  return m;
}

bool edit_allowed(const std::string& mode, uint32_t client_ip) {
  return mode == "on" || (mode == "local" && net::is_lan_ipv4(client_ip));
}

std::vector<uint32_t> read_level_table(const std::vector<uint8_t>& gs) {
  // Directory: 48-byte records (40-byte name, 8 digits of size), then a 48-byte terminator, then the entries.
  size_t o = 0, at = 0, offset = 0, size = 0;
  auto is_name = [&](size_t p) { return p + 48 <= gs.size() && (std::islower(gs[p]) || std::isdigit(gs[p]) || gs[p] == '_'); };
  if (!is_name(0) && is_name(4)) o = 4;  // saved with its 4-byte length prefix
  for (; is_name(o); o += 48) {
    const char* rec = reinterpret_cast<const char*>(gs.data() + o);
    std::string name(rec, strnlen(rec, 40)), digits(rec + 40, strnlen(rec + 40, 8));
    uint32_t n = 0;
    if (!parse_number(digits, 1u << 28, n)) break;
    if (name == "levelxpmanager") offset = at, size = n;
    at += n;
  }
  std::vector<uint32_t> levels;
  size_t from = o + 48 + offset;
  std::string xml;
  if (!size || from + size > gs.size() || !decode_entry(gs.data() + from, size, xml)) return levels;
  const std::string key = "<XP value=\"";
  for (size_t p = xml.find(key); p != std::string::npos; p = xml.find(key, p + 1))
    levels.push_back((uint32_t)std::strtoul(xml.c_str() + p + key.size(), nullptr, 10));
  if (!std::is_sorted(levels.begin(), levels.end())) levels.clear();
  return levels;
}

int LevelTable::level(uint32_t total) const {
  return std::max(1, (int)(std::upper_bound(xp.begin(), xp.end(), total) - xp.begin()));
}

int LevelTable::prestige(uint32_t total) const {
  if (total <= xp.back()) return -1;
  return std::min((int)(total / xp.back()) - 1, kMaxPrestige);
}

void ProfileEditor::load_levels() {
  levels_.xp = read_level_table(ctx_.gamesettings);
  if (!levels_.known()) LOGW("[profile] no level table in the game settings file; set XP instead of level or prestige");
}

void ProfileEditor::fill_bots() {
  if (!levels_.known()) return;
  std::mt19937 rng{std::random_device{}()};
  auto pick = [&](uint32_t lo, uint32_t hi) { return std::uniform_int_distribution<uint32_t>(lo, hi)(rng); };
  const int last = levels_.max_level();
  for (uint32_t pid : ctx_.store.bot_pids()) {
    Account* a = ctx_.store.by_pid(pid);
    if (!a || xp_of(*a)) continue;
    uint32_t xp;
    if (last < 2 || pick(1, 4) == 1) {
      uint32_t from = levels_.xp_for_prestige((int)pick(1, 5));
      xp = from + pick(0, levels_.xp.back() - 1);
    } else {
      int level = (int)pick((uint32_t)std::min(5, last - 1), (uint32_t)last - 1);
      uint32_t from = levels_.xp_for_level(level), to = levels_.xp_for_level(level + 1);
      xp = from + (to > from ? pick(0, to - from - 1) : 0);
    }
    auto& board = a->stats[kStatsBoard];
    board[kXpStat].value = (int32_t)xp;
    board[kPrestigeStat].value = levels_.prestige(xp);
    ctx_.store.save(pid);
    LOGI("[profile] new bot profile: %s", describe(*a).c_str());
  }
}

uint32_t ProfileEditor::xp_of(const Account& a) const {
  auto b = a.stats.find(kStatsBoard);
  if (b == a.stats.end()) return 0;
  auto s = b->second.find(kXpStat);
  return s == b->second.end() || s->second.value < 0 ? 0 : (uint32_t)s->second.value;
}

std::string ProfileEditor::describe(const Account& a) const {
  uint32_t xp = xp_of(a);
  std::string s = a.name + ": ";
  if (levels_.known())
    s += "level " + std::to_string(levels_.level(xp)) + ", prestige " + std::to_string(std::max(0, levels_.prestige(xp))) + ", ";
  return s + std::to_string(xp) + " XP, " + std::to_string(a.credits) + " credits";
}

bool ProfileEditor::set(Account& a, const std::string& field, const std::string& value, std::string& err) {
  uint32_t v = 0;
  uint32_t xp = xp_of(a);
  if (field == "credits") {
    if (!parse_number(value, kMaxCredits, v)) { err = "credits must be 0 to " + std::to_string(kMaxCredits); return false; }
    a.credits = v;
  } else {
    if (field == "xp") {
      if (!parse_number(value, kMaxXp, xp)) { err = "xp must be 0 to " + std::to_string(kMaxXp); return false; }
    } else if (field == "level" || field == "prestige") {
      if (!levels_.known()) { err = "the server has no level table (game settings file); set xp instead"; return false; }
      if (field == "level") {
        if (!parse_number(value, (uint32_t)levels_.max_level(), v) || v < 1) {
          err = "level must be 1 to " + std::to_string(levels_.max_level());
          return false;
        }
        xp = levels_.xp_for_level((int)v);  // a level below the last one means no prestige
      } else {
        if (!parse_number(value, kMaxPrestige, v)) { err = "prestige must be 0 to 99"; return false; }
        if (v > 0) xp = levels_.xp_for_prestige((int)v);
        else xp = std::min(xp, levels_.xp.back());
      }
    } else {
      err = "unknown field '" + field + "' (level, prestige, xp or credits)";
      return false;
    }
    auto& board = a.stats[kStatsBoard];
    board[kXpStat].value = (int32_t)xp;
    if (levels_.known()) board[kPrestigeStat].value = levels_.prestige(xp);
  }
  ctx_.profile_revision[a.pid]++;
  ctx_.store.save(a.pid);
  LOGI("[profile] %s", describe(a).c_str());
  return true;
}

std::string ProfileEditor::command(const std::vector<std::string>& args) {
  static const char* usage = "usage: profile <player> [level 1-50 | prestige 0-99 | xp <n> | credits <n>] ...";
  if (args.empty()) {
    std::string s = usage;
    for (auto& kv : ctx_.online)
      if (auto* a = ctx_.store.by_pid(kv.first)) s += "\nonline: " + describe(*a);
    return s;
  }
  Account* a = ctx_.store.by_name(args[0]);
  if (!a) return "no player named '" + args[0] + "' (type profile for who is online)";
  if (args.size() == 1 || (args.size() == 2 && lower(args[1]) == "show")) return describe(*a);
  if (args.size() % 2 == 0) return usage;
  for (size_t i = 1; i + 1 < args.size(); i += 2) {
    std::string err;
    if (!set(*a, lower(args[i]), args[i + 1], err)) return err;
  }
  return ctx_.is_online(a->pid) ? "saved. " + a->name + "'s game loads it in a few seconds, or after the match if one is running"
                                : "saved. " + a->name + " gets it at the next login";
}

Account* ProfileEditor::caller(const std::string& name, uint32_t client_ip) const {
  Account* a = ctx_.store.by_name(name);
  return a && !a->bot && ctx_.is_online(a->pid) && ctx_.ip_of(a->pid) == client_ip ? a : nullptr;
}

const Account* ProfileEditor::asker(const std::string& query, uint32_t client_ip) const {
  return caller(parse_query(query)["name"], client_ip);
}

std::string ProfileEditor::breakers(const std::string& query, uint32_t client_ip, int& code) {
  auto q = parse_query(query);
  Account* a = caller(q["name"], client_ip);
  if (!a) {
    code = 403;
    return "error you are not signed in to this server under that name\n";
  }
  uint32_t world = (uint32_t)std::strtoul(q["world"].c_str(), nullptr, 16);
  int n = world ? bots::learn_breakers(world, q["list"]) : -1;
  code = n < 0 ? 400 : 200;
  if (n < 0) return "error not a list of chase breakers\n";
  if (n > 0) bots::nav_set_world(world);
  LOGI("[bot] %s's game listed %d chase breakers for this match", a->name.c_str(), n);
  return "ok " + std::to_string(n) + "\n";
}

std::string ProfileEditor::http(const std::string& query, uint32_t client_ip, bool may_edit, int& code) {
  auto q = parse_query(query);
  Account* a = caller(q["name"], client_ip);
  if (!a) {
    code = 403;
    return "error you are not signed in to this server under that name\n";
  }
  code = 200;
  for (const char* field : {"xp", "level", "prestige", "credits"}) {
    auto it = q.find(field);
    if (it == q.end()) continue;
    if (!may_edit || !edit_allowed(ctx_.cfg.profile_edit, client_ip)) {
      code = 403;
      return "error this server does not let you edit your profile (profile_edit in acr-server.ini)\n";
    }
    std::string err;
    if (!set(*a, field, it->second, err)) {
      code = 400;
      return "error " + err + "\n";
    }
  }
  uint32_t xp = xp_of(*a);
  auto rev = ctx_.profile_revision.find(a->pid);
  return "revision " + std::to_string(rev == ctx_.profile_revision.end() ? 0 : rev->second) + "\nxp " + std::to_string(xp) +
         (levels_.known() ? "\nlevel " + std::to_string(levels_.level(xp)) : "") +
         "\nprestige " + std::to_string(levels_.known() ? levels_.prestige(xp) : -1) +
         "\ncredits " + std::to_string(a->credits) + "\ntext " + describe(*a) + "\n";
}

}  // namespace acr
