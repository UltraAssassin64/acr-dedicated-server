#include "nat/relay.h"
#include "core/log.h"

namespace acr {

bool Relay::start(const std::string& bind_ip, uint16_t base_port, int slots) {
  for (int i = 0; i < slots; i++) {
    Slot s;
    s.sock = std::make_unique<net::UdpSocket>();
    if (!s.sock->bind(bind_ip, (uint16_t)(base_port + i))) {
      LOGE("[relay] cannot bind UDP %u", base_port + i);
      return false;
    }
    slots_.push_back(std::move(s));
  }
  if (slots > 0) LOGI("[relay] %d slots on UDP %u-%u", slots, base_port, base_port + slots - 1);
  return true;
}

uint16_t Relay::attach(uint32_t pid, const net::Endpoint& real) {
  Slot* free_slot = nullptr;
  for (auto& s : slots_) {
    if (s.pid == pid) { s.real = real; return s.sock->port(); }
    if (!s.pid && !free_slot) free_slot = &s;
  }
  if (!free_slot) {
    LOGW("[relay] no free slot for pid %u", pid);
    return 0;
  }
  free_slot->pid = pid;
  free_slot->real = real;
  free_slot->forwarded = 0;
  return free_slot->sock->port();
}

void Relay::detach(uint32_t pid) {
  for (auto& s : slots_)
    if (s.pid == pid) {
      if (s.forwarded) LOGI("[relay] pid %u released (%llu packets relayed)", pid, (unsigned long long)s.forwarded);
      s.pid = 0;
      s.real = {};
    }
}

uint16_t Relay::port_of(uint32_t pid) const {
  for (auto& s : slots_)
    if (s.pid == pid) return s.sock->port();
  return 0;
}

Relay::Slot* Relay::by_endpoint(const net::Endpoint& e) {
  for (auto& s : slots_)
    if (s.pid && s.real == e) return &s;
  return nullptr;
}

std::vector<intptr_t> Relay::fds() const {
  std::vector<intptr_t> v;
  for (auto& s : slots_) v.push_back(s.sock->fd());
  return v;
}

void Relay::poll() {
  uint8_t buf[2048];
  for (auto& dst : slots_) {
    for (int i = 0; i < 256; i++) {
      net::Endpoint from;
      int n = dst.sock->recv(buf, sizeof buf, from);
      if (n <= 0) break;
      if (!dst.pid) continue;
      Slot* src = by_endpoint(from);
      if (!src || src == &dst) continue;  // only registered players may use the relay
      src->sock->send(dst.real, buf, (size_t)n);
      dst.forwarded++;
    }
  }
}

}  // namespace acr
