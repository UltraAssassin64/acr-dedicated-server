#pragma once
// Bots in public matchmaking. A player whose search finds nobody opens a match of their own, waits in it for about 18 s
// and searches again. Once they have waited long enough bots come in one after another, as players would. They come and
// go now and then, and one leaves as soon as a real player looking for a match can have its place.
// This only decides; the server's main loop (app.cpp) shows it the matches and lets bots join and leave.
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace acr {

struct MatchmakingSettings {
  bool on = false;
  int wait_s = 25;     // how long a player looks for others before bots come
  int failed = 0;      // ... and how many matches of their own they must have closed again, still alone
  int free_spots = 0;  // left open for players; 0 = fill the match
  bool come_go = true; // bots also leave now and then, and others take their place
};
// "on", "off", "wait=25 failed=2 free=2 come_go=off". False and what is wrong in `error` if it can't be read.
bool set_matchmaking(const std::string& text, MatchmakingSettings* s, std::string* error);
std::string matchmaking_text(const MatchmakingSettings& s);

struct PublicMatch {
  uint32_t id = 0, host = 0;
  std::set<uint32_t> humans;  // the host too
  int bots = 0;               // also those on their way in
  int slots = 8;
  uint32_t round = 0;         // another number = the session went on to its next match
};

class Matchmaker {
 public:
  explicit Matchmaker(uint32_t seed = 1) : seed_(seed) {}
  enum class Do { Nothing, Join, Leave, MakeRoom };  // MakeRoom: a player wants the place, so it can't wait
  struct Order {
    uint32_t match = 0;
    Do what = Do::Nothing;
  };
  MatchmakingSettings settings;
  // All open public matches with a real player as host. `busy`: the match the bots are in, 0 = they are free.
  Order step(uint64_t now, const std::vector<PublicMatch>& matches, uint32_t busy);
  // A search is about to offer this full match to a player.
  void wants_in(uint64_t now, uint32_t player, uint32_t match);
  // The player left this match twice: no search offers it to them until it goes on to its next match.
  bool avoids(uint64_t now, uint32_t player, uint32_t match) const;
  // The host left and the match went on as another session.
  void moved(uint32_t from, uint32_t to);

 private:
  struct Seen {
    uint32_t host = 0, round = 0;
    uint64_t since = 0;
    std::set<uint32_t> humans;
    bool company = false;     // another real player was in
    uint64_t next_join = 0, next_leave = 0;
    uint64_t room_until = 0;  // a place is kept for whom a bot left
    std::set<uint32_t> room_for;
    int to_leave = 0;
  };
  struct Looking {  // a player who hosts and is alone
    uint64_t since = 0, ended = 0;
    int failed = 0;
  };
  struct Quits {
    int times = 0;
    uint64_t last = 0;
  };
  uint32_t seed_;
  std::map<uint32_t, Seen> seen_;
  std::map<uint32_t, Looking> looking_;
  std::map<std::pair<uint32_t, uint32_t>, Quits> quits_;  // player, match
  uint64_t between(uint64_t from_ms, uint64_t to_ms);
};

}  // namespace acr
