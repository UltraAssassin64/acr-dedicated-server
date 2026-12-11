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

 private:
  bool load_all();
  void save_index();
  std::string account_path(uint32_t pid) const;
  std::string dir_;
  uint32_t start_credits_ = 15;
  uint32_t next_pid_ = kFirstPid;
  std::map<uint32_t, Account> accounts_;
  std::map<std::string, uint32_t> by_name_;  // lowercase name -> pid
};

}  // namespace acr
