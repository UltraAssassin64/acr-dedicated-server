#include "prudp/connection.h"
#include <cstdio>

namespace acr::prudp {
std::string Connection::id() const {
  char b[64];
  snprintf(b, sizeof b, "%s/v%02x", endpoint.str().c_str(), client_vport);
  return b;
}
}  // namespace acr::prudp
