#include "services/rules.h"
#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <set>
#include <sstream>
#include <utility>
#include "core/lzo.h"

namespace acr {
namespace {

const uint8_t kMagic[8] = {0x33, 0xaa, 0xfb, 0x57, 0x99, 0xfa, 0x04, 0x10};
constexpr size_t kChunk = 0x8000, kRecord = 48, kNameSize = 40;

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
void put32(std::string& s, uint32_t v) {
  for (int i = 0; i < 4; i++) s.push_back((char)(v >> 8 * i));
}

const char* const kLines[] = {
#include "services/rules_table.inc"
};

struct Lists {
  std::vector<RuleMode> modes;
  std::vector<std::pair<std::string, int>> abilities;  // key, Index
  std::set<std::string> tags;  // the last parts of all paths: what index() has to look at
};
const Lists& lists() {
  static const Lists all = [] {
    // Not rules of their own, but tidy() keeps them in line with the rules.
    Lists l;
    l.tags = {"GameMode.MaxPlayersPerTeam", "GameMode.PlayerThresholdForEndSession", "SpawnMateCloseRampStart", "SpawnMateFarRampEnd",
              "SpawnTargetCloseRampStart", "SpawnTargetFarRampEnd", "SpawnAssassinCloseRampStart", "SpawnAssassinFarRampEnd",
              "ThreatmeterwarningThreshold", "ADBFinalValue"};
    for (const char* line : kLines) {
      std::istringstream in(line);
      std::string kind, w;
      RuleMode m;
      int n = 0;
      in >> kind;
      if (kind == "mode" && in >> m.key >> m.engine >> m.id) l.modes.push_back(m);
      if (kind == "ability" && in >> w >> n) l.abilities.push_back({w, n});
      while (in >> w)
        if (size_t slash = w.rfind('/'); slash != std::string::npos) l.tags.insert(w.substr(slash + 1, w.find('#', slash) - slash - 1));
    }
    return l;
  }();
  return all;
}

std::vector<std::string> split(const std::string& s, char by) {
  std::vector<std::string> out(1);
  for (char c : s) {
    if (c == by) out.emplace_back();
    else out.back().push_back(c);
  }
  return out;
}
std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
double scale(int decimals) { return decimals == 2 ? 100 : decimals == 1 ? 10 : 1; }

// "Ability*" covers "AbilityTrap".
bool part_fits(const std::string& want, const std::string& part) {
  if (!want.empty() && want.back() == '*') return part.compare(0, want.size() - 1, want, 0, want.size() - 1) == 0;
  return want == part;
}
bool path_fits(const std::string& want, const std::string& path) {
  auto a = split(want, '/'), b = split(path, '/');
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (!part_fits(a[i], b[i])) return false;
  return true;
}

std::string plain(double v) {
  char t[32];
  std::snprintf(t, sizeof t, "%.7g", v);
  return t;
}

}  // namespace

std::vector<BundleEntry> read_bundle(const std::vector<uint8_t>& gs) {
  // Directory: 48-byte records (40-byte name, 8 digits of size), then a 48-byte terminator, then the entries.
  auto is_name = [&](size_t p) { return p + kRecord <= gs.size() && (std::islower(gs[p]) || std::isdigit(gs[p]) || gs[p] == '_'); };
  std::vector<BundleEntry> list;
  size_t o = !is_name(0) && is_name(4) ? 4 : 0;  // saved with its 4-byte length prefix
  for (; is_name(o) && list.size() < 1000; o += kRecord) {
    const char* rec = reinterpret_cast<const char*>(gs.data() + o);
    std::string digits(rec + kNameSize, strnlen(rec + kNameSize, 8));
    if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c); })) break;
    BundleEntry e;
    e.name.assign(rec, strnlen(rec, kNameSize));
    e.record = o;
    e.size = std::strtoul(digits.c_str(), nullptr, 10);
    list.push_back(e);
  }
  size_t at = o + kRecord;
  for (auto& e : list) {
    if (at > gs.size() || e.size > gs.size() - at) return {};
    e.data = gs.data() + at;
    at += e.size;
  }
  return list;
}

