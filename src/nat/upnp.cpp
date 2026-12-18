#include "nat/upnp.h"
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include "core/log.h"
#include "net/socket.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#define CLOSESOCK closesocket
static bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSESOCK close
static bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS; }
#endif

namespace acr {
namespace {

using Clock = std::chrono::steady_clock;

int ms_left(Clock::time_point end) {
  auto d = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
  return d > 0 ? (int)d : 0;
}

bool wait_fd(intptr_t fd, bool for_write, int ms) {
  fd_set s;
  FD_ZERO(&s);
#ifdef _WIN32
  FD_SET((SOCKET)fd, &s);
  int nfds = 0;
#else
  FD_SET((int)fd, &s);
  int nfds = (int)fd + 1;
#endif
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  return select(nfds, for_write ? nullptr : &s, for_write ? &s : nullptr, nullptr, &tv) > 0;
}

void set_nonblocking(intptr_t fd) {
#ifdef _WIN32
  u_long m = 1;
  ioctlsocket((SOCKET)fd, FIONBIO, &m);
#else
  fcntl((int)fd, F_SETFL, fcntl((int)fd, F_GETFL, 0) | O_NONBLOCK);
#endif
}

sockaddr_in addr_of(uint32_t ip, uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(ip);
  return a;
}

std::string lower(std::string s) {
  for (auto& ch : s) ch = (char)std::tolower((unsigned char)ch);
  return s;
}

// Text between <tag> and </tag> (first match, from `from`), or "".
std::string xml_value(const std::string& x, const std::string& tag, size_t from = 0, size_t* at = nullptr) {
  size_t a = x.find("<" + tag + ">", from);
  if (a == std::string::npos) return "";
  a += tag.size() + 2;
  size_t b = x.find("</" + tag + ">", a);
  if (b == std::string::npos) return "";
  if (at) *at = b;
  std::string v = x.substr(a, b - a);
  size_t s = v.find_first_not_of(" \t\r\n"), e = v.find_last_not_of(" \t\r\n");
  return s == std::string::npos ? "" : v.substr(s, e - s + 1);
}

std::string dechunk(const std::string& body) {
  std::string out;
  size_t p = 0;
  while (p < body.size()) {
    size_t eol = body.find("\r\n", p);
    if (eol == std::string::npos) break;
    unsigned long n = std::strtoul(body.substr(p, eol - p).c_str(), nullptr, 16);
    if (n == 0) break;
    p = eol + 2;
    out.append(body, p, n);
    p += n + 2;
  }
  return out;
}

// One HTTP request ("Connection: close"). Returns the status code (-1 on failure) and the body.
int http(uint32_t ip, uint16_t port, const std::string& req, std::string& body, int timeout_ms) {
  body.clear();
  intptr_t fd = (intptr_t)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) return -1;
  auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
  set_nonblocking(fd);
  auto a = addr_of(ip, port);
  connect(fd, (sockaddr*)&a, sizeof a);
  int err = 1;
  socklen_t el = sizeof err;
  if (!wait_fd(fd, true, ms_left(end)) || getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&err, &el) != 0 || err) {
    CLOSESOCK(fd);
    return -1;
  }
  size_t off = 0;
  while (off < req.size()) {
    int n = (int)send(fd, req.data() + off, (int)(req.size() - off), 0);
    if (n > 0) { off += (size_t)n; continue; }
    if ((n < 0 && !would_block()) || !wait_fd(fd, true, ms_left(end))) { CLOSESOCK(fd); return -1; }
  }
  std::string resp;
  char buf[4096];
  while (ms_left(end) > 0 && resp.size() < (1u << 20)) {
    if (!wait_fd(fd, false, ms_left(end))) break;
    int n = (int)recv(fd, buf, sizeof buf, 0);
    if (n > 0) { resp.append(buf, (size_t)n); continue; }
    if (n < 0 && would_block()) continue;
    break;
  }
  CLOSESOCK(fd);
  if (resp.compare(0, 5, "HTTP/") != 0) return -1;
  int code = std::atoi(resp.c_str() + resp.find(' ') + 1);
  size_t he = resp.find("\r\n\r\n");
  if (he == std::string::npos) return code;
  body = resp.substr(he + 4);
  if (lower(resp.substr(0, he)).find("transfer-encoding: chunked") != std::string::npos) body = dechunk(body);
  return code;
}

struct Url {
  uint32_t ip = 0;
  uint16_t port = 80;
  std::string host, path = "/";
};

bool parse_url(const std::string& u, Url& out) {
  if (lower(u.substr(0, 7)) != "http://") return false;
  size_t hs = 7, ps = u.find('/', hs);
  std::string hp = u.substr(hs, ps == std::string::npos ? std::string::npos : ps - hs);
  out.path = ps == std::string::npos ? "/" : u.substr(ps);
  size_t colon = hp.find(':');
  out.host = hp.substr(0, colon);
  if (colon != std::string::npos) out.port = (uint16_t)std::atoi(hp.c_str() + colon + 1);
  out.ip = net::parse_ipv4(out.host);
  return out.ip != 0;
}

}  // namespace

std::vector<uint16_t> parse_port_list(const std::string& s) {
  std::vector<uint16_t> v;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, ',')) {
    long p = std::strtol(item.c_str(), nullptr, 10);
    if (p > 0 && p < 65536) v.push_back((uint16_t)p);
  }
  return v;
}

