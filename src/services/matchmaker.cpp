#include "services/matchmaker.h"
#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace acr {
namespace {
constexpr uint64_t kSameSearchMs = 40000;   // a new match this soon after the last one: still the same wait
constexpr uint64_t kTooLateMs = 11000;      // an empty match this old may be closed before a bot is in ...
constexpr uint64_t kStaysOpenMs = 30000;    // ... one this old is not of that kind
constexpr uint64_t kRoomMs = 20000;         // how long a place is kept for a player
constexpr uint64_t kQuitMs = 20 * 60000;    // a match that never says it goes on is forgotten after that
}  // namespace

bool set_matchmaking(const std::string& text, MatchmakingSettings* s, std::string* error) {
  MatchmakingSettings r = *s;
  std::istringstream in(text);
  for (std::string w; in >> w;) {
    if (w == "on" || w == "off") {
      r.on = w == "on";
      continue;
    }
    auto eq = w.find('=');
    std::string key = w.substr(0, eq), value = eq == std::string::npos ? "" : w.substr(eq + 1);
    char* end = nullptr;
    long n = std::strtol(value.c_str(), &end, 10);
    bool number = !value.empty() && !*end;
    if (key == "come_go" && (value == "on" || value == "off")) r.come_go = value == "on";
    else if (key == "wait" && number && n >= 0 && n <= 600) r.wait_s = int(n);
    else if (key == "failed" && number && n >= 0 && n <= 10) r.failed = int(n);
    else if (key == "free" && number && n >= 0 && n <= 6) r.free_spots = int(n);
    else {
      if (error) *error = "'" + w + "' is not on, off, wait=<0-600 seconds>, failed=<0-10 searches>, free=<0-6 spots> or come_go=on|off";
      return false;
    }
  }
  *s = r;
  return true;
}

std::string matchmaking_text(const MatchmakingSettings& s) {
  return std::string(s.on ? "on" : "off") + " wait=" + std::to_string(s.wait_s) + " failed=" + std::to_string(s.failed) +
         " free=" + std::to_string(s.free_spots) + " come_go=" + (s.come_go ? "on" : "off");
}

uint64_t Matchmaker::between(uint64_t from_ms, uint64_t to_ms) {
  seed_ = seed_ * 1103515245u + 12345u;
  return from_ms + (seed_ >> 8) % (to_ms - from_ms + 1);
}