bool unpack_entry(const BundleEntry& e, std::string& xml) {
  const uint8_t* p = e.data;
  if (e.size < 19 || std::memcmp(p + 4, kMagic, 8) != 0 || p[14] != 2) return false;
  size_t total = le32(p), o = 19;
  xml.clear();
  if (total > (16u << 20)) return false;
  while (xml.size() < total) {
    if (o + 13 > e.size) return false;
    size_t packed = le32(p + o + 1), plain = le32(p + o + 5);
    if (packed > e.size - o - 13 || plain > total - xml.size() || !plain) return false;
    if (!lzo2a(p + o + 13, packed, plain, xml)) return false;
    o += 13 + packed;
  }
  return true;
}

std::string pack_entry(const std::string& xml) {
  std::string out;
  put32(out, (uint32_t)xml.size());
  out.append(reinterpret_cast<const char*>(kMagic), 8).append("\x01\x00\x02", 3);
  put32(out, kChunk);
  for (size_t i = 0; i < xml.size(); i += kChunk) {
    size_t n = std::min(kChunk, xml.size() - i);
    std::string packed = lzo2a_pack(reinterpret_cast<const uint8_t*>(xml.data()) + i, n);
    if (packed.size() > n) return "";  // the game's buffer has room for n
    out.push_back(1);
    put32(out, (uint32_t)packed.size());
    put32(out, (uint32_t)n);
    put32(out, (uint32_t)adler32(0, reinterpret_cast<const Bytef*>(packed.data()), (uInt)packed.size()));
    out += packed;
  }
  return out;
}

const std::vector<RuleMode>& rule_modes() { return lists().modes; }

uint32_t rule_id(const std::string& key) {  // also in tools/rules_gen.py and client/menu/levels.as
  uint64_t h = 7;
  for (unsigned char c : key) h = (h * 131 + c) % 2147483629;
  return (uint32_t)h;
}

// Finds the numbers in one entry of the bundle.
void GameRules::index(size_t entry, const std::string& name, const std::string& xml) {
  const Lists& l = lists();
  std::string group = name, object;
  for (auto& [start, as] : {std::pair<const char*, const char*>{"gamemodeparams_", "params"}, {"gamemode_", "mode"}})
    if (name.compare(0, strlen(start), start) == 0 && group == name) {
      for (auto& m : l.modes)
        if (name.substr(strlen(start)) == m.engine) object = m.key;
      if (object.empty()) return;  // training and the tutorials
      group = as;
    }
  for (auto& [n, as] : {std::pair<const char*, const char*>{"globalparams", "global"}, {"warehouse", "item"}, {"scorebonusmanager", "bonus"},
                        {"levelxpmanager", "xp"}, {"unlockablemanager", "unlock"}, {"challengerewardmanager", "challenge"}})
    if (name == n) group = as;
  if (group == name) return;

  std::string cls, bonus;  // of the item in the warehouse
  bool level = false;      // inside a condition that asks for a level
  auto add = [&](const std::string& tag, size_t at, size_t end) {
    Value v;
    v.entry = entry, v.at = at, v.size = end - at;
    std::string text = xml.substr(at, end - at);
    char* rest = nullptr;
    v.standard = std::strtod(text.c_str(), &rest);
    v.yes_no = text == "true" || text == "false";
    if (v.yes_no) v.standard = text == "true";
    else if (rest == text.c_str()) return;
    v.whole = v.yes_no || text.find('.') == std::string::npos;
    uint32_t n = (uint32_t)values_.size();
    values_.push_back(v);
    paths_[group + "/" + (object.empty() ? "" : object + "/") + tag].push_back(n);
    if (group == "item" && tag == "Price") paths_["class/" + cls + "/Price"].push_back(n);
  };
  for (size_t p = xml.find('<'); p != std::string::npos; p = xml.find('<', p + 1)) {
    size_t end = xml.find('>', p);
    if (end == std::string::npos) break;
    size_t n = p + 1;
    while (n < end && (std::isalnum((unsigned char)xml[n]) || xml[n] == '_')) n++;
    std::string tag = xml.substr(p + 1, n - p - 1);
    // The place of the text in attr="..." of this tag
    auto attribute = [&](const char* attr, size_t& from, size_t& to) {
      std::string open = std::string(" ") + attr + "=\"";
      from = xml.find(open, n);
      if (from == std::string::npos || from > end) return false;
      from += open.size();
      to = xml.find('"', from);
      return to != std::string::npos && to < end;
    };
    size_t from, to;
    if (group == "mode") {
      std::string brick = tag;
      if (tag == "GBrick_Respawn") {  // others put the players in when the match starts
        if (!attribute("UseDeathRespawnRule", from, to) || xml.compare(from, 4, "true") != 0) continue;
        brick = "Death";
      }
      for (auto t = l.tags.lower_bound(brick + "."); t != l.tags.end() && t->compare(0, brick.size() + 1, brick + ".") == 0; ++t)
        if (attribute(t->c_str() + brick.size() + 1, from, to)) add(*t, from, to);
      continue;
    }
    if (tag == "Reference" && attribute("objID", from, to)) bonus = xml.substr(from, to - from);
    if (group == "item" && attribute("memberName", from, to) && xml.compare(from, to - from, "UnlockableReferenceList") == 0) cls = tag, object.clear();
    if (group == "unlock" && attribute("memberName", from, to) && tag.compare(0, 15, "UnlockCondition") == 0) level = tag == "UnlockConditionLevel";
    if (tag.empty() || !attribute("value", from, to)) continue;
    if (tag == "Index") {
      std::string number = xml.substr(from, to - from);
      if (group == "item" && object.empty()) object = number;
      if (group == "bonus") object = bonus, bonus_index_[bonus] = std::atoi(number.c_str());
      continue;
    }
    if (!l.tags.count(tag) || (group == "unlock" && !level)) continue;
    if ((group == "item" || group == "bonus") && object.empty()) continue;
    add(tag, from, to);
  }
}

