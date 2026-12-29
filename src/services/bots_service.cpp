// Community protocol 250: calls our own client code (the PC injector / exe patch) makes.
// The stock game never calls it, so Animus-style clients are unaffected. The patch calls 250.1 at
// login: an answer means "our server" (Enhanced mode); an error or no answer means Stock mode.
//
//   250.1 Hello(u32 client_api) -> u32 server_api, u32 features (bit 0 = bots), string server name
//   250.2 GetBots(list<string> players in the match)
//         -> u32 fill_to, list<{u32 pid, string name, string look account, u32 rating, string skill}>
//         rating = what the bot plays at for these players (average of their ratings for it)
//   250.3 ReportMatch(list<{string name, i32 score}> bots, list<{string name, i32 score}> players)
//         -> list<{string bot, string player, u32 new rating}>
#include <algorithm>
#include <cstdlib>
#include "services/registry.h"

namespace acr {
namespace {
constexpr uint32_t kApi = 1;
constexpr uint32_t kFeatureBots = 1;

// +1 the player clearly beat the bot, -1 the bot clearly won, 0 close (within 10%, at least 100 points).
int outcome(int32_t player, int32_t bot) {
  int32_t margin = std::max<int32_t>(100, std::max(std::abs(player), std::abs(bot)) / 10);
  if (player - bot > margin) return 1;
  if (bot - player > margin) return -1;
  return 0;
}
}  // namespace

void register_bots_service(Dispatcher& d) {
  d.add(250, 1, [](Call& c) {
    c.in.u32();
    std::string name = c.ctx.cfg.client_server_name.empty() ? "acr-dedicated" : c.ctx.cfg.client_server_name;
    c.out.u32(kApi).u32(kFeatureBots).string(name);
  });
  d.add(250, 2, [](Call& c) {
    auto players = c.in.string_list();
    auto bots = c.ctx.store.bot_pids();
    c.out.u32(c.ctx.cfg.bots_fill_to).u32((uint32_t)bots.size());
    for (auto pid : bots) {
      Account* b = c.ctx.store.by_pid(pid);
      int sum = 0, n = 0;
      for (auto& p : players) { sum += c.ctx.store.bot_rating(*b, p); n++; }
      int rating = n ? (sum + n / 2) / n : c.ctx.store.bot_rating(*b, "");
      const Account* look = c.ctx.store.look_of(b);
      c.out.u32(pid).string(b->name).string(look ? look->name : b->name).u32((uint32_t)rating).string(b->skill);
    }
  });
  d.add(250, 3, [](Call& c) {
    struct Entry { std::string name; int32_t score; };
    auto read = [&] {
      std::vector<Entry> v(c.in.u32());
      for (auto& e : v) { e.name = c.in.string(); e.score = (int32_t)c.in.u32(); }
      return v;
    };
    auto bots = read();
    auto players = read();
    std::vector<std::tuple<std::string, std::string, int>> changed;
    for (auto& be : bots) {
      Account* b = c.ctx.store.by_name(be.name);
      if (!b || !b->bot) continue;
      for (auto& pe : players) {
        Account* p = c.ctx.store.by_name(pe.name);
        if (!p || p->bot) continue;
        int r = c.ctx.store.record_bot_result(*b, p->name, outcome(pe.score, be.score));
        changed.emplace_back(b->name, p->name, r);
      }
    }
    c.out.u32((uint32_t)changed.size());
    for (auto& t : changed) c.out.string(std::get<0>(t)).string(std::get<1>(t)).u32((uint32_t)std::get<2>(t));
  });
}

}  // namespace acr
