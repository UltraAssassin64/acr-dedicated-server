#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "net/socket.h"

namespace acr {

// UDP relay for players whose NATs block direct peer-to-peer traffic.
// Every online player gets one relay port and a relay URL (type=3) next to their direct URL.
// A datagram arriving on player X's port from player Y's real address is sent on to X from
// Y's own relay port, so each side only ever sees the other's relay address. This matches the
// traffic recorded from the original community service (one port per player, 31000 upwards).
class Relay {
 public:
  bool start(const std::string& bind_ip, uint16_t base_port, int slots);
  bool enabled() const { return !slots_.empty(); }
  // Assign (or refresh) a slot for a player; returns the relay port, 0 if none free.
  uint16_t attach(uint32_t pid, const net::Endpoint& real);
  void detach(uint32_t pid);
  uint16_t port_of(uint32_t pid) const;
  void poll();
  std::vector<intptr_t> fds() const;
 private:
  struct Slot {
    std::unique_ptr<net::UdpSocket> sock;
    uint32_t pid = 0;
    net::Endpoint real;
    uint64_t forwarded = 0;
  };
  Slot* by_endpoint(const net::Endpoint& e);
  std::vector<Slot> slots_;
};

}  // namespace acr
