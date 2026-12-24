// Secure server connection setup and SecureConnection protocol (11).
#include "core/log.h"
#include "crypto/kerberos.h"
#include "nat/relay.h"
#include "services/registry.h"

namespace acr {

std::optional<std::vector<uint8_t>> secure_connect(ServerContext& ctx, prudp::Connection& c,
                                                   const std::vector<uint8_t>& payload) {
  try {
    rmc::Reader r(payload);
    auto inner = r.buffer();
    auto check = r.buffer();
    rmc::Reader ir(inner);
    uint32_t ticket_id = ir.u32();
    uint32_t pid = ir.u32();
    auto it = ctx.tickets.find(ticket_id);
    if (it == ctx.tickets.end() || it->second.pid != pid) {
      LOGW("secure: unknown ticket %u for pid %u", ticket_id, pid);
      return std::nullopt;
    }
    auto& key = it->second.session_key;
    auto plain = crypto::kerberos_decrypt(key.data(), key.size(), check);
    if (!plain || plain->size() < 12) {
      LOGW("secure: bad connection check from pid %u", pid);
      return std::nullopt;
    }
    rmc::Reader pr(*plain);
    uint32_t check_pid = pr.u32();
    pr.u32();  // connection id
    uint32_t value = pr.u32();
    if (check_pid != pid) return std::nullopt;

    c.pid = pid;
    c.session_key = key;
    if (auto* a = ctx.store.by_pid(pid)) c.username = a->name;
    else if (pid == Store::kTrackingPid) c.username = "Tracking";

    rmc::Writer resp, v;
    v.u32(value + 1);
    resp.buffer(v.data());
    return resp.take();
  } catch (const rmc::ParseError&) {
    LOGW("secure: malformed CONNECT payload (%zu bytes)", payload.size());
    return std::nullopt;
  }
}

static std::string public_url(const Call& c) {
  // The client's RDV socket (UDP 7959 locally) is also its peer-to-peer socket, so the address
  // we see is exactly what other players must use. type=3 marks a public (NAT-mapped) address.
  // A player on the server's own network is reached from outside through the router's public
  // address and the forwarded port (upnp_extra_udp or a manual forward).
  const std::string addr = c.ctx.cfg.behind_same_router(c.conn->endpoint.ip) ? c.ctx.cfg.public_ip
                                                                             : net::ipv4_str(c.conn->endpoint.ip);
  return "prudp:/address=" + addr + ";port=" + std::to_string(c.conn->endpoint.port) +
         ";sid=15;type=3;PID=" + std::to_string(c.conn->pid) + ";RVCID=" + std::to_string(c.conn->pid);
}

static void mark_online(Call& c) {
  if (c.conn->pid == Store::kTrackingPid || c.conn->pid == 0) return;
  auto& slot = c.ctx.online[c.conn->pid];
  bool was_online = slot != nullptr;
  slot = c.conn;
  if (c.ctx.relay) c.ctx.relay->attach(c.conn->pid, c.conn->endpoint);
  if (!was_online) {
    LOGI("pid %u (%s) is online from %s", c.conn->pid, c.conn->username.c_str(), c.conn->endpoint.str().c_str());
    presence_changed(c.ctx, c.conn->pid, true);
  }
}

void register_secure(Dispatcher& d) {
  // 11.1 Register(list<url>) - the client re-registers its URLs (incl. relay URL); no reply data.
  d.add(11, 1, [](Call& c) {
    c.conn->station_urls = c.in.string_list();
  });
  // 11.4 RegisterEx(list<url>, AnyDataHolder login data) -> result, pid?, public url
  d.add(11, 4, [](Call& c) {
    auto urls = c.in.string_list();
    std::string url = public_url(c);
    urls.push_back(url);
    c.conn->station_urls = urls;
    c.out.u32(rmc::kResultSuccess).u32(c.conn->pid).string(url);
    mark_online(c);
  });
}

}  // namespace acr
