#include "rules.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <unordered_set>
#include <utility>
#include <vector>
#include "../common/log.h"
#include "game_sites.h"
#include "hook.h"

namespace acrc {
namespace {

// thiscall(settings manager, ...): applies the settings bundle the server sent. It makes the game modes anew and
// fills in the rest; the readers below run inside it, once per object (ecx).
const HookSite kApplySettings = {"Settings.Apply", 0x008ccef0, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0xb0, 0x00, 0x00, 0x00}, -1};

enum List { kModes, kModeParams, kItems, kGlobalValues, kBonuses, kLevels, kUnlocks, kChallenges, kLists };
const HookSite kReaders[kLists] = {
    {"GameMode.Read", 0x00c448b0, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0xdc, 0x01, 0x00, 0x00}, -1},
    {"ModeParams.Read", 0x009cb7c0, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08}, -1},
    {"Item.Read", 0x01064f40, 7, {0x55, 0x8b, 0xec, 0x53, 0x8a, 0x5d, 0x10}, -1},  // abilities too
    {"Globals.Read", 0x005d2280, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08}, -1},
    {"Bonus.Read", 0x01064490, 7, {0x55, 0x8b, 0xec, 0x53, 0x8a, 0x5d, 0x10}, -1},
    {"LevelXp.Read", 0x008c0c90, 7, {0x55, 0x8b, 0xec, 0x53, 0x8a, 0x5d, 0x10}, -1},
    {"UnlockLevel.Read", 0x00d611a0, 7, {0x55, 0x8b, 0xec, 0x53, 0x8a, 0x5d, 0x10}, -1},
    {"Challenge.Read", 0x00d600b0, 7, {0x55, 0x8b, 0xec, 0x53, 0x8a, 0x5d, 0x10}, -1}};

// Kinds of object that need no vtable to tell them apart.
enum : uint32_t { kMode = 1, kRespawn, kParams, kGlobals, kBonus, kLevelXp, kUnlock, kChallenge };
struct Field {
  uint32_t kind;
  const char* name;
  uint16_t at;
  char type;
  uint16_t more;
};
const Field kFields[] = {
#include "rules_fields.inc"
};

const uint32_t kModeId = 0x54;      // int
const uint32_t kModeBricks = 0x70;  // {object**, u32 with their number in bits 16 to 29}
const uint32_t kModeSize = 0xb8;
const uint32_t kBrickSize = 0x38;   // of the smallest one
const uint32_t kRespawnVtable = 0x02237528, kRespawnAfterDeath = 0x44;  // u8: the others put the players in at the start
const uint32_t kTimerVtable = 0x021e8c48;
const uint32_t kTimerOn = 0x1c;                                // u8, the clock of the match that is running
const uint32_t kTimerDuration = 0x3c, kTimerByTeams = 0x3e;    // u16 seconds, u8
const uint32_t kTimerDuration3 = 0x40, kTimerDuration4 = 0x42;  // u16
const uint32_t kTimerNow = 0x44;                               // u16, the one of the three that counts
const int kReadMs = 3000;              // applying a bundle takes less
const uint32_t kTimerLeft = 0x0065c200;  // int cdecl: ms left of this round, 0 = none runs
const uint32_t kTimerSet = 0x006d0db0;   // thiscall(timer, u16 seconds left): as in sudden death; the host tells the others
const uint32_t kIsHost = 0x00de5000;     // bool cdecl

const uint32_t kIndex = 0x0c, kBonusIndex = 0x08;  // int, of an item and of a bonus
const uint32_t kItemPrice = 0x24, kItemSize = 0x28;  // u16
const uint32_t kAbilityCopies = 0x7c;              // {{float*, u32}*, u32}
const uint32_t kMeterHalves = 0x188, kMeterSize = 0x5c;  // {struct*, u32}

struct Object {
  uint32_t at, vtable, mode;  // mode: the game mode that was read just before
};
using Numbers = std::vector<float>;
struct Values {
  std::map<std::pair<std::string, int>, std::map<std::string, Numbers>> of;  // {"item", 642} -> "Delay" -> 6.5 5 3.5
  Numbers prices;                                                            // by the items' Index
};

