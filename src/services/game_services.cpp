// Everything on the secure server except GameSession/NAT: friends, persistent store, profile
// stats, wallet, news, privileges and assorted Ubisoft extensions. Layouts are from captures.
#include <algorithm>
#include "core/log.h"
#include "services/game_session.h"
#include "services/profile.h"
#include "services/registry.h"

namespace acr {

namespace {
constexpr uint32_t kNotifyFriendRequest = 1001;  // p2: 2 = new request, 1 = accepted, 0 = declined
constexpr uint32_t kNotifyPresence = 5001;       // p2: 1 online, 0 offline
constexpr uint32_t kMaxCreditsPerMatch = 5000;   // sanity cap; captured matches gave 10..51

std::vector<uint8_t> unhex(const char* h) {
  std::vector<uint8_t> v;
  auto nib = [](char c) { return (uint8_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); };
  for (; h[0] && h[1]; h += 2) v.push_back((uint8_t)(nib(h[0]) << 4 | nib(h[1])));
  return v;
}

void write_friend(Call& c, uint32_t pid, uint8_t relationship) {
  auto* a = c.ctx.store.by_pid(pid);
  c.out.u32(pid).string(a ? a->name : "").u8(relationship).u32(0).string(c.ctx.is_online(pid) ? "Online" : "Offline");
}

// Stat value block: value, 4 metadata words, text, kind byte.
StatRecord read_stat(rmc::Reader& r) {
  StatRecord s;
  s.value = (int32_t)r.u32();
  for (auto& m : s.meta) m = r.u32();
  s.text = r.string();
  s.kind = r.u8();
  return s;
}
void write_stat(rmc::Writer& w, const StatRecord& s) {
  w.u32((uint32_t)s.value);
  for (auto m : s.meta) w.u32(m);
  w.string(s.text).u8(s.kind);
}
}  // namespace

void presence_changed(ServerContext& ctx, uint32_t pid, bool online) {
  auto* a = ctx.store.by_pid(pid);
  if (!a) return;
  for (auto f : a->friends) ctx.notify(f, pid, kNotifyPresence, pid, online ? 1 : 0, a->name, 0);
}

void register_game_services(Dispatcher& d) {
  // ---- Friends (20) -------------------------------------------------------------------------
  // A pending request from A to B is stored as A in B's friend_requests_in.
  // Both become friends; tells the other side (1001 accepted) and swaps presence.
  static auto make_friends = [](Call& c, Account* me, Account* them) {
    me->friends.insert(them->pid);
    them->friends.insert(me->pid);
    me->friend_requests_in.erase(them->pid);
    them->friend_requests_in.erase(me->pid);
    c.ctx.store.save(me->pid);
    c.ctx.store.save(them->pid);
    c.ctx.notify(them->pid, me->pid, kNotifyFriendRequest, me->pid, 1, me->name, 0);
    if (c.ctx.is_online(them->pid)) c.ctx.notify(me->pid, them->pid, kNotifyPresence, them->pid, 1, them->name, 0);
    c.ctx.notify(them->pid, me->pid, kNotifyPresence, me->pid, 1, me->name, 0);
  };
  auto add_friend = [](Call& c, Account* target) {
    auto* me = c.ctx.store.by_pid(c.conn->pid);
    if (!me || !target || target->pid == me->pid) { c.error = rmc::kErrInvalidUsername; return; }
    uint8_t rel = 2;  // pending
    if (me->friends.count(target->pid)) {
      rel = 1;
    } else if (me->friend_requests_in.erase(target->pid)) {
      // They already asked me: adding them back is the same as accepting.
      make_friends(c, me, target);
      rel = 1;
    } else {
      target->friend_requests_in.insert(me->pid);
      c.ctx.store.save(target->pid);
      c.ctx.notify(target->pid, me->pid, kNotifyFriendRequest, me->pid, 2, me->name, 0);
    }
    LOGI("[friends] %s -> %s: %s", me->name.c_str(), target->name.c_str(), rel == 1 ? "friends" : "request sent");
    c.out.u32(target->pid).string(target->name).u8(rel).u32(0);
  };
  // 20.3 AddFriendWithDetails(pid, details, message)
  d.add(20, 3, [add_friend](Call& c) { add_friend(c, c.ctx.store.by_pid(c.in.u32())); });
  // 20.4 AddFriendByNameWithDetails(name, details, message)
  d.add(20, 4, [add_friend](Call& c) { add_friend(c, c.ctx.store.by_name(c.in.string())); });
  // 20.5 AcceptFriendship(pid) -> bool
  d.add(20, 5, [](Call& c) {
    uint32_t other = c.in.u32();
    auto* me = c.ctx.store.by_pid(c.conn->pid);
    auto* them = c.ctx.store.by_pid(other);
    bool ok = me && them && me->friend_requests_in.count(other);
    if (ok) make_friends(c, me, them);
    if (me) LOGI("[friends] %s accepts %s: %s", me->name.c_str(), them ? them->name.c_str() : "?",
                 ok ? "friends" : "no request from them");
    c.out.u8(ok ? 1 : 0);
  });
  // 20.6 DeclineFriendship(pid) -> bool
  d.add(20, 6, [](Call& c) {
    uint32_t other = c.in.u32();
    auto* me = c.ctx.store.by_pid(c.conn->pid);
    bool ok = me && me->friend_requests_in.erase(other);
    if (ok) {
      c.ctx.store.save(me->pid);
      c.ctx.notify(other, me->pid, kNotifyFriendRequest, me->pid, 0, me->name, 0);
    }
    if (me) LOGI("[friends] %s declines pid %u: %s", me->name.c_str(), other, ok ? "request removed" : "no request from them");
    c.out.u8(ok ? 1 : 0);
  });
  // 20.9 ClearRelationship(pid) -> bool
  d.add(20, 9, [](Call& c) {
    uint32_t other = c.in.u32();
    auto* me = c.ctx.store.by_pid(c.conn->pid);
    auto* them = c.ctx.store.by_pid(other);
    if (me) { me->friends.erase(other); me->friend_requests_in.erase(other); c.ctx.store.save(me->pid); }
    if (them) { them->friends.erase(c.conn->pid); them->friend_requests_in.erase(c.conn->pid); c.ctx.store.save(other); }
    if (me) LOGI("[friends] %s removes pid %u (friend or request)", me->name.c_str(), other);
    c.out.u8(1);
  });
  // 20.12 GetDetailedList(relationship, reversed) -> list<(pid, name, relationship, details, status)>
  // Not reversed = players I have that relationship with, reversed = players who have it with me.
  // So (2, false) = requests I sent, (2, true) = requests sent to me: the game's
  // TaskRDV_GetFriendshipInvites (@1ad9e60) asks for (2, true).
  d.add(20, 12, [](Call& c) {
    uint8_t rel = c.in.u8();
    bool reversed = c.in.remaining() ? c.in.boolean() : false;
    auto* me = c.ctx.store.by_pid(c.conn->pid);
    std::vector<uint32_t> pids;
    if (me && rel == 1) pids.assign(me->friends.begin(), me->friends.end());
    if (me && rel == 2 && reversed) pids.assign(me->friend_requests_in.begin(), me->friend_requests_in.end());
    if (me && rel == 2 && !reversed)
      for (uint32_t p = Store::kFirstPid; auto* a = c.ctx.store.by_pid(p); p++)
        if (a->friend_requests_in.count(me->pid)) pids.push_back(p);
    LOGD("[friends] %s list rel %u%s: %zu", me ? me->name.c_str() : "?", rel, reversed ? " reversed" : "", pids.size());
    c.out.u32((uint32_t)pids.size());
    for (auto p : pids) write_friend(c, p, rel);
  });

  // ---- Friend messages (142) and lookup (143) ------------------------------------------------
  d.add(142, 1, [](Call& c) {  // SendMessage(pid, text): shown as the friend-request text; nothing to store
    c.in.u32();
  });
  d.add(142, 2, [](Call& c) { c.out.u32(0); });  // GetMessages -> empty list
  d.add(142, 3, [](Call& c) { c.in.u32(); });    // DeleteMessages(pid)
  d.add(143, 1, [](Call& c) {                     // LookupByName(name) -> list<(pid, name)>
    auto* a = c.ctx.store.by_name(c.in.string());
    c.out.u32(a ? 1 : 0);
    if (a) c.out.u32(a->pid).string(a->name);
  });

  // ---- Messaging (23) ----------------------------------------------------------------------
  d.add(23, 4, [](Call& c) { c.out.u32(0); });  // GetMessageHeaders(...) -> empty

  // ---- PersistentStore (24) and game settings (113) -----------------------------------------
  d.add(24, 4, [](Call& c) {  // GetItem(group, name) -> (buffer, bool found)
    c.in.u32();
    std::string name = c.in.string();
    auto before = c.ctx.gamesettings_before.find(name);
    bool now = name == c.ctx.gamesettings_name && !c.ctx.gamesettings.empty();
    if (!now && before == c.ctx.gamesettings_before.end()) {
      LOGW("PersistentStore: '%s' not available (put the game settings file in the data folder)", name.c_str());
      c.out.u32(0).u8(0);
      return;
    }
    // The original reply ends with a found flag (0x01) after the buffer (session2/3 captures:
    // 134777 = 4 + 134772 + 1). Without it the game hangs at "Updating Animus Parameters".
    c.out.buffer(now ? c.ctx.gamesettings : before->second).u8(1);
  });
  d.add(113, 6, [](Call& c) {  // game constants for the client's build hash
    c.in.u32();
    for (uint32_t v : {3u, 1u, 50u, 50u, 50u, 60u, 1u}) c.out.u32(v);
  });
  d.add(113, 7, [](Call& c) {  // FindSettings(?, ?, pattern) -> (found, name, size)
    bool have = !c.ctx.gamesettings.empty();
    if (have) c.ctx.gamesettings_of[c.conn->pid] = c.ctx.gamesettings_name;
    c.out.u32(have ? 1 : 0).string(have ? c.ctx.gamesettings_name : "").u32((uint32_t)c.ctx.gamesettings.size());
  });

  // ---- Account, news, privileges, localisation -----------------------------------------------
  d.add(29, 3, [](Call& c) {  // GetAccount
    c.out.string(std::to_string(c.conn->pid)).string(c.conn->username);
    c.out.bytes(unhex("01000000000000000000"));
    c.out.string(c.conn->username + "@acr.local");  // e-mail (the original always had one)
    c.out.bytes(unhex("000000000000000000000000030042450000000100000100000100000000000001"));
  });
  d.add(31, 2, [](Call& c) { c.out.u32(0); });
  auto news = [](Call& c, bool with_body) {
    c.out.bytes(unhex("01000000010000000200000002000000000000000100000070cfaa1f000000000000000000000000000000000000"));
    c.out.string(c.ctx.cfg.news_title).string(c.ctx.cfg.news_url);
    if (with_body) c.out.string(c.ctx.cfg.news_body);
  };
  d.add(31, 8, [news](Call& c) { news(c, false); });
  d.add(31, 9, [news](Call& c) { news(c, true); });
  d.add(33, 1, [](Call& c) {
    c.out.bytes(unhex("02000000000000000100000100000000000000000000000000000000000008005562694e6577730001000000"));
  });
  d.add(35, 1, [](Call& c) {  // GetPrivileges(locale): everything allowed, all DLC owned
    std::vector<std::pair<uint32_t, std::string>> p = {{1, "Allow to play online"}};
    for (uint32_t i = 1000; i <= 1018; i++) p.emplace_back(i, "unknown");
    p.emplace_back(1019, "DLC_1");
    p.emplace_back(1020, "DLC_2");
    p.emplace_back(1021, "DLC_3");
    p.emplace_back(1100, "unknown");
    c.out.u32((uint32_t)p.size());
    for (auto& e : p) c.out.u32(e.first).u32(e.first).string(e.second);
  });
  d.add(39, 2, [](Call&) {});

  // ---- Profile statistics (108) -------------------------------------------------------------
  // 108.2 Write(list<board{id, list<(u8 stat, record, u8 method)>}>)
  d.add(108, 2, [](Call& c) {
    uint32_t nb = c.in.u32();
    bool bonus = false;
    for (uint32_t b = 0; b < nb; b++) {
      uint32_t board = c.in.u32();
      uint32_t n = c.in.u32();
      for (uint32_t i = 0; i < n; i++) {
        uint8_t id = c.in.u8();
        StatRecord rec = read_stat(c.in);
        uint8_t method = c.in.u8();
        // Board 1: stat 1 = XP, sent as what the match earned; 14 = the prestige that follows from the total.
        if (board == 1 && id == 1 && method == 0 && rec.value > 0) {
          int32_t earned = rec.value;
          rec.value = (int32_t)c.ctx.xp_bonus.apply((uint32_t)earned);
          if (rec.value != earned) {
            bonus = true;
            LOGI("[bonus] pid %u: %d XP earned, %d given", c.conn->pid, earned, rec.value);
          }
        }
        c.ctx.store.write_stat(c.conn->pid, board, id, rec, method);
      }
    }
    auto* a = c.ctx.store.by_pid(c.conn->pid);
    if (bonus && a) {
      LevelTable levels{read_level_table(c.ctx.gamesettings)};
      auto& stats = a->stats[1];
      if (levels.known()) stats[14].value = levels.prestige((uint32_t)std::max(0, stats[1].value));
      c.ctx.profile_revision[a->pid]++;  // its game counted what it earned itself: have it load the total
    }
    c.ctx.store.save(c.conn->pid);
  });
  // 108.3 Read(list<board{id, list<u32 stat>}>, list<player name>)
  d.add(108, 3, [](Call& c) {
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> boards;
    uint32_t nb = c.in.u32();
    for (uint32_t b = 0; b < nb; b++) {
      uint32_t id = c.in.u32();
      boards.emplace_back(id, c.in.u32_list());
    }
    auto names = c.in.string_list();
    std::vector<Account*> players;
    for (auto& n : names)
      if (auto* a = c.ctx.store.by_name(n)) players.push_back(a);
    StatRecord zero;
    c.out.u32((uint32_t)players.size());
    for (auto* a : players) {
      c.out.u32(a->pid).string(a->name).u32((uint32_t)boards.size());
      for (auto& b : boards) {
        c.out.u32(b.first).u64(0).u32((uint32_t)b.second.size());
        const Account* src = b.first == Store::kLookBoard ? c.ctx.store.look_of(a) : a;
        auto bit = src->stats.find(b.first);
        for (auto sid : b.second) {
          const StatRecord* cur = &zero;
          if (bit != src->stats.end()) {
            auto s = bit->second.find((uint8_t)sid);
            if (s != bit->second.end()) cur = &s->second;
          }
          c.out.u8((uint8_t)sid);
          write_stat(c.out, *cur);
          c.out.u8(1);
          write_stat(c.out, zero);
          write_stat(c.out, zero);
        }
        c.out.u64(quazal_now());
      }
    }
  });

  // ---- Tracking (109) and misc Ubisoft services ----------------------------------------------
  // 109.1 SetPresence(u32 which fields, string data): shown to friends through 109.2.
  d.add(109, 1, [](Call& c) {
    c.in.u32();
    std::string data = c.in.string();
    if (data.size() <= 1024) c.ctx.presence[c.conn->pid] = data;
  });
  d.add(109, 2, [](Call& c) {
    auto pids = c.in.u32_list();
    std::vector<uint32_t> on;
    for (auto p : pids) if (c.ctx.is_online(p)) on.push_back(p);
    c.out.u32((uint32_t)on.size());
    for (auto p : on) {
      auto it = c.ctx.presence.find(p);
      c.out.u32(p).u8(1).u32(Store::kTrackingPid).string(it == c.ctx.presence.end() ? "00000000" : it->second);
    }
  });
  d.add(111, 1, [](Call& c) { c.out.u8(1); });
  d.add(120, 5, [](Call& c) { c.out.u32(0); });  // Uplay rewards: none
  d.add(120, 6, [](Call& c) { c.out.u32(0); });
  d.add(5002, 1, [](Call& c) { c.out.u32(0); });
  d.add(5003, 1, [](Call& c) { c.out.u32(0); });
  d.add(5005, 1, [](Call&) {});
  d.add(5008, 1, [](Call& c) { c.out.u64(quazal_now()).u32(0); });
  d.add(5008, 3, [](Call&) {});  // friends ladder post (pid, board, score): accepted, not ranked yet
  d.add(7100, 1, [](Call& c) {
    c.in.u32();
    std::string a = c.in.string(), b = c.in.string();
    c.out.u32(1).u64(0).u8(0).string(a).string(b);
  });
  d.add(7100, 2, [](Call& c) { c.out.u64(quazal_now()); });
  d.add(7100, 3, [](Call& c) { c.out.u32(1); });

  // ---- Credits wallet (7003) -----------------------------------------------------------------
  d.add(7003, 4, [](Call& c) {  // AddCredits(amount) -> balance. The client decides the amount.
    uint32_t amount = c.ctx.credits_bonus.apply(std::min(c.in.u32(), kMaxCreditsPerMatch));
    auto* a = c.ctx.store.by_pid(c.conn->pid);
    if (!a) { c.out.u32(0); return; }
    a->credits += amount;
    c.ctx.store.save(a->pid);
    c.out.u32(a->credits);
  });
  d.add(7003, 6, [](Call& c) {  // GetBalance
    auto* a = c.ctx.store.by_pid(c.conn->pid);
    c.out.u32(a ? a->credits : 0);
  });
  d.add(7003, 10, [](Call& c) {  // Purchase(qty, item, price) -> (ok, balance)
    c.in.u32();
    uint32_t item = c.in.u32(), price = c.in.u32();
    auto* a = c.ctx.store.by_pid(c.conn->pid);
    bool ok = a && a->credits >= price;
    if (ok) {
      a->credits -= price;
      a->owned_items.insert(item);
      c.ctx.store.save(a->pid);
    }
    c.out.u8(ok ? 1 : 0).u32(a ? a->credits : 0);
  });
  d.add(7003, 11, [](Call& c) {  // items bought earlier -> list of {u32 item, u64 when}; the game unlocks them
    auto* a = c.ctx.store.by_pid(c.conn->pid);
    c.out.u32(a ? (uint32_t)a->owned_items.size() : 0);
    if (a)
      for (auto item : a->owned_items) c.out.u32(item).u64(quazal_now());
  });
}

}  // namespace acr
