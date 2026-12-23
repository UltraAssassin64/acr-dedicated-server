#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace acr {

struct ServerContext;
struct Account;

// Total XP each level starts at (level 1 first), read from the game settings bundle, which is where
// the game gets it too. Empty when the bundle is missing or can't be read.
std::vector<uint32_t> read_level_table(const std::vector<uint8_t>& gamesettings);

// The game stores no level or prestige: it works both out of the total XP. The last level starts at
// M XP; from there every further M XP is one prestige, and the game caps them at 99.
struct LevelTable {
  std::vector<uint32_t> xp;
  bool known() const { return !xp.empty() && xp.back() > 0; }
  int max_level() const { return (int)xp.size(); }
  int level(uint32_t total) const;     // 1..max_level
  int prestige(uint32_t total) const;  // -1 below the last level, as the game keeps it
  uint32_t xp_for_level(int level) const { return xp[(size_t)level - 1]; }
  uint32_t xp_for_prestige(int prestige) const { return xp.back() * (uint32_t)(prestige + 1); }
};

// "a=1&b=2" as names and values, %-escapes undone.
std::map<std::string, std::string> parse_query(const std::string& q);
// Whether a setting such as profile_edit (off, local, on) lets a player at this address in.
bool edit_allowed(const std::string& mode, uint32_t client_ip);

// Changes a player's XP (level, prestige) and credits while the server runs. Used by `profile` in
// the server window (any player) and by the game console's `profile` through GET /acr/profile (the
// player's own account). Games with our injector poll that address and load a change without a restart.
class ProfileEditor {
 public:
  explicit ProfileEditor(ServerContext& ctx) : ctx_(ctx) {}
  void load_levels();
  // Gives every bot account that has no XP yet a level, some of them a prestige, like a real player's.
  // Kept in the account; `profile <bot> level <n>` changes it.
  void fill_bots();
  uint32_t xp_of(const Account& a) const;
  // 1..50, 0 without a level table.
  int level_of(const Account& a) const { return levels_.known() ? levels_.level(xp_of(a)) : 0; }
  // `profile ...` in the server window; args are the words after "profile". Returns lines to print.
  std::string command(const std::vector<std::string>& args);
  // GET /acr/profile?name=<player>[&level=|&prestige=|&xp=|&credits=<n>]. The caller must be that
  // player: online, connected from the same address. `may_edit` is false for requests that no game
  // console sent. Returns the reply text; code is the HTTP status.
  std::string http(const std::string& query, uint32_t client_ip, bool may_edit, int& code);

  // The player whose game sent `query`, null if it isn't signed in from that address.
  const Account* asker(const std::string& query, uint32_t client_ip) const;

  // GET /acr/breakers?name=<player>&world=<hex>&list=<id,x,y,z;...>: where the chase breakers of that
  // player's match are, for the bots. Same check of who asks.
  std::string breakers(const std::string& query, uint32_t client_ip, int& code);

 private:
  // The account named in the query, if that player's game is what asks.
  Account* caller(const std::string& name, uint32_t client_ip) const;
  // Applies one field. False with a message in err when the value is not valid.
  bool set(Account& a, const std::string& field, const std::string& value, std::string& err);
  std::string describe(const Account& a) const;
  ServerContext& ctx_;
  LevelTable levels_;
};

}  // namespace acr