CRITICAL_SECTION g_lock;
const bool g_lock_made = (InitializeCriticalSection(&g_lock), true);  // the menu asks for the rules even without rules_install()
std::vector<Object> g_objects[kLists];         // guarded by g_lock, like all of these
std::unordered_set<uint32_t> g_seen[kLists];
Values g_values;
std::map<uint32_t, std::pair<int, int>> g_menu;  // rule -> its value and the standard
bool g_due = false, g_players_due = false;     // the rules, and how many players they allow
DWORD g_read_at = 0;                           // when the bundle was last applied, 0 = seen to
bool g_installed = false;

struct Lock {
  Lock() { EnterCriticalSection(&g_lock); }
  ~Lock() { LeaveCriticalSection(&g_lock); }
};

bool can_read(uint32_t a, uint32_t n) { return a && readable_bytes(reinterpret_cast<const void*>(a)) >= n; }
template <class T>
T& at(uint32_t a) { return *reinterpret_cast<T*>(a); }

void on_apply(void*, const uint32_t*) {
  Lock l;
  for (auto& list : g_objects) list.clear();
  for (auto& seen : g_seen) seen.clear();
  g_due = g_players_due = true;
  g_read_at = GetTickCount() | 1;
}

void on_read(void* which, const uint32_t* regs) {
  Lock l;
  uint32_t object = regs[7];
  if (!g_read_at || !can_read(object, 4)) return;
  size_t list = reinterpret_cast<size_t>(which);
  if (!g_seen[list].insert(object).second) return;
  g_objects[list].push_back({object, at<uint32_t>(object), g_objects[kModes].empty() ? 0 : g_objects[kModes].back().at});
}

template <class T>
int put(uint32_t a, float v) {
  T n = static_cast<T>(v);
  if (at<T>(a) == n) return 0;
  at<T>(a) = n;
  return 1;
}
int put(uint32_t a, char type, float v) {
  switch (type) {
    case 'f': return put<float>(a, v);
    case 'i': return put<int>(a, v);
    case 'w': return put<uint16_t>(a, v);
    default: return put<uint8_t>(a, v);
  }
}

uint32_t count_of(uint32_t array) { return at<uint32_t>(array + 4) >> 16 & 0x3fff; }

int put_field(uint32_t object, const Field& f, const Numbers& v) {
  uint32_t a = object + f.at;
  if (!can_read(a, 8)) return 0;
  if (f.type == 'r') {
    uint16_t was = at<uint16_t>(a), now = static_cast<uint16_t>(v[0] != 0 ? was | f.more : was & ~f.more);
    at<uint16_t>(a) = now;
    return was != now;
  }
  int n = 0;
  if (f.type == 't') {
    uint32_t halves = object + kMeterHalves;
    if (count_of(halves) != v.size() || !can_read(at<uint32_t>(halves), kMeterSize * static_cast<uint32_t>(v.size()))) return 0;
    for (uint32_t i = 0; i < v.size(); ++i) n += put<float>(at<uint32_t>(halves) + i * kMeterSize + f.at, v[i]);
    return n;
  }
  if (f.type >= 'a') return put(a, f.type, v[0]);
  const char type = static_cast<char>(f.type - 'A' + 'a');
  const uint32_t size = type == 'w' ? 2 : 4, count = static_cast<uint32_t>(v.size());
  if (count_of(a) != count || !can_read(at<uint32_t>(a), count * size)) return 0;
  for (uint32_t i = 0; i < count; ++i) n += put(at<uint32_t>(a) + size * i, type, v[i]);
  uint32_t copies = object + kAbilityCopies;
  if (!can_read(copies, 8) || count_of(copies) < f.more || !can_read(at<uint32_t>(copies), 8u * f.more)) return n;
  uint32_t copy = at<uint32_t>(copies) + 8 * (f.more - 1);
  uint32_t kept = (std::min)(count, count_of(copy));  // three of the four delays of the poison
  if (!can_read(at<uint32_t>(copy), kept * 4)) return n;
  for (uint32_t i = 0; i < kept; ++i) n += put<float>(at<uint32_t>(copy) + 4 * i, v[i]);
  return n;
}

using Named = std::map<std::string, Numbers>;
const std::multimap<uint32_t, const Field*>& fields() {
  static const std::multimap<uint32_t, const Field*> all = [] {
    std::multimap<uint32_t, const Field*> m;
    for (auto& f : kFields) m.insert({f.kind > 0x1000 ? game_addr(f.kind) : f.kind, &f});
    return m;
  }();
  return all;
}
// kind: a vtable, or one of the numbers above.
int put_fields(uint32_t object, uint32_t kind, const Named& values, bool players = true) {
  int n = 0;
  auto range = fields().equal_range(kind);
  for (auto f = range.first; f != range.second; ++f) {
    auto v = values.find(f->second->name);
    if (v == values.end() || v->second.empty()) continue;
    if (!players && strstr(f->second->name, "Player")) continue;
    n += put_field(object, *f->second, v->second);
  }
  return n;
}

