#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace acr::net {

struct Endpoint {
  uint32_t ip = 0;     // IPv4, host byte order
  uint16_t port = 0;   // host byte order
  std::string str() const;
  bool operator<(const Endpoint& o) const { return ip != o.ip ? ip < o.ip : port < o.port; }
  bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
};
uint32_t parse_ipv4(const std::string& s);
std::string ipv4_str(uint32_t ip);

bool net_init();

// Loopback, private (RFC 1918) and link-local addresses: a player on the server's own network.
bool is_lan_ipv4(uint32_t ip);
// The local address this machine would use to reach `dst` (0 if unknown). Sends nothing.
uint32_t local_ip_towards(uint32_t dst);

// Non-blocking UDP socket.
class UdpSocket {
 public:
  UdpSocket() = default;
  ~UdpSocket();
  UdpSocket(const UdpSocket&) = delete;
  UdpSocket& operator=(const UdpSocket&) = delete;
  bool bind(const std::string& ip, uint16_t port);
  // Returns bytes received, 0 if nothing pending, -1 on error.
  int recv(uint8_t* buf, size_t cap, Endpoint& from);
  bool send(const Endpoint& to, const uint8_t* data, size_t len);
  intptr_t fd() const { return fd_; }
  uint16_t port() const { return port_; }
 private:
  intptr_t fd_ = -1;
  uint16_t port_ = 0;
};

// Minimal non-blocking TCP listener + connections (for the HTTP config service).
class TcpListener {
 public:
  ~TcpListener();
  bool listen(const std::string& ip, uint16_t port);
  intptr_t accept(Endpoint& from);  // -1 if none
  intptr_t fd() const { return fd_; }
 private:
  intptr_t fd_ = -1;
};
int tcp_recv(intptr_t fd, uint8_t* buf, size_t cap);  // >0 bytes, 0 closed, -1 would block, -2 error
bool tcp_send_all(intptr_t fd, const uint8_t* data, size_t len);
int tcp_send_some(intptr_t fd, const uint8_t* data, size_t len);  // >=0 bytes sent (0 = would block), -2 error
void close_fd(intptr_t fd);

// Wait until any fd is readable or timeout (ms) passes.
void wait_readable(const std::vector<intptr_t>& fds, int timeout_ms);

}  // namespace acr::net
