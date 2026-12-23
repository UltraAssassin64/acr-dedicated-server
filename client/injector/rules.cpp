#include "rules.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <sstream>
#include <vector>
#include "../common/log.h"
#include "game_sites.h"
#include "hook.h"

namespace acrc {
namespace {

// thiscall(settings manager, ...): applies the settings bundle the server sent. It makes the game modes anew and
// fills in the abilities and the global values; the three below run inside it, once per object (ecx).
const HookSite kApplySettings = {"Settings.Apply", 0x008ccef0, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0xb0, 0x00, 0x00, 0x00}, -1};
const HookSite kReadMode = {"GameMode.Read", 0x00c448b0, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0xdc, 0x01, 0x00, 0x00}, -1};
const HookSite kReadAbility = {"Ability.Read", 0x009d8e60, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08}, -1};
const HookSite kReadGlobals = {"Globals.Read", 0x005d2280, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08}, -1};

// A game mode.
const uint32_t kModeMinPlayers = 0x10, kModeMaxPlayers = 0x12, kModePrivateMinPlayers = 0x14;  // u16
const uint32_t kModeMaxPerTeam = 0x20;                                                         // u8
const uint32_t kModeId = 0x54;                                                                 // int
const uint32_t kModeEndBelow = 0x5a;                                                           // u16
const uint32_t kModeBricks = 0x70;  // {object**, u32 with their number in bits 16 to 29}
const uint32_t kModeSize = 0xb8;
// Its parts, by their vtables.
const uint32_t kTimerVtable = 0x021e8c48, kRoundVtable = 0x022366e0, kTargetsVtable = 0x021d1440;
const uint32_t kTimerOn = 0x1c;                                // u8, the clock of the match that is running
const uint32_t kTimerDuration = 0x3c, kTimerByTeams = 0x3e;    // u16 seconds, u8
const uint32_t kTimerDuration3 = 0x40, kTimerDuration4 = 0x42;  // u16
const uint32_t kTimerNow = 0x44;                               // u16, the one of the three that counts
const uint32_t kRounds = 0x3c;                                 // u16
const uint32_t kTargetsMaxWait = 0x44, kTargetsMinWait = 0x48;  // f32
const DWORD kReadMs = 3000;  // applying a bundle takes less
const uint32_t kTimerLeft = 0x0065c200;  // int cdecl: ms left of this round, 0 = none runs
const uint32_t kTimerSet = 0x006d0db0;   // thiscall(timer, u16 seconds left): as in sudden death; the host tells the others
const uint32_t kIsHost = 0x00de5000;     // bool cdecl

// An ability.
const uint32_t kAbilityIndex = 0x0c;
const uint32_t kAbilityCooldowns = 0x50;  // {float*, u32 with their number in bits 16 to 29}
const uint32_t kAbilityValues = 0x7c;     // {{float*, u32}*, ...}: copies the game looks things up in, cooldowns first
const uint32_t kAbilitySize = 0x90;

const uint32_t kGlobalIdle = 0x38, kGlobalFinish = 0x40, kGlobalFinishWindow = 0x48, kGlobalsSize = 0x4c;  // f32

struct Object {
  uint32_t at, vtable;
};
struct Values {
  std::map<int, std::vector<float>> modes, cooldowns;
  std::vector<float> global;
};

CRITICAL_SECTION g_lock;
std::vector<Object> g_modes, g_abilities, g_globals;  // guarded by g_lock
Values g_values;                                      // guarded by g_lock
bool g_due = false, g_players_due = false;            // guarded by g_lock: the rules, and how many players they allow
DWORD g_read_at = 0;                                  // guarded by g_lock: when the bundle was last applied, 0 = seen to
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
  g_modes.clear(), g_abilities.clear(), g_globals.clear();
  g_due = g_players_due = true;
  g_read_at = GetTickCount() | 1;
}

void on_read(void* list, const uint32_t* regs) {
  Lock l;
  uint32_t object = regs[7];
  if (!g_read_at || !can_read(object, 4)) return;
  auto& objects = *static_cast<std::vector<Object>*>(list);
  for (auto& o : objects)
    if (o.at == object) return;
  objects.push_back({object, at<uint32_t>(object)});
}

template <class T>
int put(uint32_t a, float v) {
  if (v < 0) return 0;  // this mode has none
  T n = static_cast<T>(v);
  if (at<T>(a) == n) return 0;
  at<T>(a) = n;
  return 1;
}