int put_timer(uint32_t t, const Named& values) {
  auto length = [&](const char* name, uint32_t place) {
    auto v = values.find(std::string("GBrick_Timer.") + name);
    return v == values.end() ? 0 : put<uint16_t>(t + place, v->second[0]);
  };
  uint16_t was = at<uint16_t>(t + kTimerNow), standard = at<uint16_t>(t + kTimerDuration);
  uint32_t used = kTimerDuration;  // which of the three this match goes by
  if (was != standard && at<uint8_t>(t + kTimerByTeams)) {
    if (was == at<uint16_t>(t + kTimerDuration3)) used = kTimerDuration3;
    if (was == at<uint16_t>(t + kTimerDuration4)) used = kTimerDuration4;
  }
  int changed = length("GameDuration", kTimerDuration) + length("Duration3Teams", kTimerDuration3) + length("Duration4Teams", kTimerDuration4);
  if (!changed || !at<uint8_t>(t + kTimerOn)) return changed;
  // The clock is running: what has been played stays, the rest gets longer or shorter.
  uint16_t now = at<uint16_t>(t + used);
  at<uint16_t>(t + kTimerNow) = now;
  int left = reinterpret_cast<int(__cdecl*)()>(game_addr(kTimerLeft))() / 1000;
  if (left <= 0 || now == was || !reinterpret_cast<bool(__cdecl*)()>(game_addr(kIsHost))()) return changed;
  int then = (std::max)(10, (std::min)(0xffff, left + now - was));
  using Set = void(__thiscall*)(void*, uint32_t);
  reinterpret_cast<Set>(game_addr(kTimerSet))(reinterpret_cast<void*>(t), static_cast<uint32_t>(then));
  CLOG_I("rules: the running round had %d s left, now %d s", left, then);
  return changed;
}

int put_mode(uint32_t m, const Named& values, bool players) {
  int n = put_fields(m, kMode, values, players);  // not during a match: one with fewer players than a new minimum would end
  uint32_t bricks = at<uint32_t>(m + kModeBricks), count = count_of(m + kModeBricks);
  if (count > 500 || !can_read(bricks, count * 4)) return n;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t b = at<uint32_t>(bricks + 4 * i);
    if (!can_read(b, kBrickSize)) continue;
    uint32_t vtable = at<uint32_t>(b);
    if (vtable == game_addr(kTimerVtable)) n += put_timer(b, values);
    else if (vtable != game_addr(kRespawnVtable)) n += put_fields(b, vtable, values);
    else if (at<uint8_t>(b + kRespawnAfterDeath)) n += put_fields(b, kRespawn, values);
  }
  return n;
}

bool alive(const Object& o, uint32_t size) { return can_read(o.at, size) && at<uint32_t>(o.at) == o.vtable; }

}  // namespace

void rules_install() {
  g_installed = hook_add(kApplySettings, &on_apply, nullptr);
  for (size_t i = 0; i < kLists; ++i) g_installed = g_installed && hook_add(kReaders[i], &on_read, reinterpret_cast<void*>(i));
  if (!g_installed) CLOG_W("rules: unknown game version, a server's new rules count after the next start");
}

void rules_set(const std::string& text) {
  Values v;
  std::map<uint32_t, std::pair<int, int>> menu;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) {
    std::istringstream words(line);
    std::string group, name;
    words >> group;
    if (group == "rule") {
      uint32_t id = 0;
      int value = 0, standard = 0;
      if (words >> id >> value >> standard) menu[id] = {value, standard};
      continue;
    }
    int number = 0;
    if (group != "price" && !(words >> number >> name)) continue;
    Numbers n;
    for (float f; words >> f;) n.push_back(f);
    if (group == "price") v.prices = n;
    else if (!n.empty()) v.of[{group, number}][name] = n;
  }
  Lock l;
  g_menu.swap(menu);
  std::swap(g_values, v);
  g_due = g_players_due = true;
}

uint32_t rule_id(const std::string& key) {
  uint64_t h = 7;
  for (unsigned char c : key) h = (h * 131 + c) % 2147483629;
  return static_cast<uint32_t>(h);
}

