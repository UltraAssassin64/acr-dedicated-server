#include "nat/nat_check.h"
#include "core/log.h"

namespace acr {

bool NatCheckServer::start() {
  if (!s1_.bind(cfg_.bind_ip, cfg_.nat_port1) || !s2_.bind(cfg_.bind_ip, cfg_.nat_port2)) {
    LOGE("[nat] cannot bind UDP %u/%u", cfg_.nat_port1, cfg_.nat_port2);
    return false;
  }
  LOGI("[nat] NAT check on UDP %u and %u", cfg_.nat_port1, cfg_.nat_port2);
  return true;
}

void NatCheckServer::handle(net::UdpSocket& s, int which) {
  uint8_t b[64];
  net::Endpoint from;
  for (int i = 0; i < 64; i++) {
    int n = s.recv(b, sizeof b, from);
    if (n <= 0) return;
    if (n != 16) continue;
    uint32_t type = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    if (!((type == 1 && which == 1) || (type == 4 && which == 2))) {
      // Types 2 and 3 ask for a reply from another address/port; the original server never
      // answered them either. Log them so a stalled NAT test shows how far it got.
      LOGD("[nat] type %u on port %u from %s (no reply, as the original)", type, which == 1 ? cfg_.nat_port1 : cfg_.nat_port2, from.str().c_str());
      continue;
    }
    uint8_t r[16] = {0};
    r[3] = (uint8_t)type;
    r[6] = (uint8_t)(from.port >> 8);
    r[7] = (uint8_t)from.port;
    r[8] = (uint8_t)(from.ip >> 24);
    r[9] = (uint8_t)(from.ip >> 16);
    r[10] = (uint8_t)(from.ip >> 8);
    r[11] = (uint8_t)from.ip;
    s.send(from, r, sizeof r);
    LOGD("[nat] type %u from %s", type, from.str().c_str());
  }
}

void NatCheckServer::poll() {
  handle(s1_, 1);
  handle(s2_, 2);
}

}  // namespace acr
