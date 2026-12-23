#pragma once
#include <cstdint>
#include <map>
#include <string>
#include "core/config.h"
#include "http/session_directory.h"
#include "net/socket.h"

namespace acr {

// Tiny HTTP/1.0 server for the game's bootstrap request:
//   GET /OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=<id>&target=client
// Answers with the JSON list the client reads its server addresses from.
class OnlineConfigServer {
 public:
  explicit OnlineConfigServer(const Config& cfg) : cfg_(cfg) {}
  bool start();
  void poll();
  intptr_t fd() const { return listener_.fd(); }
  std::string config_json() const;
 private:
  struct Client {
    std::string buf;
    net::Endpoint from;
  };
  void respond(intptr_t fd, const Client& c);
  const Config& cfg_;
  net::TcpListener listener_;
  std::map<intptr_t, Client> clients_;
  SessionDirectory sessions_;
};

}  // namespace acr
