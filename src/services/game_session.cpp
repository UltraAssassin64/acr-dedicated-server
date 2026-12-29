// GameSession (42), NATTraversal (3) and the notifications they trigger.
// Method numbers and layouts come from captures; semantics follow the Quazal SDK names.
#include "services/game_session.h"
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include "core/log.h"
#include "services/registry.h"

namespace acr {

namespace {
constexpr uint32_t kNotifyParticipantJoined = 3001;
constexpr uint32_t kNotifyParticipantLeft = 7002;  // param = who left; the host leaving ends the session
constexpr uint32_t kNotifyInvitation = 7005;
constexpr uint32_t kNotifySessionMessage = 7012;

// Match attributes seen in captures. Searches send an upper bound for these two.
constexpr uint32_t kAttrUpperBound1 = 0x6c;
constexpr uint32_t kAttrUpperBound2 = 0x70;
constexpr uint32_t kAttrPublicSlots = 3;  // 8 in public matches, 0 in private ones (those have 4 = private slots)
// 0x65 = map id, 0x74 = playlist id, 0x75 = game mode id (idGameMode in the game settings).

constexpr int64_t kMigrateGraceSeconds = 120;
}  // namespace

uint64_t quazal_now() {
  std::time_t t = std::time(nullptr);
  std::tm g{};
#ifdef _WIN32
  gmtime_s(&g, &t);
#else
  gmtime_r(&t, &g);
#endif
  return ((uint64_t)(g.tm_year + 1900) << 26) | ((uint64_t)(g.tm_mon + 1) << 22) | ((uint64_t)g.tm_mday << 17) |
         ((uint64_t)g.tm_hour << 12) | ((uint64_t)g.tm_min << 6) | (uint64_t)g.tm_sec;
}

// URLs other players use to reach `pid`: what the client registered, plus our relay as the last
// resort (the game tries them in order).
static std::vector<std::string> urls_of(ServerContext& ctx, uint32_t pid, uint32_t viewer_ip) {
  std::vector<std::string> v;
  auto& m = ctx.sessions->urls;
  auto it = m.find(pid);
  if (it != m.end() && !it->second.empty()) v = it->second;
  else if (auto o = ctx.online.find(pid); o != ctx.online.end()) v = o->second->station_urls;
  std::string relay = ctx.relay_url(pid, viewer_ip);
  if (!relay.empty() && std::find(v.begin(), v.end(), relay) == v.end()) v.push_back(relay);
  return v;
}

// Session record as returned by GetSession / SearchSessions:
// type, id, host pid, list<host url>, list<(attr, value)>
static void write_session(ServerContext& ctx, rmc::Writer& w, const GameSession& s, uint32_t viewer_ip) {
  w.u32(s.type).u32(s.id).u32(s.host).string_list(urls_of(ctx, s.host, viewer_ip));
  // The original appends two server-kept attributes after the host's own: 5 = number of
  // participants, 6 = 0 (seen in every 42.6/42.7/42.24 reply in the captures).
  uint32_t n = 0;
  for (auto& a : s.attrs) if (a.first != 5 && a.first != 6) n++;
  w.u32(n + 2);
  for (auto& a : s.attrs) if (a.first != 5 && a.first != 6) w.u32(a.first).u32(a.second);
  w.u32(5).u32((uint32_t)s.participants.size());
  w.u32(6).u32(0);
}

static std::vector<std::pair<uint32_t, uint32_t>> read_attrs(rmc::Reader& r) {
  uint32_t n = r.u32();
  if (n > 256) throw rmc::ParseError("too many attributes");
  std::vector<std::pair<uint32_t, uint32_t>> v;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t k = r.u32();
    v.emplace_back(k, r.u32());
  }
  return v;
}