bool rule_now(uint32_t id, int& value, int& standard) {
  Lock l;
  auto r = g_menu.find(id);
  if (r == g_menu.end()) return false;
  value = r->second.first, standard = r->second.second;
  return true;
}

bool rules_tick(bool in_match) {
  if (!g_installed) return false;
  std::vector<Object> objects[kLists];
  Values v;
  {
    Lock l;
    if (g_read_at && static_cast<int>(GetTickCount() - g_read_at) < kReadMs) return false;  // it may be 1 ms ahead
    g_read_at = 0;
    if (!(g_due || (g_players_due && !in_match)) || g_values.of.empty() || g_objects[kModes].empty()) return false;
    g_due = false;
    g_players_due = in_match;
    for (int i = 0; i < kLists; ++i) objects[i] = g_objects[i];
    v = g_values;
  }
  int changed[kLists] = {}, found[kLists] = {};
  auto values = [&](const char* group, int number) {
    auto i = v.of.find({group, number});
    return i == v.of.end() ? nullptr : &i->second;
  };
  for (auto& o : objects[kModes])
    if (can_read(o.at, kModeSize))
      if (auto m = values("mode", at<int>(o.at + kModeId))) changed[kModes] += put_mode(o.at, *m, !in_match), ++found[kModes];
  for (auto& o : objects[kModeParams])
    if (alive(o, 0x100) && can_read(o.mode, kModeSize))
      if (auto m = values("params", at<int>(o.mode + kModeId))) changed[kModeParams] += put_fields(o.at, kParams, *m), ++found[kModeParams];
  for (auto& o : objects[kItems]) {
    if (!alive(o, kItemSize)) continue;
    int index = at<int>(o.at + kIndex);
    if (index < 0) continue;
    if (static_cast<size_t>(index) < v.prices.size() && v.prices[index] >= 0) changed[kItems] += put<uint16_t>(o.at + kItemPrice, v.prices[index]);
    if (auto m = values("item", index)) changed[kItems] += put_fields(o.at, o.vtable, *m), ++found[kItems];
  }
  for (auto& o : objects[kGlobalValues])
    if (auto m = values("global", 0); m && alive(o, 0x200)) changed[kGlobalValues] += put_fields(o.at, kGlobals, *m), ++found[kGlobalValues];
  for (auto& o : objects[kBonuses])
    if (alive(o, 0x1c))
      if (auto m = values("bonus", at<int>(o.at + kBonusIndex))) changed[kBonuses] += put_fields(o.at, kBonus, *m), ++found[kBonuses];
  // These have no number of their own: they are the same as in the bundle if there are as many.
  const struct {
    List list;
    const char* group;
    uint32_t kind;
  } ordered[] = {{kLevels, "xp", kLevelXp}, {kUnlocks, "unlock", kUnlock}, {kChallenges, "challenge", kChallenge}};
  for (auto& k : ordered) {
    auto m = values(k.group, 0);
    if (!m) continue;
    for (auto& [name, numbers] : *m) {
      if (numbers.size() != objects[k.list].size()) {
        CLOG_W("rules: the game has %u of \"%s %s\", the server %u: these count after the next login", (unsigned)objects[k.list].size(), k.group,
               name.c_str(), (unsigned)numbers.size());
        continue;
      }
      for (size_t i = 0; i < numbers.size(); ++i)
        if (alive(objects[k.list][i], 0x18)) changed[k.list] += put_fields(objects[k.list][i].at, k.kind, {{name, {numbers[i]}}}), ++found[k.list];
    }
  }
  int all = 0;
  for (int n : changed) all += n;
  CLOG_I("rules: %d values changed: modes %d (%d found), their distances %d (%d), abilities and prices %d (%d), global %d (%d), bonuses %d (%d), "
         "levels %d (%d), unlocks %d (%d), challenges %d (%d)",
         all, changed[kModes], found[kModes], changed[kModeParams], found[kModeParams], changed[kItems], found[kItems], changed[kGlobalValues],
         found[kGlobalValues], changed[kBonuses], found[kBonuses], changed[kLevels], found[kLevels], changed[kUnlocks], found[kUnlocks],
         changed[kChallenges], found[kChallenges]);
  if (in_match) CLOG_I("rules: how many players a match takes follows after this one");
  return changed[kLevels] || changed[kUnlocks];
}

}  // namespace acrc
