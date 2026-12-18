// Authentication server (protocol 10). Verified against captures of the PC client.
#include <random>
#include "core/log.h"
#include "crypto/kerberos.h"
#include "services/registry.h"

namespace acr {

static std::string secure_url(const ServerContext& ctx, uint32_t client_ip) {
  return "prudps:/address=" + ctx.cfg.address_for(client_ip) + ";port=" + std::to_string(ctx.cfg.secure_port) +
         ";CID=1;PID=" + std::to_string(Store::kSecureServerPid) + ";sid=1;stream=3;type=2";
}

// Ticket handed to the client: encrypted with the client's key, it carries a fresh session key
// and an "inner" ticket that the client passes on to the secure server. Like the original
// community server, our inner ticket is a plain reference (id, pid, target) into server memory.
static std::vector<uint8_t> make_ticket(ServerContext& ctx, uint32_t pid) {
  std::random_device rd;
  Ticket t;
  t.pid = pid;
  for (auto& b : t.session_key) b = (uint8_t)rd();
  uint32_t id = ctx.next_ticket_id++;
  ctx.tickets[id] = t;
  if (ctx.tickets.size() > 4096) ctx.tickets.erase(ctx.tickets.begin());

  rmc::Writer inner;
  inner.u32(id).u32(pid).u32(Store::kSecureServerPid);
  rmc::Writer plain;
  plain.bytes(t.session_key.data(), t.session_key.size()).u32(Store::kSecureServerPid).buffer(inner.data());
  auto key = crypto::derive_user_key(pid == Store::kTrackingPid ? crypto::kTrackingPassword : crypto::kDummyPassword, pid);
  return crypto::kerberos_encrypt(key.data(), key.size(), plain.data());
}

static void login_response(Call& c, uint32_t pid) {
  c.out.u32(rmc::kResultSuccess).u32(pid).buffer(make_ticket(c.ctx, pid)).string(secure_url(c.ctx, c.conn->endpoint.ip));
  c.out.u32(0).string("").string("");
}

void register_auth(Dispatcher& d) {
  // 10.1 Login(username) - used by the client only for the built-in "Tracking" account.
  d.add(10, 1, [](Call& c) {
    std::string name = c.in.string();
    if (name != "Tracking") {
      LOGW("auth: plain Login for '%s' refused (only Tracking uses it)", name.c_str());
      c.error = rmc::kErrInvalidUsername;
      return;
    }
    c.conn->pid = Store::kTrackingPid;
    c.conn->username = name;
    login_response(c, Store::kTrackingPid);
  });

  // 10.2 LoginEx(username, AnyDataHolder) - real login. PC sends UbiAuthenticationLoginCustomData
  // {username, "", password}.
  d.add(10, 2, [](Call& c) {
    std::string name = c.in.string();
    auto [cls, data] = c.in.any_data();
    if (cls != "UbiAuthenticationLoginCustomData") {
      LOGW("auth: LoginEx for '%s' with unsupported data class '%s'", name.c_str(), cls.c_str());
      c.error = rmc::kErrAccessDenied;
      return;
    }
    rmc::Reader r(data);
    std::string user = r.string();
    r.string();
    std::string password = r.string();
    if (!c.ctx.cfg.user_allowed(user)) {
      LOGW("auth: '%s' from %s is not in allowed_users; login refused", user.c_str(), c.conn->endpoint.str().c_str());
      c.error = rmc::kErrInvalidUsername;
      return;
    }
    auto pid = c.ctx.store.login(user, password);
    if (!pid) {
      LOGI("auth: wrong password for '%s'", user.c_str());
      c.error = rmc::kErrInvalidPassword;
      return;
    }
    c.conn->pid = *pid;
    c.conn->username = c.ctx.store.by_pid(*pid)->name;
    LOGI("auth: '%s' logged in as pid %u", c.conn->username.c_str(), *pid);
    login_response(c, *pid);
  });

  // 10.3 RequestTicket(source pid, target pid)
  d.add(10, 3, [](Call& c) {
    uint32_t src = c.in.u32();
    c.in.u32();
    if (src != c.conn->pid || src == 0) {
      c.error = rmc::kErrAccessDenied;
      return;
    }
    c.out.u32(rmc::kResultSuccess).buffer(make_ticket(c.ctx, src));
  });
}

}  // namespace acr
