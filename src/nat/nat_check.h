#pragma once
#include <cstdint>
#include "core/config.h"
#include "net/socket.h"

namespace acr {

// NAT check servers (NatServer1/NatServer2). 16-byte big-endian messages:
//   request : u32 type | 8 bytes 0 | u32 client's local IP
//   response: u32 type | u16 0 | u16 mapped port | u32 mapped IP | u32 0
// Types 1 and 4 ask for the mapped address (from server 1 and 2). Types 2 and 3 ask for replies
// from another port / another IP; like the community server we stay silent, which makes clients
// assume a port-restricted NAT (the safe choice for a single-IP host).
class NatCheckServer {
 public:
  explicit NatCheckServer(const Config& cfg) : cfg_(cfg) {}
  bool start();
  void poll();
  intptr_t fd1() const { return s1_.fd(); }
  intptr_t fd2() const { return s2_.fd(); }
 private:
  void handle(net::UdpSocket& s, int which);
  const Config& cfg_;
  net::UdpSocket s1_, s2_;
};

}  // namespace acr