std::vector<uint32_t> GameRules::places(const std::string& path) const {
  size_t hash = path.find('#');
  std::string name = path.substr(0, hash);
  std::vector<uint32_t> out;
  if (name.find('*') == std::string::npos) {
    if (auto p = paths_.find(name); p != paths_.end()) out = p->second;
  } else {
    std::string start = name.substr(0, name.find('*'));
    for (auto p = paths_.lower_bound(start); p != paths_.end() && p->first.compare(0, start.size(), start) == 0; ++p)
      if (path_fits(name, p->first)) out.insert(out.end(), p->second.begin(), p->second.end());
  }
  if (hash == std::string::npos) return out;
  size_t which = std::strtoul(path.c_str() + hash + 1, nullptr, 10);
  if (which < 1 || which > out.size()) return {};
  return {out[which - 1]};
}

// prefix and object: "ability.poison." and "642"; the rule's places with @ are those of the object.
void GameRules::add_rule(const std::string& line, const std::string& prefix, const std::string& object) {
  auto f = split(line, '|');
  if (f.size() < 5) return;
  for (auto& s : f) s = trim(s);
  Rule r;
  r.key = f[0] == "@" ? prefix + object : prefix + f[0];
  r.title = f[0] == "@" ? f[3] + " " + object : f[3];
  r.id = rule_id(r.key);
  r.unit = f[1];
  if (std::isdigit((unsigned char)r.unit.back())) r.decimals = r.unit.back() - '0', r.unit.pop_back();
  double low = 0, high = 0;
  std::istringstream(f[2]) >> low >> high;
  r.min = (int)std::lround(low * scale(r.decimals)), r.max = (int)std::lround(high * scale(r.decimals));
  if (f.size() > 5) r.least = std::strtod(f[5].c_str() + f[5].find('=') + 1, nullptr);
  bool own = false;  // the server's
  std::istringstream where(f[4]);
  for (std::string path; where >> path;) {
    if (path.compare(0, 6, "server") == 0) {
      own = true;
      if (path.size() > 7) r.standard = std::atoi(path.c_str() + 7);
      continue;
    }
    for (size_t at; (at = path.find('@')) != std::string::npos;) path.replace(at, 1, object);
    auto more = places(path);
    r.places.insert(r.places.end(), more.begin(), more.end());
  }
  if (r.places.empty() && !own) return;
  if (r.unit == "%") r.standard = 100;
  else if (r.unit == "o") r.standard = 0;
  else if (!own) r.standard = (int)std::lround(values_[r.places[0]].standard * scale(r.decimals) / (r.unit == "M" ? 60 : 1));
  by_key_[r.key] = by_id_[r.id] = rules_.size();
  rules_.push_back(r);
}

