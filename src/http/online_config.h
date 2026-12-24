#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "core/config.h"
#include "net/socket.h"

namespace acr {

// Tiny HTTP/1.0 server.
//   GET /OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=<id>&target=client
//     the game's bootstrap request: JSON list the client reads its server addresses from.
//   GET /acr/client/manifest.txt and /acr/client/<file>
//     client files for acr-launcher, when client_files_dir is set.
//   GET /acr/maps?name=<player>&folder=<the game's multi folder>
//   GET /acr/match?name=<player>...
//   GET /acr/profile?name=<player>...
//   GET /acr/rules?name=<player>
//     the game's rules on this server as numbers, for the client to put into the running game (services/rules.h).
//     a player's own level, prestige, XP and credits (services/profile.h).
class OnlineConfigServer {
 public:
  explicit OnlineConfigServer(const Config& cfg) : cfg_(cfg) {}
  bool start();
  void poll();
  intptr_t fd() const { return listener_.fd(); }
  // Server addresses as the client at client_ip should use them (0 = public_ip).
  std::string config_json(uint32_t client_ip = 0) const;
  // Scans client_files_dir and builds the manifest. Called by start(); public for tests.
  bool load_client_files();
  const std::string& client_manifest() const { return manifest_; }
  // Returns the response for a request path (status line code, content type, body).
  struct Response { int code = 404; std::string type = "text/plain"; std::string body = "not found"; };
  Response handle(const std::string& path, uint32_t client_ip = 0) const;
  // Answers /acr/profile: (query, client address, sent by a game console, status code) -> text.
  std::function<std::string(const std::string&, uint32_t, bool, int&)> on_profile;
  // Answers /acr/breakers, a game's list of its match's chase breakers (services/profile.h).
  std::function<std::string(const std::string&, uint32_t, bool, int&)> on_breakers;
  // Answers /acr/maps: a game on this same PC says where its map files are.
  std::function<std::string(const std::string&, uint32_t, bool, int&)> on_maps;
  // Answers /acr/rules.
  std::function<std::string(const std::string&, uint32_t, bool, int&)> on_rules;
  // Answers /acr/match, the match settings page of the game's menu.
  std::function<std::string(const std::string&, uint32_t, bool, int&)> on_match;
 private:
  struct Client {
    std::string buf;
    std::string out;
    size_t sent = 0;
    bool responding = false;
    net::Endpoint from;
  };
  void respond(Client& c);
  const Config& cfg_;
  net::TcpListener listener_;
  std::map<intptr_t, Client> clients_;
  std::map<std::string, std::string> client_files_;  // relative path -> contents
  std::string manifest_;
};

}  // namespace acr