Matchmaker::Order Matchmaker::step(uint64_t now, const std::vector<PublicMatch>& matches, uint32_t busy) {
  // What changed since the last look.
  for (auto it = seen_.begin(); it != seen_.end();) {
    bool open = std::any_of(matches.begin(), matches.end(), [&](const PublicMatch& m) { return m.id == it->first; });
    if (open) {
      ++it;
      continue;
    }
    Looking& l = looking_[it->second.host];
    if (it->second.company) l = {};
    else l.failed++;
    l.ended = now;
    it = seen_.erase(it);
  }
  for (auto it = looking_.begin(); it != looking_.end();) {
    bool hosts = std::any_of(matches.begin(), matches.end(), [&](const PublicMatch& m) { return m.host == it->first; });
    it = !hosts && now - it->second.ended > kSameSearchMs ? looking_.erase(it) : std::next(it);
  }
  for (auto it = quits_.begin(); it != quits_.end();) it = now - it->second.last > kQuitMs ? quits_.erase(it) : std::next(it);
  for (auto& m : matches) {
    auto [it, fresh] = seen_.try_emplace(m.id);
    Seen& s = it->second;
    if (fresh) {
      s.host = m.host, s.since = now, s.round = m.round;
      Looking& l = looking_[m.host];
      if (!l.since) l.since = now;
    }
    if (m.round != s.round) {
      // Bots differ in how many matches they have seen, so only a higher number says something.
      if (m.round > s.round)
        for (auto q = quits_.begin(); q != quits_.end();) q = q->first.second == m.id ? quits_.erase(q) : std::next(q);
      s.round = m.round;
    }
    for (uint32_t p : s.humans)
      if (!m.humans.count(p) && p != m.host) {
        Quits& q = quits_[{p, m.id}];
        q.times++, q.last = now;
      }
    for (uint32_t p : m.humans)
      if (!s.humans.count(p) && s.room_for.erase(p) && s.room_for.empty()) s.room_until = 0;
    s.humans = m.humans;
    s.company |= m.humans.size() > 1;
    if (m.humans.size() > 1) looking_[m.host].since = 0;
  }
  if (!settings.on) return {};

  // A player who can come in goes before everything else.
  for (auto& m : matches) {
    Seen& s = seen_[m.id];
    if (s.to_leave > 0) {
      s.to_leave--;
      if (m.id == busy && m.bots > 0) return {m.id, Do::MakeRoom};
    }
  }
  const PublicMatch* at = nullptr;
  for (auto& m : matches)
    if (m.id == busy) at = &m;
  if (!at && !busy) {  // the bots are free: to whom has waited longest
    for (auto& m : matches) {
      const Seen& s = seen_[m.id];
      const Looking& l = looking_[m.host];
      if (m.humans.empty()) continue;
      if (m.humans.size() == 1 && (now - l.since < uint64_t(settings.wait_s) * 1000 || l.failed < settings.failed)) continue;
      // Alone in a match that is about to close: into the next one.
      if (m.humans.size() == 1 && now - s.since > kTooLateMs && now - s.since < kStaysOpenMs) continue;
      if (int(m.humans.size()) >= m.slots - settings.free_spots) continue;
      if (!at || seen_[at->id].since > s.since) at = &m;
    }
  }
  if (!at) return {};
  Seen& s = seen_[at->id];
  const int keep = std::max(settings.free_spots, now < s.room_until ? int(std::max<size_t>(1, s.room_for.size())) : 0);
  const int all = int(at->humans.size()) + at->bots, most = std::max(2, at->slots - keep);
  if (all < most) {
    if (!s.next_join) s.next_join = now;
    if (now < s.next_join) return {};
    // One by one, sometimes two together.
    s.next_join = now + (between(0, 3) ? between(1500, 6000) : 400);
    if (!s.next_leave) s.next_leave = now + between(180000, 480000);
    return {at->id, Do::Join};
  }
  if (now >= s.next_join) s.next_join = 0;  // later: a bot is on its way out, its place stays empty for a while
  if (all > most && settings.free_spots && at->bots > 0 && now >= s.room_until) {  // the setting changed, or players came
    s.room_until = now + 3000;
    return {at->id, Do::Leave};
  }
  if (settings.come_go && at->bots > 1 && s.next_leave && now >= s.next_leave) {
    s.next_leave = now + between(180000, 480000);
    s.next_join = now + between(12000, 45000);
    return {at->id, Do::Leave};
  }
  return {};
}

void Matchmaker::wants_in(uint64_t now, uint32_t player, uint32_t match) {
  auto it = seen_.find(match);
  if (it == seen_.end()) return;
  Seen& s = it->second;
  if (now >= s.room_until) s.room_for.clear();
  if (s.room_for.insert(player).second) s.to_leave++;
  s.room_until = now + kRoomMs;
}

bool Matchmaker::avoids(uint64_t now, uint32_t player, uint32_t match) const {
  auto q = quits_.find({player, match});
  return q != quits_.end() && q->second.times >= 2 && now - q->second.last < kQuitMs;
}

void Matchmaker::moved(uint32_t from, uint32_t to) {
  auto s = seen_.find(from);
  if (s == seen_.end() || seen_.count(to)) return;
  Seen n = s->second;
  n.humans.clear();  // the old host left, which is no quit of the new match
  seen_[to] = n;
  std::map<std::pair<uint32_t, uint32_t>, Quits> more;
  for (auto& [k, q] : quits_)
    if (k.second == from) more[{k.first, to}] = q;
  quits_.insert(more.begin(), more.end());
}

}  // namespace acr