void GameRules::add_rules() {
  const Lists& l = lists();
  std::string page;
  for (const char* line : kLines) {
    if (line[0] == '[') {
      page = std::string(line + 1, strlen(line) - 2);
    } else if (page.compare(0, 5, "mode.") == 0) {
      for (auto& m : l.modes) add_rule(line, "mode." + m.key + ".", m.key);
    } else if (page == "ability") {
      for (auto& a : l.abilities) add_rule(line, "ability." + a.first + ".", std::to_string(a.second));
    } else if (page == "level") {
      for (size_t n = 2; paths_.count("xp/XP") && n <= paths_["xp/XP"].size(); n++) add_rule(line, "level.", std::to_string(n));
    } else if (!page.empty()) {
      add_rule(line, "", "");
    }
  }
  // The bonuses by what the game shows for them; those it doesn't show stay as they are.
  for (auto& b : bonus_index_)
    if (auto v = places("bonus/" + b.first + "/ADBFinalValue"); v.size() == 1 && values_[v[0]].standard > 0)
      add_rule(std::to_string(b.second) + " | p0 | 0 30000 | BONUS " + std::to_string(b.second) + " | bonus/" + b.first + "/ADBFinalValue", "bonus.", "");
}

bool GameRules::load(const std::vector<uint8_t>& gs, std::string* error) {
  gs_ = gs;
  rules_.clear(), by_key_.clear(), by_id_.clear(), paths_.clear(), bonus_index_.clear(), values_.clear(), changed_.clear();
  std::vector<BundleEntry> entries = read_bundle(gs_);
  std::string xml, wrong = entries.empty() ? "the game settings file is not a bundle" : "";
  for (size_t i = 0; i < entries.size() && wrong.empty(); i++) {
    if (unpack_entry(entries[i], xml)) index(i, entries[i].name, xml);
    else wrong = "can't read " + entries[i].name + " in the game settings file";
  }
  if (!wrong.empty()) *error = wrong, values_.clear(), paths_.clear(), bonus_index_.clear();
  add_rules();
  update();
  return wrong.empty();
}

const GameRules::Rule* GameRules::find(const std::string& key) const {
  auto i = by_key_.find(key);
  return i == by_key_.end() ? nullptr : &rules_[i->second];
}
const GameRules::Rule* GameRules::find(uint32_t id) const {
  auto i = by_id_.find(id);
  return i == by_id_.end() ? nullptr : &rules_[i->second];
}

int GameRules::value(const Rule& r) const {
  if (r.places.empty() || r.unit == "%" || r.unit == "o") {
    auto c = changed_.find(r.key);
    return c == changed_.end() ? r.standard : c->second;
  }
  return (int)std::lround(now_[r.places[0]] * scale(r.decimals) / (r.unit == "M" ? 60 : 1));
}
int GameRules::value(const std::string& key) const {
  const Rule* r = find(key);
  return r ? value(*r) : -1;
}

bool GameRules::Rule::text(int v, std::string& out) const {
  char t[32];
  std::snprintf(t, sizeof t, "%.*f", decimals, v / scale(decimals));
  out = t;
  return v == standard || (v >= min && v <= max);
}
bool GameRules::read(const Rule& r, const std::string& text, int& v) {
  char* rest = nullptr;
  double d = std::strtod(text.c_str(), &rest);
  if (rest == text.c_str() || *rest || !(d >= 0) || d > 1e8) return false;
  v = (int)std::lround(d * scale(r.decimals));
  return true;
}

void GameRules::own_standard(const std::string& key, int v) {
  for (auto& r : rules_)
    if (r.key == key && r.places.empty()) r.standard = v;
}

void GameRules::clear(const Rule& r) {
  if (changed_.erase(r.key)) update();
}
void GameRules::set(const Rule& r, int v) {
  clear(r);
  if (value(r) == v) return;
  changed_[r.key] = v;
  update();
}
void GameRules::set(const std::string& key, int v) {
  if (const Rule* r = find(key)) set(*r, v);
}

void GameRules::update() {
  now_.clear();
  for (auto& v : values_) now_.push_back(v.standard);
  if (changed_.empty()) return;
  std::vector<char> rank(values_.size());  // 0 = no rule about it, 1 = only one for everything, 2 = its own
  for (auto& r : rules_) {  // those for everything come first
    auto c = changed_.find(r.key);
    if (c == changed_.end()) continue;
    bool own = false;
    for (const char* start : {"mode.", "ability.", "level."}) own = own || r.key.compare(0, strlen(start), start) == 0;
    double want = c->second / scale(r.decimals) * (r.unit == "M" ? 60 : 1);
    for (uint32_t p : r.places) {
      double was = now_[p];
      if (r.unit == "%") want = was > 0 ? std::max(std::min(was, r.least), was * c->second / 100) : was * c->second / 100;
      now_[p] = values_[p].whole ? std::round(want) : want;
      rank[p] = own ? 2 : 1;
    }
  }
  tidy(now_, std::move(rank));
}