// "k=v k=v ..." for the log (attribute meanings are partly unknown; the mode id is one of them).
static std::string attrs_text(const std::vector<std::pair<uint32_t, uint32_t>>& attrs) {
  std::string t;
  char buf[32];
  for (auto& a : attrs) {
    std::snprintf(buf, sizeof buf, "%s%u=%u", t.empty() ? "" : " ", a.first, a.second);
    t += buf;
  }
  return t;
}

static GameSession* find(ServerContext& ctx, uint32_t type, uint32_t id) {
  auto it = ctx.sessions->all.find({type, id});
  return it == ctx.sessions->all.end() ? nullptr : &it->second;
}

// `by` is who made the call. As in the captures: when the host adds players, everyone in the session
// (the new player too) gets one "joined" event that names the host. A player who joins by itself
// (42.22) gets none.
static void join(ServerContext& ctx, GameSession& s, uint32_t pid, uint32_t by) {
  if (!s.participants.insert(pid).second) return;
  for (uint32_t p : s.participants)
    if (p != pid || by != pid || s.host == pid) ctx.notify(p, by, kNotifyParticipantJoined, by, s.id, "", s.type);
  LOGI("session %u/%u: pid %u joined (%zu players)", s.type, s.id, pid, s.participants.size());
}

// Everyone still in the session hears who left; so does a player who was removed by someone else.
static void leave(ServerContext& ctx, uint32_t type, uint32_t id, uint32_t pid, uint32_t by) {
  auto* s = find(ctx, type, id);
  if (!s) return;
  bool was_in = s->participants.erase(pid) != 0;
  if (was_in) {
    for (uint32_t p : s->participants) ctx.notify(p, pid, kNotifyParticipantLeft, pid, s->id, "", s->type);
    if (by != pid) ctx.notify(pid, pid, kNotifyParticipantLeft, pid, s->id, "", s->type);
  }
  if (s->host == pid || s->participants.empty()) {
    LOGI("session %u/%u closed", type, id);
    auto& recent = ctx.sessions->recently_closed;
    int64_t now = (int64_t)std::time(nullptr);
    for (auto it = recent.begin(); it != recent.end();)
      it = now - it->second.first > kMigrateGraceSeconds ? recent.erase(it) : std::next(it);
    recent[{type, id}] = {now, *s};
    auto& mig = ctx.sessions->migrated;
    for (auto it = mig.begin(); it != mig.end();)
      it = it->second == std::make_pair(type, id) ? mig.erase(it) : std::next(it);
    ctx.sessions->all.erase({type, id});
  }
}

// 42.4 MigrateSession: when the host leaves (quits, or leaves the lobby with their group), every
// other player's game asks to take the session over before the old host's RemoveParticipants /
// AbandonSession reach us. The reply is a new key with the caller as host; the old session is
// then torn down by the old host as usual. The first caller becomes host; later callers for the
// same old key get the same new session. Left unanswered, the game's migrate task waits forever
// and the player is stuck in the lobby until they leave by hand.
static bool migrate(ServerContext& ctx, uint32_t type, uint32_t id, uint32_t pid, uint32_t& new_id) {
  auto& ss = *ctx.sessions;
  if (auto m = ss.migrated.find({type, id}); m != ss.migrated.end()) {
    if (auto* n = find(ctx, m->second.first, m->second.second)) {
      join(ctx, *n, pid, pid);
      new_id = n->id;
      return true;
    }
    ss.migrated.erase(m);
  }
  GameSession old;
  if (auto* s = find(ctx, type, id)) {
    old = *s;
  } else if (auto r = ss.recently_closed.find({type, id});
             r != ss.recently_closed.end() && (int64_t)std::time(nullptr) - r->second.first <= kMigrateGraceSeconds) {
    old = r->second.second;
  } else {
    return false;
  }
  if (old.host == pid) {  // already the host: nothing moves
    new_id = id;
    return true;
  }
  GameSession n;
  n.type = type;
  n.id = ss.next_id++;
  n.host = pid;
  n.attrs = old.attrs;
  for (auto p : old.participants)
    if (p != old.host) n.participants.insert(p);
  n.participants.insert(pid);
  ss.all[{n.type, n.id}] = n;
  ss.migrated[{type, id}] = {n.type, n.id};
  if (type == 1) ss.matchmaker.moved(id, n.id);
  LOGI("session %u/%u migrated to %u/%u, new host pid %u (%zu players)", type, id, n.type, n.id, pid,
       n.participants.size());
  new_id = n.id;
  return true;
}

