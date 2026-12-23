#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "services/rewards.h"
#include "core/config.h"
#include "prudp/server.h"
#include "rmc/message.h"
#include "rmc/stream.h"
#include "store/store.h"

namespace acr {

struct GameSessions;
class Relay;

// Issued by the authentication server, redeemed by the secure server.
struct Ticket {
  uint32_t pid = 0;
  std::array<uint8_t, 16> session_key{};
};

// State shared by every service. Both PRUDP servers run in one process and share this.
struct ServerContext {
  Config cfg;
  Store store;
  std::map<uint32_t, Ticket> tickets;                 // ticket id -> ticket
  uint32_t next_ticket_id = 0xbeeb;
  std::map<uint32_t, prudp::ConnectionPtr> online;    // pid -> secure connection
  prudp::Server* secure = nullptr;                    // for pushing notifications
  Relay* relay = nullptr;                             // optional UDP relay
  std::unique_ptr<GameSessions> sessions;
  // The game settings bundle served by PersistentStore: the user's file with this server's rules in it (rules.h).
  std::vector<uint8_t> gamesettings;
  std::string gamesettings_name;
  std::map<std::string, std::vector<uint8_t>> gamesettings_before;  // a game may still be asking for these
  std::map<uint32_t, std::string> gamesettings_of;  // pid -> name of the bundle the player's game last looked up
  // Debugging aid: data/override/<proto>.<method>.hex replaces our reply body for that method
  // with the given bytes (e.g. copied from a capture), to bisect client problems.
  std::map<std::pair<uint32_t, uint32_t>, std::vector<uint8_t>> overrides;
  RewardRule xp_bonus, credits_bonus;
  std::map<uint32_t, uint32_t> profile_revision;  // pid -> changes the player's game has to load
  std::map<uint32_t, std::string> presence;  // pid -> last data from 109.1

  ServerContext();
  ~ServerContext();

  // Send a server->client RMC request (notifications, NAT probes). Fire-and-forget.
  void push(uint32_t pid, uint16_t proto, uint32_t method, const std::vector<uint8_t>& params);
  // NotificationEvent (proto 14, method 1).
  void notify(uint32_t to_pid, uint32_t source_pid, uint32_t type, uint32_t p1, uint32_t p2,
              const std::string& s = "", uint32_t p3 = 1);
  bool is_online(uint32_t pid) const { return online.count(pid) != 0; }
  // Relay URL for a player, as seen by a player at viewer_ip (0 = public), or "" when off or full.
  std::string relay_url(uint32_t pid, uint32_t viewer_ip = 0) const;
  uint32_t ip_of(uint32_t pid) const;  // address a player connects from (0 if offline)
};

struct Call {
  const prudp::ConnectionPtr& conn;
  ServerContext& ctx;
  rmc::Reader in;
  rmc::Writer out;
  uint32_t error = 0;  // non-zero -> RMC error response
};

using Method = std::function<void(Call&)>;

class Dispatcher {
 public:
  void add(uint16_t proto, uint32_t method, Method m) { methods_[{proto, method}] = std::move(m); }
  // Handles one request and returns the framed response, or an empty vector for non-requests.
  std::vector<uint8_t> dispatch(const prudp::ConnectionPtr& c, ServerContext& ctx, const rmc::Message& m,
                                const char* server_name);
 private:
  std::map<std::pair<uint16_t, uint32_t>, Method> methods_;
};

// Registration (one function per source file).
void register_auth(Dispatcher& d);
void register_secure(Dispatcher& d);
void register_game_services(Dispatcher& d);
void register_game_session(Dispatcher& d);
void register_bots_service(Dispatcher& d);

// PRUDP glue for the two Rendez-Vous servers.
class RmcHandler : public prudp::Handler {
 public:
  RmcHandler(ServerContext& ctx, bool secure);
  void set_server(prudp::Server* s) { server_ = s; }
  std::optional<std::vector<uint8_t>> on_connect(prudp::Connection& c, const std::vector<uint8_t>& payload) override;
  void on_message(const prudp::ConnectionPtr& c, const std::vector<uint8_t>& msg) override;
  void on_disconnect(const prudp::ConnectionPtr& c) override;
 private:
  ServerContext& ctx_;
  bool secure_;
  prudp::Server* server_ = nullptr;
  Dispatcher disp_;
};

// Secure CONNECT validation (secure.cpp).
std::optional<std::vector<uint8_t>> secure_connect(ServerContext& ctx, prudp::Connection& c,
                                                   const std::vector<uint8_t>& payload);
// Called when a player's secure connection goes away (game_session.cpp, game_services.cpp).
void session_player_left(ServerContext& ctx, uint32_t pid);
void presence_changed(ServerContext& ctx, uint32_t pid, bool online);

}  // namespace acr
