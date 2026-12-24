#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace acr {

// One statistic as the client writes it (protocol 108). We keep the whole record so we can
// echo the client's metadata back unchanged; only `value` is combined across writes.
struct StatRecord {
  int32_t value = 0;
  uint32_t meta[4] = {0, 0, 0, 0};
  std::string text;      // used by string-valued boards (challenge progress)
  uint8_t kind = 1;      // trailing type byte
};

struct Account {
  uint32_t pid = 0;
  std::string name;
  std::string salt;
  std::string pwhash;    // hex HMAC-MD5(salt, password); see Store::check_password
  uint32_t credits = 0;
  std::set<uint32_t> friends;
  std::set<uint32_t> friend_requests_in;  // pids that asked to be our friend
  std::set<uint32_t> owned_items;         // store purchases (7003.10)
  // board id -> stat id -> record
  std::map<uint32_t, std::map<uint8_t, StatRecord>> stats;
  // Bot players (see store/bots.h): no password can log in; the look may come from another account.
  bool bot = false;
  std::string look_from;   // account whose avatar and emblem this bot shows; empty = its own
  std::string skill;       // adaptive | easy | normal | hard (used by the in-game bot code)
  int skill_min = 30, skill_max = 90;  // range an adaptive rating may move in
};

// Learned bot ratings (bots-state.txt): one per bot and human player, 0..100. Easy/normal/hard are
// 25/50/75. After each match the rating moves by kStep x the average of the last 10 results
// (+1 the player won, -1 the bot won, 0 close), so a single lucky match barely moves it.
struct BotRating {
  int rating = 50;
  std::string history;  // last 10 results, oldest first: W (player won), L (bot won), D
};

// File-backed account database. Everything lives under data_dir; writes are whole-file and
// happen on every change (the data is tiny). Single process only.
class Store {
 public:
  static constexpr uint32_t kFirstPid = 9500;
  static constexpr uint32_t kTrackingPid = 105;   // "Tracking" telemetry account the client logs into
  static constexpr uint32_t kSecureServerPid = 4096;

  bool open(const std::string& data_dir, uint32_t start_credits);

  // Returns the account, creating it on first login. nullopt if the password is wrong.
  std::optional<uint32_t> login(const std::string& name, const std::string& password);
  Account* by_pid(uint32_t pid);
  Account* by_name(const std::string& name);
  void save(uint32_t pid);  // persist one account (call after modifying it)

  // Stats (protocol 108). method: 0 add, 1 subtract, 2 replace, 3 keep max.
  void write_stat(uint32_t pid, uint32_t board, uint8_t id, const StatRecord& rec, uint8_t method);

  // Board 9 holds the player's look (TemplarProfile): 1 avatar, 2 emblem pattern, 3 pattern colour,
  // 4 emblem symbol, 5 symbol colour (ids are game asset hashes, colours ARGB).
  static constexpr uint32_t kLookBoard = 9;
  // Creates or updates the bot accounts listed in the roster file (one per line, see bots.cpp).
  // Writes a default roster first if the file does not exist. Returns the number of bots.
  size_t load_bots(const std::string& roster_path);
  std::vector<uint32_t> bot_pids() const;
  // The account whose look should be shown for `a` (itself unless it is a bot with look=...).
  const Account* look_of(const Account* a);

  // Rating of a bot against a player (fixed-skill bots return their level).
  int bot_rating(const Account& bot, const std::string& player);
  // Record one result: +1 the player beat the bot, -1 the bot won, 0 close. Returns the new rating.
  int record_bot_result(const Account& bot, const std::string& player, int result);
  static int skill_level(const std::string& skill);  // easy 25, normal 50, hard 75, else -1

 private:
  bool load_all();
  void save_index();
  std::string account_path(uint32_t pid) const;
  std::string dir_;
  uint32_t start_credits_ = 15;
  uint32_t next_pid_ = kFirstPid;
  std::map<uint32_t, Account> accounts_;
  std::map<std::string, uint32_t> by_name_;  // lowercase name -> pid
  std::string bots_state_path_;
  std::map<std::pair<std::string, std::string>, BotRating> bot_ratings_;  // (bot, player) lowercase
  void load_bot_ratings();
  void save_bot_ratings();
};

}  // namespace acr