// Numbers that belong together stay in order.
void GameRules::tidy(std::vector<double>& v, std::vector<char> rank) const {
  auto at = [&](const std::string& path) -> const std::vector<uint32_t>& {
    static const std::vector<uint32_t> none;
    auto p = paths_.find(path);
    return p == paths_.end() ? none : p->second;
  };
  auto changed = [&](uint32_t p) { return v[p] != values_[p].standard; };
  // Each no larger than the next; the one with the more special rule pushes the others.
  auto rising = [&](std::vector<uint32_t> list) {
    for (size_t i = 1; i < list.size(); i++)
      if (v[list[i - 1]] > v[list[i]] && rank[list[i - 1]] > rank[list[i]]) v[list[i]] = v[list[i - 1]], rank[list[i]] = rank[list[i - 1]];
    for (size_t i = list.size(); i-- > 1;)
      if (v[list[i - 1]] > v[list[i]]) v[list[i - 1]] = v[list[i]];
  };
  auto chain = [&](const std::string& start, std::initializer_list<const char*> names) {
    std::vector<uint32_t> list;
    for (const char* n : names)
      if (auto& p = at(start + n); !p.empty()) list.push_back(p[0]);
    rising(list);
  };
  const Lists& l = lists();
  for (auto& m : l.modes) {
    const std::string mode = "mode/" + m.key + "/", params = "params/" + m.key + "/";
    chain(mode + "GBrick_LessFrustratingTarget.", {"MinWaitTime", "MaxWaitTime"});
    chain(params, {"FixedSpawnDistanceMin", "FixedSpawnDistanceMax"});
    chain(params, {"CatchupSpawnDistanceMin", "CatchupSpawnDistanceMax"});
    chain(params, {"SpawnMateCloseRampStart", "SpawnMateCloseOptDist", "SpawnMateFarOptDist", "SpawnMateFarRampEnd"});
    chain(params, {"SpawnTargetCloseRampStart", "SpawnTargetCloseOptDist", "SpawnTargetFarOptDist", "SpawnTargetFarRampEnd"});
    chain(params, {"SpawnAssassinCloseRampStart", "SpawnAssassinCloseOptDist", "SpawnAssassinFarOptDist", "SpawnAssassinFarRampEnd"});
    chain(params, {"ThreatCloseDistance", "ThreatFarDistance"});
    auto &most = at(mode + "GameMode.MaxPlayers"), &team = at(mode + "GameMode.MaxPlayersPerTeam"), &end = at(mode + "GameMode.PlayerThresholdForEndSession");
    if (most.empty()) continue;
    if (!team.empty() && changed(most[0])) v[team[0]] = std::ceil(v[most[0]] / 2);
    for (const char* name : {"GameMode.MinPlayers", "GameMode.PrivateMinPlayers"})
      for (uint32_t p : at(mode + name)) {
        v[p] = std::min(v[p], v[most[0]]);
        if (!end.empty()) v[end[0]] = std::min(v[end[0]], v[p]);  // or a match that starts with few players ends at once
      }
  }
  for (auto& a : l.abilities) {
    const std::string item = "item/" + std::to_string(a.second) + "/";
    chain(item, {"DisguiseDelayMin", "DisguiseDelayMax"});
    chain(item, {"ArrowCloseDistance", "ArrowFarDistance"});
    if (auto &near = at(item + "RangeMin"), &far = at(item + "RangeMax"); !near.empty())
      for (uint32_t p : far) v[near[0]] = std::min(v[near[0]], v[p]);
  }
  chain("global/", {"ThreatmeterIncognitoThreshold", "ThreatmeterNeutralThreshold", "ThreatmeterwarningThreshold"});
  chain("global/", {"Boost_MinDist", "Boost_MaxDist"});
  chain("global/", {"ShortRange", "ExtendedRange"});
  auto &close = at("global/ThreatCloseDistance"), &far = at("global/ThreatFarDistance");  // one for each half of the meter
  for (size_t i = 0; i < std::min(close.size(), far.size()); i++) rising({close[i], far[i]});
  rising(at("xp/XP"));
  // A bonus that a rule set: the game adds up Value and shows ADBFinalValue, which also has what comes from elsewhere.
  for (auto& b : bonus_index_)
    if (changed_.count("bonus." + std::to_string(b.second))) {
      auto &shown = at("bonus/" + b.first + "/ADBFinalValue"), &value = at("bonus/" + b.first + "/Value");
      if (shown.size() == 1 && value.size() == 1)
        v[value[0]] = std::max(0.0, v[shown[0]] - (values_[shown[0]].standard - values_[value[0]].standard));
    }
}