bool Upnp::discover(int timeout_ms) {
  intptr_t fd = (intptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return false;
  set_nonblocking(fd);
  // Send from the interface of the default route (not a VPN adapter such as Hamachi).
  uint32_t lan = net::local_ip_towards(0x08080808);
  if (lan) {
    in_addr ifa{};
    ifa.s_addr = htonl(lan);
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&ifa, sizeof ifa);
  }
  const char* sts[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                       "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                       "urn:schemas-upnp-org:service:WANIPConnection:1",
                       "urn:schemas-upnp-org:service:WANPPPConnection:1"};
  std::vector<sockaddr_in> dsts = {addr_of(0xeffffffa, 1900)};
  if (lan) dsts.push_back(addr_of((lan & 0xffffff00) | 1, 1900));  // routers usually answer unicast at .1 too
  for (const char* st : sts) {
    std::string m = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nST: ") + st +
                    "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n\r\n";
    for (auto& d : dsts) sendto(fd, m.data(), (int)m.size(), 0, (const sockaddr*)&d, sizeof d);
  }
  std::vector<std::string> locations;
  auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
  char buf[2048];
  while (ms_left(end) > 0) {
    if (!wait_fd(fd, false, ms_left(end))) break;
    sockaddr_in from{};
    socklen_t fl = sizeof from;
    int n = (int)recvfrom(fd, buf, sizeof buf - 1, 0, (sockaddr*)&from, &fl);
    if (n <= 0) continue;
    std::string r(buf, (size_t)n), lr = lower(r);
    size_t p = lr.find("\nlocation:");
    if (p == std::string::npos) continue;
    p += 10;
    size_t e = r.find("\r\n", p);
    std::string loc = r.substr(p, e == std::string::npos ? std::string::npos : e - p);
    loc = loc.substr(loc.find_first_not_of(" \t") == std::string::npos ? 0 : loc.find_first_not_of(" \t"));
    bool seen = false;
    for (auto& l : locations) seen |= l == loc;
    if (!seen) locations.push_back(loc);
    if (locations.size() >= 4) break;
  }
  CLOSESOCK(fd);

  for (auto& loc : locations) {
    Url u;
    if (!parse_url(loc, u)) continue;
    std::string desc;
    std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) +
                      "\r\nConnection: close\r\n\r\n";
    if (http(u.ip, u.port, req, desc, 3000) != 200) continue;
    std::string base = xml_value(desc, "URLBase");
    Url bu = u;
    if (!base.empty()) parse_url(base, bu);
    // Candidate WAN connection services, in document order.
    size_t p = 0;
    while (true) {
      size_t at = 0;
      std::string type = xml_value(desc, "serviceType", p, &at);
      if (type.empty()) break;
      p = at;
      if (type.find("WANIPConnection") == std::string::npos && type.find("WANPPPConnection") == std::string::npos) continue;
      size_t svc_end = desc.find("</service>", at);
      size_t cat = 0;
      std::string ctl = xml_value(desc, "controlURL", at, &cat);
      if (ctl.empty() || (svc_end != std::string::npos && cat > svc_end)) continue;
      Url cu = bu;
      if (lower(ctl.substr(0, 7)) == "http://") {
        if (!parse_url(ctl, cu)) continue;
      } else {
        cu.path = ctl[0] == '/' ? ctl : "/" + ctl;
      }
      host_ = cu.host;
      port_ = cu.port;
      control_path_ = cu.path;
      service_ = type;
      uint32_t me = net::local_ip_towards(cu.ip);
      internal_ip_ = me ? net::ipv4_str(me) : "";
      // A router can list an unused WANPPPConnection next to the real one: keep the first that
      // knows its public address.
      if (!external_ip().empty()) return !internal_ip_.empty();
    }
  }
  if (!service_.empty() && !internal_ip_.empty()) return true;  // found, but no public address yet
  host_.clear();
  return false;
}

bool Upnp::soap(const std::string& action, const std::string& args, std::string& body, int& code) {
  if (host_.empty()) return false;
  std::string env =
      "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
      "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action + " xmlns:u=\"" + service_ +
      "\">" + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
  std::string req = "POST " + control_path_ + " HTTP/1.1\r\nHost: " + host_ + ":" + std::to_string(port_) +
                    "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + service_ + "#" + action +
                    "\"\r\nContent-Length: " + std::to_string(env.size()) + "\r\nConnection: close\r\n\r\n" + env;
  code = http(net::parse_ipv4(host_), port_, req, body, 3000);
  return code == 200;
}

std::string Upnp::external_ip() {
  std::string body;
  int code = 0;
  if (!soap("GetExternalIPAddress", "", body, code)) return "";
  std::string ip = xml_value(body, "NewExternalIPAddress");
  return net::parse_ipv4(ip) ? ip : "";
}

bool Upnp::add(const char* proto, uint16_t port, uint32_t lease, const std::string& desc) {
  std::string p = std::to_string(port);
  std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + p + "</NewExternalPort><NewProtocol>" +
                     proto + "</NewProtocol><NewInternalPort>" + p + "</NewInternalPort><NewInternalClient>" +
                     internal_ip_ + "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>" + desc +
                     "</NewPortMappingDescription><NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
  std::string body;
  int code = 0;
  if (soap("AddPortMapping", args, body, code)) return true;
  std::string err = xml_value(body, "errorCode");
  if (err == "725" && lease) return add(proto, port, 0, desc);  // router only takes permanent mappings
  LOGW("[upnp] %s %u: router refused the mapping (HTTP %d, error %s %s)", proto, port, code,
       err.empty() ? "-" : err.c_str(), xml_value(body, "errorDescription").c_str());
  return false;
}

bool Upnp::remove(const char* proto, uint16_t port) {
  std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
                     "</NewExternalPort><NewProtocol>" + proto + "</NewProtocol>";
  std::string body;
  int code = 0;
  return soap("DeletePortMapping", args, body, code) && code == 200;
}

}  // namespace acr
