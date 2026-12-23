#pragma once
#include <chrono>
#include <map>
#include <string>
#include "net/socket.h"

namespace acr {

// Stand-in for the Xbox Live session search that the 360 build uses instead of the Quazal lobbies.
// The emulator/runtime side turns the console's XSession calls into these requests:
//   GET /xlive/session/create?id=<16 hex>&info=<120 hex>&nonce=..&pub=N&priv=N&ctx=id:val,..&props=id:hex,..
//   GET /xlive/session/update?id=..&<any fields>     only from the address that created it
//   GET /xlive/session/delete?id=..                  same
//   GET /xlive/session/get?id=..                     the session as one "key=value&..." line
//   GET /xlive/session/search?max=N&ctx=id:val,..    matching open sessions, one per line
// The fields are opaque here, except the ones the search uses. A session that isn't updated for a
// minute is dropped, so the owner repeats an empty update as a heartbeat.
class SessionDirectory {
 public:
  // Returns false for a refused or unknown request.
  bool handle(const std::string& path, const net::Endpoint& from, std::string& body);
 private:
  using Fields = std::map<std::string, std::string>;
  using Clock = std::chrono::steady_clock;
  struct Session {
    Fields fields;
    uint32_t owner_ip = 0;
    Clock::time_point seen;
  };
  static std::string line(const Session& s);
  void expire();
  std::map<std::string, Session> sessions_;
};

}  // namespace acr