std::vector<uint8_t> GameRules::bundle(std::string* error) const {
  std::vector<BundleEntry> entries = read_bundle(gs_);
  if (entries.empty() || values_.empty()) {
    *error = "there are no game settings to change";
    return {};
  }
  std::map<size_t, std::map<size_t, uint32_t>> edits;  // entry -> place -> value
  for (uint32_t i = 0; i < values_.size(); i++)
    if (now_[i] != values_[i].standard) edits[values_[i].entry][values_[i].at] = i;
  if (edits.empty()) return gs_;
  size_t start = entries[0].data - gs_.data();
  std::vector<uint8_t> head(gs_.begin(), gs_.begin() + start), body;
  for (size_t n = 0; n < entries.size(); n++) {
    auto& e = entries[n];
    auto edit = edits.find(n);
    if (edit == edits.end()) {
      body.insert(body.end(), e.data, e.data + e.size);
      continue;
    }
    std::string xml, out;
    unpack_entry(e, xml);
    size_t from = 0;
    for (auto& [at, i] : edit->second) {
      // The way it was written: 15.0f, 8.f, 600.
      const Value& v = values_[i];
      std::string old = xml.substr(at, v.size), text = plain(now_[i]);
      if (v.yes_no) text = now_[i] ? "true" : "false";
      else if (!v.whole && text.find('.') == std::string::npos) text += ".0";
      if (old.back() == 'f') text += "f";
      out.append(xml, from, at - from).append(text);
      from = at + v.size;
    }
    out.append(xml, from, std::string::npos);
    std::string packed = pack_entry(out);
    if (packed.empty()) {
      *error = "can't pack " + e.name;
      return {};
    }
    body.insert(body.end(), packed.begin(), packed.end());
    char size[24] = {};
    std::snprintf(size, sizeof size, "%zu", packed.size());
    std::memcpy(head.data() + e.record + kNameSize, size, 8);
  }
  const uint8_t* rest = entries.back().data + entries.back().size;
  body.insert(body.end(), rest, gs_.data() + gs_.size());
  head.insert(head.end(), body.begin(), body.end());
  if (entries[0].record == 4)
    for (int i = 0; i < 4; i++) head[i] = (uint8_t)((head.size() - 4) >> 8 * i);
  return head;
}

std::string GameRules::text() const {
  std::string out;
  for (auto& r : rules_)
    out += "rule " + std::to_string(r.id) + " " + std::to_string(value(r)) + " " + std::to_string(r.standard) + "\n";
  std::vector<double> prices;
  for (auto& [path, places] : paths_) {
    auto p = split(path, '/');
    std::string number = "0";
    if (p[0] == "class") continue;
    if (p[0] == "item") number = p[1];
    if (p[0] == "bonus") number = std::to_string(bonus_index_.at(p[1]));
    if (p[0] == "mode" || p[0] == "params")
      for (auto& m : lists().modes)
        if (m.key == p[1]) number = std::to_string(m.id);
    if (p[0] == "item" && p.back() == "Price") {
      size_t i = std::strtoul(number.c_str(), nullptr, 10);
      if (i < 10000 && i >= prices.size()) prices.resize(i + 1, -1);
      if (i < prices.size()) prices[i] = now_[places[0]];
      continue;
    }
    out += p[0] + " " + number + " " + p.back();
    for (uint32_t i : places) out += " " + plain(now_[i]);
    out += "\n";
  }
  if (!prices.empty()) {
    out += "price";
    for (double v : prices) out += " " + plain(v);
    out += "\n";
  }
  return out;
}

std::string rules_name(const std::string& base, const std::vector<uint8_t>& gs) {
  char mark[16];
  std::snprintf(mark, sizeof mark, "_r%08x", (unsigned)crc32(0, gs.data(), (uInt)gs.size()));
  size_t dot = std::min(base.rfind('.'), base.size());
  return base.substr(0, dot) + mark + base.substr(dot);
}

}  // namespace acr
