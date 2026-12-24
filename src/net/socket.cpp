#include "net/socket.h"
#include <cstring>
#include <cstdio>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#define CLOSESOCK closesocket
static bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void set_nonblock(intptr_t fd) { u_long m = 1; ioctlsocket((SOCKET)fd, FIONBIO, &m); }
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
static bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK; }
static void set_nonblock(intptr_t fd) { fcntl((int)fd, F_SETFL, fcntl((int)fd, F_GETFL, 0) | O_NONBLOCK); }
#endif

namespace acr::net {

std::string ipv4_str(uint32_t ip) {
  char b[32];
  snprintf(b, sizeof b, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
  return b;
}
std::string Endpoint::str() const { return ipv4_str(ip) + ":" + std::to_string(port); }
uint32_t parse_ipv4(const std::string& s) {
  unsigned a, b, c, d;
  if (sscanf(s.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
  return (a << 24) | (b << 16) | (c << 8) | d;
}

bool net_init() {
#ifdef _WIN32
  WSADATA w;
  return WSAStartup(MAKEWORD(2, 2), &w) == 0;
#else
  return true;
#endif
}

static sockaddr_in make_addr(uint32_t ip, uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(ip);
  return a;
}

bool is_lan_ipv4(uint32_t ip) {
  uint32_t a = ip >> 24, b = (ip >> 16) & 255;
  return a == 127 || a == 10 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

uint32_t local_ip_towards(uint32_t dst) {
  intptr_t fd = (intptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return 0;
  auto a = make_addr(dst, 9);
  uint32_t ip = 0;
  if (connect(fd, (sockaddr*)&a, sizeof a) == 0) {  // UDP connect only picks a route; no packet is sent
    sockaddr_in got{};
    socklen_t gl = sizeof got;
    if (getsockname(fd, (sockaddr*)&got, &gl) == 0) ip = ntohl(got.sin_addr.s_addr);
  }
  CLOSESOCK(fd);
  return ip;
}

UdpSocket::~UdpSocket() { if (fd_ != -1) CLOSESOCK(fd_); }

bool UdpSocket::bind(const std::string& ip, uint16_t port) {
  fd_ = (intptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd_ < 0) return false;
  int one = 1;
  // Not for a port the system picks: it could then pick one that is in use, and only one of the two sockets
  // would get what arrives there (a bot whose host "stopped acknowledging").
  if (port) setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
  auto a = make_addr(parse_ipv4(ip), port);
  if (::bind(fd_, (sockaddr*)&a, sizeof a) != 0) return false;
  set_nonblock(fd_);
  sockaddr_in got{};
  socklen_t gl = sizeof got;
  getsockname(fd_, (sockaddr*)&got, &gl);
  port_ = ntohs(got.sin_port);
  return true;
}

int UdpSocket::recv(uint8_t* buf, size_t cap, Endpoint& from) {
  sockaddr_in a{};
  socklen_t al = sizeof a;
  int n = (int)recvfrom(fd_, (char*)buf, (int)cap, 0, (sockaddr*)&a, &al);
  if (n < 0) return would_block() ? 0 : -1;
  from.ip = ntohl(a.sin_addr.s_addr);
  from.port = ntohs(a.sin_port);
  return n;
}

bool UdpSocket::send(const Endpoint& to, const uint8_t* data, size_t len) {
  auto a = make_addr(to.ip, to.port);
  return sendto(fd_, (const char*)data, (int)len, 0, (sockaddr*)&a, sizeof a) == (int)len;
}

TcpListener::~TcpListener() { if (fd_ != -1) CLOSESOCK(fd_); }

bool TcpListener::listen(const std::string& ip, uint16_t port) {
  fd_ = (intptr_t)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd_ < 0) return false;
  int one = 1;
  setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
  auto a = make_addr(parse_ipv4(ip), port);
  if (::bind(fd_, (sockaddr*)&a, sizeof a) != 0) return false;
  if (::listen(fd_, 16) != 0) return false;
  set_nonblock(fd_);
  return true;
}

intptr_t TcpListener::accept(Endpoint& from) {
  sockaddr_in a{};
  socklen_t al = sizeof a;
  intptr_t c = (intptr_t)::accept(fd_, (sockaddr*)&a, &al);
  if (c < 0) return -1;
  set_nonblock(c);
  from.ip = ntohl(a.sin_addr.s_addr);
  from.port = ntohs(a.sin_port);
  return c;
}

int tcp_recv(intptr_t fd, uint8_t* buf, size_t cap) {
  int n = (int)::recv(fd, (char*)buf, (int)cap, 0);
  if (n > 0) return n;
  if (n == 0) return 0;
  return would_block() ? -1 : -2;
}

bool tcp_send_all(intptr_t fd, const uint8_t* data, size_t len) {
  size_t off = 0;
  int spins = 0;
  while (off < len) {
    int n = (int)::send(fd, (const char*)data + off, (int)(len - off), 0);
    if (n > 0) { off += (size_t)n; continue; }
    if (n < 0 && would_block() && spins++ < 1000) { wait_readable({}, 1); continue; }
    return false;
  }
  return true;
}

int tcp_send_some(intptr_t fd, const uint8_t* data, size_t len) {
  if (len == 0) return 0;
  int chunk = len > 65536 ? 65536 : (int)len;
#ifdef MSG_NOSIGNAL
  int n = (int)::send(fd, (const char*)data, chunk, MSG_NOSIGNAL);  // a closed peer must not kill the server
#else
  int n = (int)::send(fd, (const char*)data, chunk, 0);
#endif
  if (n >= 0) return n;
  return would_block() ? 0 : -2;
}

void close_fd(intptr_t fd) { if (fd >= 0) CLOSESOCK(fd); }

void wait_readable(const std::vector<intptr_t>& fds, int timeout_ms) {
#ifdef _WIN32
  fd_set rs;
  FD_ZERO(&rs);
  for (auto f : fds) FD_SET((SOCKET)f, &rs);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  if (fds.empty()) { Sleep(timeout_ms); return; }
  select(0, &rs, nullptr, nullptr, &tv);
#else
  std::vector<pollfd> p;
  for (auto f : fds) p.push_back({(int)f, POLLIN, 0});
  poll(p.data(), p.size(), timeout_ms);
#endif
}

}  // namespace acr::net