void session_player_left(ServerContext& ctx, uint32_t pid) {
  std::vector<std::pair<uint32_t, uint32_t>> keys;
  for (auto& kv : ctx.sessions->all)
    if (kv.second.host == pid || kv.second.participants.count(pid)) keys.push_back(kv.first);
  for (auto& k : keys) leave(ctx, k.first, k.second, pid, pid);
  ctx.sessions->invitations.erase(pid);
  ctx.sessions->urls.erase(pid);
}

static uint64_t steady_ms() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static bool matches(const GameSession& s, const std::vector<std::pair<uint32_t, uint32_t>>& query, size_t players) {
  for (auto& q : query) {
    uint32_t v = s.attr(q.first, 0xffffffffu);
    if (q.first == kAttrUpperBound1 || q.first == kAttrUpperBound2) {
      if (v > q.second) return false;
    } else if (v != q.second) {
      return false;
    }
  }
  // A full match can't be joined, and a private one (no public slots) only by invitation.
  return players < s.attr(kAttrPublicSlots, 0xffffffffu);
}

void register_game_session(Dispatcher& d) {
  // 42.1 CreateSession(type, attrs) -> (type, id)
  d.add(42, 1, [](Call& c) {
    GameSession s;
    s.type = c.in.u32();
    s.attrs = read_attrs(c.in);
    s.id = c.ctx.sessions->next_id++;
    s.host = c.conn->pid;
    c.ctx.sessions->all[{s.type, s.id}] = s;
    LOGI("session %u/%u created by pid %u [%s]", s.type, s.id, s.host, attrs_text(s.attrs).c_str());
    c.out.u32(s.type).u32(s.id);
  });
  // 42.2 UpdateSession(type, id, attrs)
  d.add(42, 2, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto attrs = read_attrs(c.in);
    auto* s = find(c.ctx, type, id);
    if (!s || s->host != c.conn->pid) return;
    for (auto& a : attrs) {
      bool found = false;
      for (auto& e : s->attrs)
        if (e.first == a.first) { e.second = a.second; found = true; }
      if (!found) s->attrs.push_back(a);
    }
  });
  // 42.3 DeleteSession(type, id)
  d.add(42, 3, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto* s = find(c.ctx, type, id);
    if (s && s->host == c.conn->pid) leave(c.ctx, type, id, s->host, c.conn->pid);
  });
  // 42.4 MigrateSession(type, id) -> (type, id) of the migrated session
  d.add(42, 4, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    uint32_t new_id = 0;
    if (!migrate(c.ctx, type, id, c.conn->pid, new_id)) {
      LOGI("session %u/%u: pid %u asked to migrate it, but it is gone", type, id, c.conn->pid);
      c.error = 0x80060001;  // session not found
      return;
    }
    c.out.u32(type).u32(new_id);
  });
  // 42.5 LeaveSession(type, id)
  d.add(42, 5, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    leave(c.ctx, type, id, c.conn->pid, c.conn->pid);
  });
  // 42.6 GetSession(type, id) -> session
  d.add(42, 6, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto* s = find(c.ctx, type, id);
    if (!s) { c.error = 0x80060001; return; }  // session not found
    write_session(c.ctx, c.out, *s, c.conn->endpoint.ip);
  });
  // 42.7 SearchSessions(type, query id, attrs) -> list<session>
  d.add(42, 7, [](Call& c) {
    uint32_t type = c.in.u32();
    c.in.u32();  // query id (server-side query in the original service)
    auto q = read_attrs(c.in);
    LOGD("pid %u searches type %u [%s]", c.conn->pid, type, attrs_text(q).c_str());
    // With bots in matchmaking only real players take a place, and the match with most of them comes first.
    Matchmaker& mm = c.ctx.sessions->matchmaker;
    const uint64_t now = steady_ms();
    auto players = [&](const GameSession& s) {
      if (!mm.settings.on || type != 1) return s.participants.size();
      return size_t(std::count_if(s.participants.begin(), s.participants.end(), [&](uint32_t p) {
        const Account* a = c.ctx.store.by_pid(p);
        return !a || !a->bot;
      }));
    };
    std::vector<const GameSession*> found;
    for (auto& kv : c.ctx.sessions->all) {
      auto& s = kv.second;
      if (s.type != type || s.host == c.conn->pid || !c.ctx.is_online(s.host) || !matches(s, q, players(s))) continue;
      if (mm.settings.on && type == 1 && mm.avoids(now, c.conn->pid, s.id)) {
        LOGI("session %u/%u: not offered to pid %u, who left it twice", s.type, s.id, c.conn->pid);
        continue;
      }
      found.push_back(&s);
    }
    if (mm.settings.on && type == 1) {
      std::stable_sort(found.begin(), found.end(), [&](auto* a, auto* b) { return players(*a) > players(*b); });
      if (!found.empty() && found[0]->participants.size() >= found[0]->attr(kAttrPublicSlots, 0xffffffffu)) mm.wants_in(now, c.conn->pid, found[0]->id);
    }
    c.out.u32((uint32_t)found.size());
    for (auto* s : found) write_session(c.ctx, c.out, *s, c.conn->endpoint.ip);
  });
  // 42.8 AddParticipants(type, id, public pids, private pids)
  d.add(42, 8, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto pub = c.in.u32_list();
    auto priv = c.in.u32_list();
    auto* s = find(c.ctx, type, id);
    if (!s) return;
    for (auto p : pub) join(c.ctx, *s, p, c.conn->pid);
    for (auto p : priv) join(c.ctx, *s, p, c.conn->pid);
  });
  // 42.9 RemoveParticipants(type, id, pids)
  d.add(42, 9, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    for (auto p : c.in.u32_list()) leave(c.ctx, type, id, p, c.conn->pid);
  });
  // 42.11 GetParticipants(type, id, offset, count) -> list<(pid, role, 0)>
  d.add(42, 11, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto* s = find(c.ctx, type, id);
    std::vector<uint32_t> ps;
    if (s) {
      ps.push_back(s->host);
      for (auto p : s->participants) if (p != s->host) ps.push_back(p);
    }
    c.out.u32((uint32_t)ps.size());
    for (auto p : ps) c.out.u32(p).string(s && p == s->host ? "Host" : "").u32(0);
  });
  // 42.12 SendInvitation(type, id, pids, message)
  d.add(42, 12, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto pids = c.in.u32_list();
    std::string msg = c.in.remaining() >= 2 ? c.in.string() : "";
    for (auto p : pids) {
      c.ctx.sessions->invitations[p].push_back({type, id, c.conn->pid, msg, quazal_now()});
      c.ctx.notify(p, c.conn->pid, kNotifyInvitation, 0, id, msg, type);
    }
  });
  // 42.14 GetInvitationsReceived(type, offset, count) -> list<(type, id, from, message, datetime)>
  d.add(42, 14, [](Call& c) {
    uint32_t type = c.in.u32();
    auto& inv = c.ctx.sessions->invitations[c.conn->pid];
    std::vector<const Invitation*> v;
    for (auto& i : inv) if (i.type == type && find(c.ctx, i.type, i.id)) v.push_back(&i);
    c.out.u32((uint32_t)v.size());
    for (auto* i : v) c.out.u32(i->type).u32(i->id).u32(i->from).string(i->message).u64(i->when);
  });
  // 42.17 AcceptInvitation(type, id, inviter, ...) / 42.18 Decline / 42.19 Cancel
  auto drop_invite = [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    auto& inv = c.ctx.sessions->invitations[c.conn->pid];
    for (auto it = inv.begin(); it != inv.end();)
      it = (it->type == type && it->id == id) ? inv.erase(it) : it + 1;
  };
  d.add(42, 17, drop_invite);
  d.add(42, 18, drop_invite);
  d.add(42, 19, [](Call&) {});
  // 42.20 SendTextMessage(type, id, text) -> relayed to everyone in the session, the sender too.
  // The leader of a group sends one (first word 2) when they choose "leave with group", and their
  // game starts to leave only when its own message comes back; without it nothing happens.
  d.add(42, 20, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    std::string text = c.in.string();
    if (auto* s = find(c.ctx, type, id))
      for (auto p : s->participants)
        c.ctx.notify(p, c.conn->pid, kNotifySessionMessage, c.conn->pid, id, text, type);
  });
  // 42.21 RegisterURLs(list<url>)
  d.add(42, 21, [](Call& c) { c.ctx.sessions->urls[c.conn->pid] = c.in.string_list(); });
  // 42.22 JoinSession(type, id)
  d.add(42, 22, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    if (auto* s = find(c.ctx, type, id)) join(c.ctx, *s, c.conn->pid, c.conn->pid);
  });
  // 42.23 AbandonSession(type, id)
  d.add(42, 23, [](Call& c) {
    uint32_t type = c.in.u32(), id = c.in.u32();
    leave(c.ctx, type, id, c.conn->pid, c.conn->pid);
  });
  // 42.24 GetSessionsOfParticipants(type, pids) -> list<(session, participants)>. Polled; with an empty list the
  // original returned the caller's own sessions.
  d.add(42, 24, [](Call& c) {
    uint32_t type = c.in.u32();
    auto pids = c.in.u32_list();
    if (pids.empty()) pids.push_back(c.conn->pid);
    std::vector<const GameSession*> v;
    for (auto& kv : c.ctx.sessions->all) {
      auto& s = kv.second;
      if (s.type != type) continue;
      for (auto p : pids)
        if (s.host == p || s.participants.count(p)) { v.push_back(&s); break; }
    }
    c.out.u32((uint32_t)v.size());
    for (auto* s : v) {
      // Unlike 42.6/42.7, each session here is followed by its participant list. Leaving it out
      // made the real game freeze as soon as it polled while still in a session.
      write_session(c.ctx, c.out, *s, c.conn->endpoint.ip);
      c.out.u32((uint32_t)s->participants.size());
      for (auto p : s->participants) c.out.u32(p);
    }
  });

  // 3.1 RequestProbeInitiation(list<target urls>): ask each target to probe the caller.
  d.add(3, 1, [](Call& c) {
    auto targets = c.in.string_list();
    std::set<uint32_t> pids;
    for (auto& u : targets) {
      auto pos = u.find("PID=");
      if (pos != std::string::npos) pids.insert((uint32_t)std::strtoul(u.c_str() + pos + 4, nullptr, 10));
    }
    // Ask each target to probe the caller's public address and, as a fallback, its relay address.
    for (auto p : pids) {
      if (p == c.conn->pid) continue;
      std::vector<std::string> mine;
      for (auto& u : c.conn->station_urls)
        if (u.find("type=3") != std::string::npos) mine.push_back(u);
      std::string relay = c.ctx.relay_url(c.conn->pid, c.ctx.ip_of(p));
      if (!relay.empty() && std::find(mine.begin(), mine.end(), relay) == mine.end()) mine.push_back(relay);
      for (auto& url : mine) {
        rmc::Writer w;
        w.string(url);
        c.ctx.push(p, 3, 2, w.take());  // InitiateProbe(url)
      }
    }
  });
}

}  // namespace acr
