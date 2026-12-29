#include "bots/abilities.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iterator>

namespace acr::bots {

namespace {

// MSB first within a byte; values are their little-endian bytes.
struct Writer {
  std::vector<uint8_t> out;
  size_t bits = 0;
  void bit(bool on) {
    if (bits % 8 == 0) out.push_back(0);
    if (on) out.back() |= uint8_t(0x80 >> (bits % 8));
    bits++;
  }
  void u8(uint8_t v) {
    for (int i = 7; i >= 0; i--) bit((v >> i) & 1);
  }
  void u16(uint16_t v) { u8(uint8_t(v)), u8(uint8_t(v >> 8)); }
  void u32(uint32_t v) { u16(uint16_t(v)), u16(uint16_t(v >> 16)); }
  void f32(float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    u32(v);
  }
  void zeros(int n) {
    while (n-- > 0) bit(false);
  }
};

struct Reader {
  const std::vector<uint8_t>& in;
  size_t at = 0;
  bool ok = true;
  uint8_t u8() {
    if (at + 8 > in.size() * 8) return ok = false, uint8_t(0);
    uint8_t v = 0;
    for (int i = 0; i < 8; i++, at++) v = uint8_t(v << 1 | ((in[at / 8] >> (7 - at % 8)) & 1));
    return v;
  }
  uint16_t u16() {
    uint16_t lo = u8();
    return uint16_t(lo | u8() << 8);
  }
  uint32_t u32() {
    uint32_t lo = u16();
    return lo | uint32_t(u16()) << 16;
  }
  float f32() {
    uint32_t v = u32();
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
};

constexpr float kCloudUnit = 200.0f;     // positions are in 1/200 m
constexpr size_t kCloudBytes = 37;       // the recorded length; what follows the last value has no meaning
constexpr uint32_t kKnifeEffect = 0xe7511334u;
constexpr float kKnifeRecovery = 2.0f;

std::vector<uint8_t> two(uint32_t a, uint32_t b) {
  Writer w;
  w.u32(a), w.u32(b);
  return w.out;
}

const AbilityInfo kStandard[][3] = {
    {{kAbilityKnives, "throwing knives", 17, 50, 2.8f, 80, 2800, 0},
     {kAbilityKnives, "throwing knives", 17, 45, 3.2f, 75, 3200, 0},
     {kAbilityKnives, "throwing knives", 17, 40, 3.5f, 70, 3500, 0}},
    {{kAbilitySmoke, "a smoke bomb", 20, 60, 3.0f, 3.2f, 530, 4750},
     {kAbilitySmoke, "a smoke bomb", 20, 55, 3.5f, 3.4f, 530, 5250},
     {kAbilitySmoke, "a smoke bomb", 20, 45, 3.8f, 3.6f, 530, 5550}},
    {{kAbilityFirecrackers, "firecrackers", 11, 75, 4.0f, 5.0f, 4030, 4080},
     {kAbilityFirecrackers, "firecrackers", 11, 70, 4.5f, 5.5f, 4530, 4580},
     {kAbilityFirecrackers, "firecrackers", 11, 60, 5.0f, 6.0f, 5030, 5080}},
    {{kAbilityDisguise, "a disguise", 5, 60, 15, 0, 15000, 0},
     {kAbilityDisguise, "a disguise", 5, 55, 18, 0, 18000, 0},
     {kAbilityDisguise, "a disguise", 5, 45, 20, 0, 20000, 0}},
    {{kAbilityTripwire, "a tripwire bomb", 9, 90, 2.5f, 2.0f, 500, 4070},
     {kAbilityTripwire, "a tripwire bomb", 9, 80, 2.5f, 2.1f, 500, 4070},
     {kAbilityTripwire, "a tripwire bomb", 9, 75, 2.5f, 2.2f, 500, 4070}},
    {{kAbilityClosure, "closure", 9, 50, 5.0f, 20, 5000, 0},
     {kAbilityClosure, "closure", 9, 45, 5.8f, 25, 5800, 0},
     {kAbilityClosure, "closure", 9, 40, 6.5f, 30, 6500, 0}},
    {{kAbilityMorph, "morph", 15, 60, 0, 3.2f, 480, 0},
     {kAbilityMorph, "morph", 15, 55, 0, 3.6f, 480, 0},
     {kAbilityMorph, "morph", 15, 45, 0, 4.0f, 480, 0}},
    // seconds: how long it runs at most. The reach for the civilian is a guess; recorded: 1 to 4 m.
    {{kAbilityDecoy, "a decoy", 5, 50, 10, 6, 10000, 0},
     {kAbilityDecoy, "a decoy", 5, 45, 12, 6, 12000, 0},
     {kAbilityDecoy, "a decoy", 5, 40, 15, 6, 15000, 0}},
    // strength: the reach for the civilian.
    {{kAbilityBodyguard, "a bodyguard", 15, 50, 8, 15, 8000, 0},
     {kAbilityBodyguard, "a bodyguard", 15, 45, 10, 15, 10000, 0},
     {kAbilityBodyguard, "a bodyguard", 15, 40, 12, 15, 12000, 0}},
    // strength: its range in the game settings. Recorded hits were made from 1.8 m whatever that was set to.
    {{kAbilityCharge, "charge", 20, 90, 2.0f, 2, 2000, 0},
     {kAbilityCharge, "charge", 20, 80, 2.0f, 2, 2000, 0},
     {kAbilityCharge, "charge", 20, 75, 2.0f, 2, 2000, 0}},
    {{kAbilityTeleport, "teleport", 22, 90, 2.5f, 35, 21640, 0},
     {kAbilityTeleport, "teleport", 22, 80, 2.0f, 40, 21640, 0},
     {kAbilityTeleport, "teleport", 22, 75, 1.5f, 45, 21640, 0}},
    {{kAbilityPoison, "poison", 22, 90, 6.5f, 1.5f, 6470, 0},
     {kAbilityPoison, "poison", 22, 80, 5.0f, 1.5f, 4970, 0},
     {kAbilityPoison, "poison", 22, 75, 3.5f, 1.5f, 3470, 0}},
    {{kAbilityMute, "mute", 20, 90, 1.5f, 6.0f, 1500, 0},
     {kAbilityMute, "mute", 20, 80, 1.8f, 6.5f, 1800, 0},
     {kAbilityMute, "mute", 20, 75, 2.1f, 7.0f, 2100, 0}},
    // seconds: standing still that long makes the shot a sure hit. The reach is a guess: recorded hits
    // from 4.4 to 10.6 m, aims from up to 23 m.
    {{kAbilityGun, "the hidden gun", 17, 90, 2.0f, 15, 450, 0},
     {kAbilityGun, "the hidden gun", 17, 80, 1.5f, 15, 450, 0},
     {kAbilityGun, "the hidden gun", 17, 75, 1.0f, 15, 450, 0}},
};
// What the server's rules make of it.
AbilityInfo g_abilities[std::size(kStandard)][3];
bool g_abilities_set = false;

AbilityInfo* find_ability(uint32_t id, int craft) {
  if (!g_abilities_set) std::copy(&kStandard[0][0], &kStandard[0][0] + std::size(kStandard) * 3, &g_abilities[0][0]), g_abilities_set = true;
  for (auto& a : g_abilities)
    if (a[0].id == id) return &a[std::max(0, std::min(2, craft))];
  return nullptr;
}

}  // namespace

const AbilityInfo* ability_info(uint32_t id, int craft) { return find_ability(id, craft); }

void ability_rule(uint32_t id, int craft, float cooldown, float seconds, float strength) {
  AbilityInfo* a = find_ability(id, craft);
  if (!a) return;
  *a = (&kStandard[0][0])[a - &g_abilities[0][0]];
  if (cooldown >= 0) a->cooldown = cooldown;
  if (strength >= 0) a->strength = strength;
  if (seconds < 0) return;
  // What is timed by it moves along: all but the "off" message of what is thrown or cast.
  int64_t more = std::llround((double(seconds) - a->seconds) * 1000);
  a->seconds = seconds;
  if (a->cloud_ms) a->cloud_ms = uint64_t(std::max<int64_t>(500, int64_t(a->cloud_ms) + more));
  if (a->on_ms > 600 && id != kAbilityTeleport) a->on_ms = uint64_t(std::max<int64_t>(500, int64_t(a->on_ms) + more));
}

// Only abilities bots can use; more sets follow with more abilities.
static const Loadout kLoadouts[] = {
    {"Beginner", {kAbilityDisguise, 0}},
    {"Trapper", {kAbilityTripwire, kAbilityDisguise}},
    {"Gatekeeper", {kAbilityClosure, kAbilityFirecrackers}, 2},
    {"Blender", {kAbilityDisguise, kAbilityMorph}, 1},
    {"Stalker", {kAbilityDisguise, kAbilityKnives}, 1},
    {"Runner", {kAbilityClosure, kAbilitySmoke}, 2, true},
    {"Chaser", {kAbilityKnives, kAbilityFirecrackers}, 2},
    {"Poisoner", {kAbilityPoison, kAbilityDisguise}, 1},
    {"Escape artist", {kAbilitySmoke, kAbilityKnives}, 3, true},
    {"Disruptor", {kAbilitySmoke, kAbilityFirecrackers}, 2},
    {"Ghost", {kAbilityTeleport, kAbilityDisguise}, 1},
    {"Marksman", {kAbilityGun, kAbilityDisguise}, 3, true},
    {"Silencer", {kAbilityMute, kAbilityKnives}},
    {"Illusionist", {kAbilityDecoy, kAbilitySmoke}, 2, true},
    {"Vanguard", {kAbilityCharge, kAbilitySmoke}, 2},
    {"Guarded", {kAbilityBodyguard, kAbilityFirecrackers}, 3, true},
};

const Loadout* find_loadout(const std::string& name) {
  for (auto& s : kLoadouts) {
    size_t i = 0;
    while (i < name.size() && s.name[i] && std::tolower((unsigned char)name[i]) == std::tolower((unsigned char)s.name[i])) i++;
    if (i && i == name.size()) return &s;
  }
  return nullptr;
}

std::string loadout_names() {
  std::string out;
  for (auto& s : kLoadouts) out += (out.empty() ? "" : ", ") + std::string(s.name);
  return out;
}

int loadout_number(const Loadout* set) {
  for (size_t i = 0; i < std::size(kLoadouts); i++)
    if (&kLoadouts[i] == set) return int(i) + 1;
  return 0;
}

const Loadout* loadout_at(int number) {
  return number > 0 && size_t(number) <= std::size(kLoadouts) ? &kLoadouts[number - 1] : nullptr;
}

int loadout_count() { return int(std::size(kLoadouts)); }

uint32_t mode_kind(uint32_t mode) {
  switch (mode) {
    case 1:   // Easy Deathmatch
    case 4:   // Wanted
    case 6:   // Assassinate
    case 9:   // Deathmatch
    case 15:  // Steal
      return 1;
    case 2:   // Chest Capture
    case 7:   // Escort
    case 12:  // Manhunt
    case 14:  // Artifact Assault
    case 16:  // Corruption: the hunters work together
      return 2;
  }
  return 0;
}

const Loadout* pick_loadout(int level, uint32_t seed, const std::vector<const Loadout*>& taken, uint32_t kind) {
  static const Loadout none = {"empty", {0, 0}};
  std::vector<const Loadout*> fits, fresh;
  bool pair = false;
  for (auto& s : kLoadouts) {
    bool ok = true;
    for (uint32_t id : s.abilities) ok &= !id || level <= 0 || level >= ability_info(id)->level;
    if (!ok) continue;
    if (s.abilities[1] && !pair) pair = true, fits.clear();  // nobody leaves a slot empty by choice
    fits.push_back(&s);
  }
  if (fits.empty()) return &none;
  for (auto* s : fits)
    if (std::find(taken.begin(), taken.end(), s) == taken.end()) fresh.push_back(s);
  auto& from = fresh.empty() ? fits : fresh;
  if (kind && seed % 4) {  // three times in four
    std::vector<const Loadout*> best;
    for (auto* s : from)
      if (s->suits & kind) best.push_back(s);
    if (!best.empty()) return best[seed / 4 % best.size()];
  }
  if (kind) seed /= 4;
  return from[seed % from.size()];
}

int craft_level(int level) { return level >= 45 ? 2 : level >= 30 ? 1 : 0; }

int playing_level(int bot_level, int players_level) {
  return bot_level > 0 && players_level > 0 ? std::min(bot_level, players_level + 10) : bot_level;
}

std::vector<uint8_t> civilian_args(uint32_t ability) {
  return {uint8_t(ability == kAbilityBodyguard ? 0x3f : 0x33), 0, 0, 0, 0x80, 0x80};
}

std::vector<uint8_t> decoy_args(uint32_t ability, uint32_t user, uint32_t from) {
  Writer w;
  w.bit(true), w.u32(user), w.bit(true), w.u32(from);
  // The rest was the same in both recordings of a decoy; what it says isn't known.
  static const uint8_t decoy[] = {0x17, 0x40, 0x00, 0x00, 0x08, 0x10, 0x40, 0x00, 0x20, 0x2f, 0xc0, 0x3f, 0xff, 0xff, 0xff, 0xd5, 0x22, 0x03, 0xf0, 0x00};
  static const uint8_t guard[] = {0x19, 0x80, 0x00, 0x00, 0x08, 0x10, 0x80, 0x00, 0x00, 0x10, 0x40, 0x0f, 0xc0, 0x00, 0x00, 0x15, 0x22, 0x03, 0xf0, 0x00};
  const uint8_t* rest = ability == kAbilityBodyguard ? guard : decoy;
  for (int i = 5; i >= 0; i--) w.bit(rest[0] >> i & 1);
  for (size_t i = 1; i < sizeof decoy; i++) w.u8(rest[i]);
  return w.out;
}

std::vector<uint8_t> charge_state(float fx, float fy) {
  Writer w;
  for (uint8_t b : {0x04, 0x2b, 0x07, 0x12, 0x00, 0x01, 0x14}) w.u8(b);
  w.f32(fx), w.f32(fy), w.f32(0), w.f32(0);
  return w.out;
}

std::vector<std::pair<uint32_t, bool>> Streaks::count(Event e) {
  std::vector<std::pair<uint32_t, bool>> out;
  if (e == Kill || e == Stun) {
    if (e == Kill) {
      lost = 0;
      if (loss_on) loss_on = false, out.push_back({loss, false});
    }
    if (kills_on) {
      if (e == Kill) kills_on = false, won = 0, out.push_back({kills, false});
    } else if (++won >= (kills == kStreakThreeKills ? 2 : 4) && kills) {
      kills_on = true, out.push_back({kills, true});
    }
    return out;
  }
  won = 0;
  if (e == Death && kills_on) kills_on = false, out.push_back({kills, false});
  if (++lost >= 5 && loss && !loss_on) loss_on = true, out.push_back({loss, true});
  return out;
}

Streaks pick_streaks(int level, uint32_t seed) {
  if (!level) level = 50;
  Streaks s;
  if (level >= 8) s.kills = seed & 1 ? kStreakFiveKills : kStreakThreeKills;
  const uint32_t losses[] = {kStreakTracker, kStreakCooldowns, kStreakLuckyShot};  // unlocked at 6, 13 and 19
  if (level >= 6) s.loss = losses[(seed >> 1) % (level >= 19 ? 3u : level >= 13 ? 2u : 1u)];
  return s;
}

std::vector<uint8_t> ability_args(uint32_t id, bool on, uint32_t user, const AbilityUse& use, int craft) {
  Writer w;
  if (on && id == kAbilityKnives) {
    const AbilityInfo* a = ability_info(id, craft);
    w.u16(20);
    w.u32(user), w.u32(use.target);
    w.f32(a->seconds), w.f32(a->strength), w.f32(kKnifeRecovery);
  } else if (on && id == kAbilityClosure) {
    w.u16(uint16_t(9 + 4 * use.breakers.size()));
    w.f32(ability_info(id, craft)->seconds), w.f32(use.now_s);
    w.u8(uint8_t(use.breakers.size()));
    for (uint32_t b : use.breakers) w.u32(b);
  } else if (on && id == kAbilityMute) {
    const AbilityInfo* a = ability_info(id, craft);
    w.u16(uint16_t(17 + 4 * use.players.size()));
    w.f32(a->seconds), w.f32(a->strength), w.f32(use.now_s), w.f32(kMutedSpeed);
    w.u8(uint8_t(use.players.size()));
    for (uint32_t p : use.players) w.u32(p);
  } else if (on && (id == kAbilityDecoy || id == kAbilityBodyguard)) {
    w.u16(8), w.u32(user), w.u32(use.npc);
  } else if (on && id == kAbilityCharge) {
    w.u16(8), w.u32(user), w.f32(0.2f);
  } else if (on && id == kAbilityPoison) {
    w.u16(4), w.f32(ability_info(id, craft)->seconds);
  } else {
    w.u16(0);
  }
  w.bit(on);
  w.u32(id), w.u32(user);
  return w.out;
}

// {bits 11, u16 length, u8 count, count x {u32 ability, u32 user, the ability's own data}}. The data carries no
// length of its own, so everything has to add up.
bool read_active_abilities(const std::vector<uint8_t>& ds2, std::vector<ActiveAbility>* out) {
  out->clear();
  if (ds2.empty() || (ds2[0] & 0xc0) != 0xc0) return false;
  Reader r{ds2};
  r.at = 2;
  size_t length = r.u16(), start = r.at;
  int count = r.u8();
  while (r.ok && count-- > 0) {
    ActiveAbility a;
    a.id = r.u32(), a.user = r.u32();
    if (a.id == kAbilityKnives) {
      r.at += 20 * 8;
    } else if (a.id == kAbilityCharge) {
      r.at += 8 * 8;
    } else if (a.id == kAbilityDecoy || a.id == kAbilityBodyguard) {
      r.at += 4 * 8;
      a.npc = r.u32();
    } else if (a.id == kAbilityPoison) {
      r.at += 4 * 8;
    } else if (a.id == kAbilityMute) {
      a.seconds = r.f32(), a.radius = r.f32(), a.at = r.f32();
      r.at += 4 * 8;
      for (int n = r.u8(); r.ok && n > 0; n--) a.players.push_back(r.u32());
    } else if (a.id == kAbilityClosure) {
      r.at += 8 * 8;
      for (int n = r.u8(); r.ok && n > 0; n--) a.breakers.push_back(r.u32());
    }
    out->push_back(a);
  }
  if (r.ok && r.at - start == length * 8) return true;
  out->clear();
  return false;
}

Cloud make_cloud(uint32_t ability, const Spot& at, uint32_t user, int craft, float now_s) {
  Cloud c;
  c.at = at;
  c.user = user;
  const AbilityInfo* a = ability_info(ability, craft);
  if (ability == kAbilityFirecrackers) c.kind = kFirecrackerCloud, c.radius = 12, c.slow = a->seconds, c.delay = 0;
  else c.radius = a->strength;
  c.inner = a->strength;
  if (ability == kAbilityTripwire) {
    static const float arming[] = {5.0f, 4.2f, 3.5f};
    c.kind = kTripwireCloud, c.inner = 2.5f, c.delay = arming[std::max(0, std::min(2, craft))];
  }
  c.seconds = a->seconds;
  if (ability != kAbilityFirecrackers) c.thrown_ms = uint16_t(uint64_t(std::llround(double(now_s) * 1000)) & 0xffff);
  return c;
}

std::vector<uint8_t> cloud_data(const Cloud& c) {
  Writer w;
  w.u8(1), w.u8(0);
  w.zeros(3);
  w.u8(0x0e);
  w.u8(c.kind);
  for (float v : {c.at.x, c.at.y, c.at.z}) w.u16(uint16_t(int16_t(std::lround(v * kCloudUnit))));
  w.u32(c.user);
  for (float v : {c.radius, c.inner, c.seconds, c.slow, c.delay}) w.f32(v);
  w.u16(c.thrown_ms);
  w.zeros(int(kCloudBytes * 8 - w.bits));
  return w.out;
}

bool read_cloud(const std::vector<uint8_t>& data, Cloud* c) {
  Reader r{data};
  r.at = 16 + 3;
  if (r.u8() != 0x0e) return false;
  c->kind = r.u8() | 1;  // 0, 2 and 4 are the same clouds, thrown with nobody in their range yet
  c->at.x = float(int16_t(r.u16())) / kCloudUnit;
  c->at.y = float(int16_t(r.u16())) / kCloudUnit;
  c->at.z = float(int16_t(r.u16())) / kCloudUnit;
  c->user = r.u32();
  c->radius = r.f32(), c->inner = r.f32(), c->seconds = r.f32(), c->slow = r.f32(), c->delay = r.f32();
  c->thrown_ms = r.u16();
  return r.ok && (c->kind == kSmokeCloud || c->kind == kFirecrackerCloud || c->kind == kTripwireCloud) && c->radius > 0 && c->radius < 50 &&
         c->seconds > 0 && c->seconds < 30 && c->delay >= 0 && c->delay < 10;
}

std::vector<uint8_t> knife_hit_args(uint32_t user, int craft) {
  Writer w;
  w.u32(kKnifeEffect);
  w.f32(ability_info(kAbilityKnives, craft)->seconds), w.f32(kKnifeRecovery);
  w.u32(user);
  return w.out;
}

std::vector<uint8_t> knife_slow_args(uint32_t user) { return two(user ? kKnifeEffect : 0, user); }

std::vector<uint8_t> ability_sound_args(uint16_t sound, uint32_t at) {
  Writer w;
  w.u16(sound), w.u32(at);
  return w.out;
}

std::vector<uint8_t> smoke_stun_update(float now_s, float seconds, uint32_t user, uint8_t kind) {
  Writer w;
  // 1, then the skip code for member 24.
  for (char b : {1, 0, 0, 0, 0, 1, 1, 0, 0, 1}) w.bit(b != 0);
  w.f32(now_s), w.f32(seconds);
  w.u32(kind == kTripwireCloud ? 0x64 : 0x4e);
  w.u32(user);
  w.zeros(6);
  return w.out;
}

std::vector<uint8_t> disguise_update(uint8_t character, bool on) {
  return {0x89, character, 0xff, uint8_t(on ? 3 : 4), 0x81, 0x80};
}

std::vector<uint8_t> throw_state(uint32_t ability, uint32_t target, float dx, float dy, float dz) {
  Writer w;
  w.u8(0x04);
  if (ability != kAbilityKnives) {
    w.u8(ability == kAbilitySmoke ? 0x26 : ability == kAbilityTripwire ? 0x28 : 0x27);
    for (uint8_t b : {0x07, 0x07, 0x00, 0x01, 0x18, 0, 0, 0, 0, 0}) w.u8(b);
    return w.out;
  }
  for (uint8_t b : {0x2c, 0x07, 0x18, 0x00, 0x02, 0x24, 0x01}) w.u8(b);
  w.u32(target);
  w.u8(0x14);
  w.f32(dx), w.f32(dy), w.f32(dz);
  w.u32(0);
  return w.out;
}

std::vector<uint8_t> gun_aim_state(uint32_t target) {
  Writer w;
  for (uint8_t b : {0x04, 0x41, 0x07, 0x07, 0x00, 0x01, 0x18, 0x01}) w.u8(b);
  w.u32(target);
  return w.out;
}

std::vector<uint8_t> gun_shot_state(uint32_t target, const Spot& chest) {
  Writer w;
  for (uint8_t b : {0x04, 0x54, 0x27, 0x07, 0x19, 0x00, 0x03, 0x14}) w.u8(b);
  w.f32(chest.x), w.f32(chest.y), w.f32(chest.z);
  w.zeros(6 * 8);
  w.u8(0x06);
  w.u32(target);
  return w.out;
}

std::vector<uint8_t> gun_lost_state() { return {0x04, 0x54, 0x26, 0x01, 0x00, 0x00}; }

std::vector<uint8_t> gun_away_state() { return {0x04, 0x09, 0x01, 0x07, 0x03, 0x00, 0x01, 0x22, 0x00}; }

std::vector<uint8_t> smoke_victim_state() {
  std::vector<uint8_t> s{0x04, 0x51, 0x07, 0x23, 0x00, 0x04, 0x26, 0x67, 0x9d, 0xf4, 0xbc};
  s.resize(40);
  s[15] = 0x24;
  s[21] = 0x14;
  s[39] = 0x01;
  return s;
}

}  // namespace acr::bots
