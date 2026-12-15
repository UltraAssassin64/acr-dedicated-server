// Authentication server (protocol 10). Verified against captures of the PC client.
#include <random>
#include "core/log.h"
#include "crypto/kerberos.h"
#include "services/registry.h"

namespace acr {

static std::string secure_url(const ServerContext& ctx) {
  return "prudps:/address=" + ctx.cfg.public_ip + ";port=" + std::to_string(ctx.cfg.secure_port) +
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
  const char* pw = pid == Store::kTrackingPid ? crypto::kTrackingPassword : crypto::kDummyPassword;
  if (const Account* a = ctx.store.by_pid(pid); a && !a->name.empty() &&
      a->name.find_first_not_of("-0123456789") == std::string::npos)
    pw = "LSP PASSWORD";  // Xbox 360 client (JobLSPLogin) derives its key from this
  auto key = crypto::derive_user_key(pw, pid);
  return crypto::kerberos_encrypt(key.data(), key.size(), plain.data());
}

static void login_response(Call& c, uint32_t pid) {
  c.out.u32(rmc::kResultSuccess).u32(pid).buffer(make_ticket(c.ctx, pid)).string(secure_url(c.ctx));
  c.out.u32(0).string("").string("");
}

void register_auth(Dispatcher& d) {
  // 10.1 Login(username) - used by the client only for the built-in "Tracking" account.
  d.add(10, 1, [](Call& c) {
    std::string name = c.in.string();
    // Xbox 360: the client logs in with its XUID as a signed decimal (JobLSPLogin, LSP off).
    // Experimental: one account per XUID, no password (the console identity is the credential).
    bool xuid = !name.empty() && name.size() <= 20 &&
                name.find_first_not_of("-0123456789") == std::string::npos;
    if (xuid) {
      auto pid = c.ctx.store.login(name, "x360");
      if (!pid) { c.error = rmc::kErrInvalidUsername; return; }
      LOGI("auth: Xbox 360 login for XUID %s -> pid %u", name.c_str(), *pid);
      c.conn->pid = *pid;
      c.conn->username = name;
      login_response(c, *pid);
      return;
    }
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
