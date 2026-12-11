#include "store/store.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/stat.h>
#include "core/log.h"
#include "crypto/md5.h"
#ifdef _WIN32
#include <direct.h>
#define acr_mkdir(p) _mkdir(p)
#else
#define acr_mkdir(p) mkdir(p, 0755)
#endif

namespace acr {

static std::string lower(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

static std::string random_hex(size_t bytes) {
  std::random_device rd;
  std::string s;
  char b[3];
  for (size_t i = 0; i < bytes; i++) {
    snprintf(b, sizeof b, "%02x", (unsigned)(rd() & 0xff));
    s += b;
  }
  return s;
}

static std::string hash_password(const std::string& salt, const std::string& pw) {
  // Hobby-grade: HMAC-MD5 with a random salt. Passwords already cross the wire in clear text
  // inside the game's login packet, so this only protects the file at rest.
  auto d = crypto::hmac_md5(reinterpret_cast<const uint8_t*>(salt.data()), salt.size(),
                            reinterpret_cast<const uint8_t*>(pw.data()), pw.size());
  return hex(d.data(), d.size());
}

bool Store::open(const std::string& data_dir, uint32_t start_credits) {
  dir_ = data_dir;
  start_credits_ = start_credits;
  acr_mkdir(dir_.c_str());
  acr_mkdir((dir_ + "/accounts").c_str());
  return load_all();
}

std::string Store::account_path(uint32_t pid) const { return dir_ + "/accounts/" + std::to_string(pid) + ".txt"; }

// Account file: one "key value" per line. Stats: "stat board id method-less value m0 m1 m2 m3 kind text"
bool Store::load_all() {
  std::ifstream idx(dir_ + "/accounts/index.txt");
  uint32_t pid;
  while (idx >> pid) {
    std::ifstream f(account_path(pid));
    if (!f) continue;
    Account a;
    a.pid = pid;
    std::string line;
    while (std::getline(f, line)) {
      std::istringstream ls(line);
      std::string k;
      ls >> k;
      if (k == "name") ls >> a.name;
      else if (k == "salt") ls >> a.salt;
      else if (k == "pwhash") ls >> a.pwhash;
      else if (k == "credits") ls >> a.credits;
      else if (k == "friend") { uint32_t x; ls >> x; a.friends.insert(x); }
      else if (k == "friendreq") { uint32_t x; ls >> x; a.friend_requests_in.insert(x); }
      else if (k == "item") { uint32_t x; ls >> x; a.owned_items.insert(x); }
      else if (k == "bot") { int x = 0; ls >> x; a.bot = x != 0; }
      else if (k == "look") ls >> a.look_from;
      else if (k == "skill") ls >> a.skill;
      else if (k == "skillrange") ls >> a.skill_min >> a.skill_max;
      else if (k == "stat") {
        uint32_t board, id, kind;
        StatRecord r;
        ls >> board >> id >> r.value >> r.meta[0] >> r.meta[1] >> r.meta[2] >> r.meta[3] >> kind;
        r.kind = (uint8_t)kind;
        ls >> std::ws;
        std::getline(ls, r.text);
        a.stats[board][(uint8_t)id] = r;
      }
    }
    next_pid_ = std::max(next_pid_, pid + 1);
    by_name_[lower(a.name)] = pid;
    accounts_[pid] = std::move(a);
  }
  LOGI("store: %zu accounts loaded from %s", accounts_.size(), dir_.c_str());
  return true;
}

void Store::save_index() {
  std::ofstream idx(dir_ + "/accounts/index.txt", std::ios::trunc);
  for (auto& kv : accounts_) idx << kv.first << "\n";
}

void Store::save(uint32_t pid) {
  auto it = accounts_.find(pid);
  if (it == accounts_.end()) return;
  const Account& a = it->second;
  std::string tmp = account_path(pid) + ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    f << "name " << a.name << "\nsalt " << a.salt << "\npwhash " << a.pwhash << "\ncredits " << a.credits << "\n";
    for (auto x : a.friends) f << "friend " << x << "\n";
    for (auto x : a.friend_requests_in) f << "friendreq " << x << "\n";
    for (auto x : a.owned_items) f << "item " << x << "\n";
    if (a.bot) f << "bot 1\n";
    if (!a.look_from.empty()) f << "look " << a.look_from << "\n";
    if (!a.skill.empty()) f << "skill " << a.skill << "\n";
    if (a.bot) f << "skillrange " << a.skill_min << " " << a.skill_max << "\n";
    for (auto& b : a.stats)
      for (auto& s : b.second) {
        auto& r = s.second;
        f << "stat " << b.first << " " << (unsigned)s.first << " " << r.value << " " << r.meta[0] << " " << r.meta[1]
          << " " << r.meta[2] << " " << r.meta[3] << " " << (unsigned)r.kind << " " << r.text << "\n";
      }
  }
  std::remove(account_path(pid).c_str());
  std::rename(tmp.c_str(), account_path(pid).c_str());
}

std::optional<uint32_t> Store::login(const std::string& name, const std::string& password) {
  if (name.empty() || name.size() > 32) return std::nullopt;
  for (char c : name)
    if (!std::isprint((unsigned char)c) || c == ' ') return std::nullopt;
  auto it = by_name_.find(lower(name));
  if (it != by_name_.end()) {
    Account& a = accounts_[it->second];
    if (a.bot) {
      LOGW("store: '%s' is a bot name (see bots.txt); log in with another name", name.c_str());
      return std::nullopt;
    }
    if (hash_password(a.salt, password) != a.pwhash) return std::nullopt;
    return a.pid;
  }
  Account a;
  a.pid = next_pid_++;
  a.name = name;
  a.salt = random_hex(8);
  a.pwhash = hash_password(a.salt, password);
  a.credits = start_credits_;
  uint32_t pid = a.pid;
  by_name_[lower(name)] = pid;
  accounts_[pid] = std::move(a);
  save(pid);
  save_index();
  LOGI("store: created account '%s' pid %u", name.c_str(), pid);
  return pid;
}

Account* Store::by_pid(uint32_t pid) {
  auto it = accounts_.find(pid);
  return it == accounts_.end() ? nullptr : &it->second;
}

Account* Store::by_name(const std::string& name) {
  auto it = by_name_.find(lower(name));
  return it == by_name_.end() ? nullptr : by_pid(it->second);
}

void Store::write_stat(uint32_t pid, uint32_t board, uint8_t id, const StatRecord& rec, uint8_t method) {
  Account* a = by_pid(pid);
  if (!a) return;
  auto& slot = a->stats[board];
  auto it = slot.find(id);
  if (it == slot.end()) {
    StatRecord r = rec;
    if (method == 1) r.value = -rec.value;
    slot[id] = r;
    return;
  }
  StatRecord& cur = it->second;
  // Verified against captures: 0 accumulates (XP 800 -> 6250 -> 18155), 3 keeps the best,
  // 2 overwrites. 1 is assumed to be subtraction (not seen yet).
  switch (method) {
    case 0: cur.value += rec.value; break;
    case 1: cur.value -= rec.value; break;
    case 3: cur.value = std::max(cur.value, rec.value); break;
    default: cur.value = rec.value; break;
  }
  std::copy(std::begin(rec.meta), std::end(rec.meta), cur.meta);
  cur.kind = rec.kind;
  if (!rec.text.empty() || method == 2) cur.text = rec.text;
}

}  // namespace acr