int put_timer(uint32_t t, const std::vector<float>& v) {
  uint16_t was = at<uint16_t>(t + kTimerNow), standard = at<uint16_t>(t + kTimerDuration);
  uint32_t used = kTimerDuration;  // which of the three this match goes by
  if (was != standard && at<uint8_t>(t + kTimerByTeams)) {
    if (was == at<uint16_t>(t + kTimerDuration3)) used = kTimerDuration3;
    if (was == at<uint16_t>(t + kTimerDuration4)) used = kTimerDuration4;
  }
  int changed = put<uint16_t>(t + kTimerDuration, v[6]) + put<uint16_t>(t + kTimerDuration3, v[7]) + put<uint16_t>(t + kTimerDuration4, v[8]);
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

int put_mode(uint32_t m, const std::vector<float>& v, bool players) {
  int n = 0;
  if (players)  // not during a match: one with fewer players than the new rules ask for would end
    n += put<uint16_t>(m + kModeMinPlayers, v[1]) + put<uint16_t>(m + kModePrivateMinPlayers, v[2]) +
         put<uint16_t>(m + kModeMaxPlayers, v[3]) + put<uint8_t>(m + kModeMaxPerTeam, v[4]) + put<uint16_t>(m + kModeEndBelow, v[5]);
  uint32_t bricks = at<uint32_t>(m + kModeBricks), count = at<uint32_t>(m + kModeBricks + 4) >> 16 & 0x3fff;
  if (count > 500 || !can_read(bricks, count * 4)) return n;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t b = at<uint32_t>(bricks + 4 * i);
    if (!can_read(b, 0x80)) continue;
    uint32_t vtable = at<uint32_t>(b);
    if (vtable == game_addr(kTimerVtable)) n += put_timer(b, v);
    if (vtable == game_addr(kRoundVtable)) n += put<uint16_t>(b + kRounds, v[9]);
    if (vtable == game_addr(kTargetsVtable)) n += put<float>(b + kTargetsMinWait, v[10]) + put<float>(b + kTargetsMaxWait, v[11]);
  }
  return n;
}

int put_cooldowns(uint32_t a, const std::vector<float>& v) {  // v = index, then one per level of crafting
  auto fill = [&](uint32_t list) {
    uint32_t values = at<uint32_t>(list), count = at<uint32_t>(list + 4) >> 16 & 0x3fff;
    int n = 0;
    if (count + 1 != v.size() || !can_read(values, count * 4)) return n;
    for (uint32_t i = 0; i < count; ++i) n += put<float>(values + 4 * i, v[i + 1]);
    return n;
  };
  int n = fill(a + kAbilityCooldowns);
  uint32_t lists = at<uint32_t>(a + kAbilityValues);
  if ((at<uint32_t>(a + kAbilityValues + 4) >> 16 & 0x3fff) && can_read(lists, 8)) n += fill(lists);
  return n;
}

bool alive(const Object& o, uint32_t size) { return can_read(o.at, size) && at<uint32_t>(o.at) == o.vtable; }

}  // namespace

void rules_install() {
  InitializeCriticalSection(&g_lock);
  g_installed = hook_add(kApplySettings, &on_apply, nullptr) && hook_add(kReadMode, &on_read, &g_modes) &&
                hook_add(kReadAbility, &on_read, &g_abilities) && hook_add(kReadGlobals, &on_read, &g_globals);
  if (!g_installed) CLOG_W("rules: unknown game version, a server's new rules count after the next start");
}

void rules_set(const std::string& text) {
  if (!g_installed) return;
  Values v;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) {
    std::istringstream words(line);
    std::string kind;
    words >> kind;
    std::vector<float> n;
    for (float f; words >> f;) n.push_back(f);
    if (kind == "mode" && n.size() == 12) v.modes[static_cast<int>(n[0])] = n;
    if (kind == "cooldown" && n.size() > 1) v.cooldowns[static_cast<int>(n[0])] = n;
    if (kind == "global" && n.size() == 3) v.global = n;
  }
  Lock l;
  g_values = v;
  g_due = g_players_due = true;
}

void rules_tick(bool in_match) {
  if (!g_installed) return;
  std::vector<Object> modes, abilities, globals;
  Values v;
  {
    Lock l;
    if (g_read_at && GetTickCount() - g_read_at < kReadMs) return;
    g_read_at = 0;
    if (!(g_due || (g_players_due && !in_match)) || g_values.modes.empty() || g_modes.empty()) return;
    g_due = false;
    g_players_due = in_match;
    modes = g_modes, abilities = g_abilities, globals = g_globals, v = g_values;
  }
  int changed = 0, found[3] = {};
  for (auto& o : modes) {
    if (!can_read(o.at, kModeSize)) continue;
    auto m = v.modes.find(at<int>(o.at + kModeId));
    if (m != v.modes.end()) changed += put_mode(o.at, m->second, !in_match), ++found[0];
  }
  for (auto& o : abilities) {
    if (!alive(o, kAbilitySize)) continue;
    auto a = v.cooldowns.find(at<int>(o.at + kAbilityIndex));
    if (a != v.cooldowns.end()) changed += put_cooldowns(o.at, a->second), ++found[1];
  }
  for (auto& o : globals) {
    if (!alive(o, kGlobalsSize) || v.global.empty()) continue;
    changed += put<float>(o.at + kGlobalIdle, v.global[0]) + put<float>(o.at + kGlobalFinish, v.global[1]) +
               put<float>(o.at + kGlobalFinishWindow, v.global[2]);
    ++found[2];
  }
  CLOG_I("rules: %d values changed (%d of %u modes, %d of %u abilities, %d global)", changed, found[0], (unsigned)v.modes.size(),
         found[1], (unsigned)v.cooldowns.size(), found[2]);
  if (in_match) CLOG_I("rules: how many players a match takes follows after this one");
}

}  // namespace acrc
