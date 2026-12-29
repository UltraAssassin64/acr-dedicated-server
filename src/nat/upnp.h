#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace acr {

// Minimal UPnP IGD client: opens the server's ports on the home router while it runs, so players
// outside the network can reach it without a manual port forward. Blocking calls with short
// timeouts; only used at startup, for lease renewals and at shutdown.
class Upnp {
 public:
  // Finds the router on the local network (SSDP). False if none answered within timeout_ms.
  bool discover(int timeout_ms = 3000);
  // The router's public address, or "" if it did not say.
  std::string external_ip();
  // Maps external port -> the same port on this PC for `lease` seconds (0 = until removed).
  bool add(const char* proto, uint16_t port, uint32_t lease, const std::string& desc);
  bool remove(const char* proto, uint16_t port);  // true if the router had it and removed it
  const std::string& router() const { return host_; }
  const std::string& internal_ip() const { return internal_ip_; }

 private:
  bool soap(const std::string& action, const std::string& args, std::string& body, int& code);
  std::string host_;
  uint16_t port_ = 0;
  std::string control_path_, service_, internal_ip_;
};

// Splits "7959, 9100" into ports (invalid entries skipped).
std::vector<uint16_t> parse_port_list(const std::string& s);

}  // namespace acr
