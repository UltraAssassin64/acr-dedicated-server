#include "services/rules.h"
#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include "core/lzo.h"

namespace acr {
namespace {

const uint8_t kMagic[8] = {0x33, 0xaa, 0xfb, 0x57, 0x99, 0xfa, 0x04, 0x10};
constexpr size_t kChunk = 0x8000, kRecord = 48, kNameSize = 40;

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
void put32(std::string& s, uint32_t v) {
  for (int i = 0; i < 4; i++) s.push_back((char)(v >> 8 * i));
}

// Calls change() with each <name ...> tag, which it may edit.
void each_tag(std::string& xml, const std::string& name, const std::function<void(std::string&)>& change) {
  const std::string open = "<" + name;
  std::string out;
  size_t from = 0;
  for (size_t p = xml.find(open); p != std::string::npos; p = xml.find(open, p)) {
    size_t end = xml.find('>', p);
    if (end == std::string::npos) break;
    unsigned char next = (unsigned char)xml[p + open.size()];
    if (std::isalnum(next) || next == '_') {  // a longer name
      p = end;
      continue;
    }
    std::string tag = xml.substr(p, end - p);
    change(tag);
    out.append(xml, from, p - from).append(tag);
    from = p = end;
  }
  xml = out.append(xml, from, std::string::npos);
}

// The number in attr="..."; change() returns the new one. Keeps the way it was written: 15.0f, 8.f, 600.
void number(std::string& tag, const std::string& attr, const std::function<double(double)>& change) {
  size_t p = tag.find(" " + attr + "=\"");
  if (p == std::string::npos) return;
  p += attr.size() + 3;
  size_t end = tag.find('"', p);
  if (end == std::string::npos) return;
  std::string old = tag.substr(p, end - p);
  char* rest = nullptr;
  double v = std::strtod(old.c_str(), &rest), now = change(v);
  if (rest == old.c_str() || now == v) return;
  char text[32];
  std::snprintf(text, sizeof text, old.find('.') == std::string::npos ? "%.0f" : "%.1f", now);
  tag.replace(p, end - p, std::string(text) + rest);
}

std::function<double(double)> percent(int p, double least) {
  return [p, least](double v) { return v > 0 ? std::max(least, v * p / 100) : v; };
}

void change_mode(std::string& xml, const std::string& mode, const GameRules& r) {
  if (mode.compare(0, 4, "tuto") == 0) return;
  each_tag(xml, "GBrick_Timer", [&](std::string& t) {
    for (const char* a : {"GameDuration", "Duration3Teams", "Duration4Teams"}) number(t, a, percent(r.length, 30));
  });
  each_tag(xml, "GBrick_Round", [&](std::string& t) {
    number(t, "NumberOfRounds", [&](double v) { return r.rounds ? r.rounds : v; });
  });
  each_tag(xml, "GBrick_LessFrustratingTarget", [&](std::string& t) {
    for (const char* a : {"MinWaitTime", "MaxWaitTime"}) number(t, a, percent(r.wait, 0.5));
  });
  if (mode == "training") return;
  each_tag(xml, "GameMode", [&](std::string& t) {
    double most = 8;
    number(t, "MaxPlayers", [&](double v) { return most = r.most ? std::min<double>(r.most, v) : v; });
    number(t, "MaxPlayersPerTeam", [&](double v) { return r.most ? std::min(std::ceil(most / 2), v) : v; });
    auto start = [&](double v) { return std::min(most, r.players ? (double)r.players : v); };
    number(t, "MinPlayers", start);
    number(t, "PrivateMinPlayers", start);
    // Otherwise a match that may start with fewer players ends at once.
    number(t, "PlayerThresholdForEndSession", [&](double v) { return std::min(v, start(v)); });
  });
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

const std::vector<RuleField>& rule_fields() {
  using R = GameRules;
  static const std::vector<RuleField> fields = {
      {"cooldowns", &R::cooldowns, 100, 5, 500}, {"length", &R::length, 100, 10, 500}, {"rounds", &R::rounds, 0, 1, 6},
      {"players", &R::players, 0, 1, 8},         {"most", &R::most, 0, 2, 8},          {"wait", &R::wait, 100, 5, 500},
      {"finish", &R::finish, 100, 10, 500},      {"idle", &R::idle, 0, 1, 120}};
  return fields;
}

bool rule_allows(const RuleField& f, int v) { return v == f.standard || (v >= f.min && v <= f.max); }

bool GameRules::standard() const {
  for (auto& f : rule_fields())
    if (this->*f.value != f.standard) return false;
  return true;
}

std::vector<uint8_t> apply_rules(const std::vector<uint8_t>& gs, const GameRules& rules, std::string* error) {
  if (rules.standard()) return gs;
  std::vector<BundleEntry> entries = read_bundle(gs);
  if (entries.empty()) {
    *error = "the game settings file is not a bundle";
    return {};
  }
  size_t start = entries[0].data - gs.data();
  std::vector<uint8_t> head(gs.begin(), gs.begin() + start), body;
  for (auto& e : entries) {
    std::string xml, packed;
    if (!unpack_entry(e, xml)) {
      *error = "can't read " + e.name + " in the game settings file";
      return {};
    }
    const std::string before = xml;
    if (e.name == "warehouse")
      each_tag(xml, "CooldownDuration", [&](std::string& t) { number(t, "value", percent(rules.cooldowns, 1)); });
    if (e.name == "globalparams") {
      for (const char* tag : {"ActiveTimeForFinishKillContracts", "FinishKillWindowOfOpportunityLength"})
        each_tag(xml, tag, [&](std::string& t) { number(t, "value", percent(rules.finish, 0.5)); });
      each_tag(xml, "MaxTimeNotMoving", [&](std::string& t) {
        number(t, "value", [&](double v) { return rules.idle ? rules.idle * 60.0 : v; });
      });
    }
    if (e.name.compare(0, 9, "gamemode_") == 0) change_mode(xml, e.name.substr(9), rules);
    if (xml == before) {
      body.insert(body.end(), e.data, e.data + e.size);
      continue;
    }
    packed = pack_entry(xml);
    if (packed.empty()) {
      *error = "can't pack " + e.name;
      return {};
    }
    body.insert(body.end(), packed.begin(), packed.end());
    char size[16] = {};
    std::snprintf(size, sizeof size, "%zu", packed.size());
    std::memcpy(head.data() + e.record + kNameSize, size, 8);
  }
  const uint8_t* rest = entries.back().data + entries.back().size;
  body.insert(body.end(), rest, gs.data() + gs.size());
  head.insert(head.end(), body.begin(), body.end());
  if (entries[0].record == 4)
    for (int i = 0; i < 4; i++) head[i] = (uint8_t)((head.size() - 4) >> 8 * i);
  return head;
}

std::string rule_values(const std::vector<uint8_t>& gs) {
  std::string out, xml;
  // The number in attr="..." of the first <tag ...> from `at` on; "-1" without one.
  auto value = [&](const std::string& tag, const std::string& attr, size_t at = 0) -> std::string {
    size_t p = xml.find("<" + tag + " ", at);
    if (p == std::string::npos) return "-1";
    size_t end = xml.find('>', p), v = xml.find(" " + attr + "=\"", p);
    if (v == std::string::npos || v > end) return "-1";
    char text[32];
    std::snprintf(text, sizeof text, "%g", std::strtod(xml.c_str() + v + attr.size() + 3, nullptr));
    return text;
  };
  for (auto& e : read_bundle(gs)) {
    if (e.name.compare(0, 9, "gamemode_") == 0 && unpack_entry(e, xml)) {
      out += "mode";
      for (const char* a : {"idGameMode", "MinPlayers", "PrivateMinPlayers", "MaxPlayers", "MaxPlayersPerTeam", "PlayerThresholdForEndSession"})
        out += " " + value("GameMode", a);
      for (const char* a : {"GameDuration", "Duration3Teams", "Duration4Teams"}) out += " " + value("GBrick_Timer", a);
      out += " " + value("GBrick_Round", "NumberOfRounds");
      for (const char* a : {"MinWaitTime", "MaxWaitTime"}) out += " " + value("GBrick_LessFrustratingTarget", a);
      out += "\n";
    } else if (e.name == "globalparams" && unpack_entry(e, xml)) {
      out += "global";
      for (const char* a : {"MaxTimeNotMoving", "ActiveTimeForFinishKillContracts", "FinishKillWindowOfOpportunityLength"}) out += " " + value(a, "value");
      out += "\n";
    } else if (e.name == "warehouse" && unpack_entry(e, xml)) {
      const std::string list = "<m_CooldownDuration ";
      for (size_t p = xml.find(list); p != std::string::npos; p = xml.find(list, p + 1)) {
        size_t index = xml.rfind("<Index ", p), end = xml.find("</m_CooldownDuration>", p);
        if (index == std::string::npos || end == std::string::npos) continue;
        out += "cooldown " + value("Index", "value", index);
        for (size_t c = xml.find("<CooldownDuration ", p); c < end; c = xml.find("<CooldownDuration ", c + 1)) out += " " + value("CooldownDuration", "value", c);
        out += "\n";
      }
    }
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
