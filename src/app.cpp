#include "app.h"
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include "core/log.h"
#include "http/online_config.h"
#include "nat/nat_check.h"
#include "nat/relay.h"
#include "nat/upnp.h"
#include <chrono>
#include <mutex>
#include <thread>
#include "net/socket.h"
#include "prudp/server.h"
#include "services/registry.h"

namespace acr {

struct App::Impl {
  ServerContext ctx;
  RmcHandler auth_handler{ctx, false};
  RmcHandler secure_handler{ctx, true};
  std::unique_ptr<prudp::Server> auth, secure;
  std::unique_ptr<OnlineConfigServer> http;
  std::unique_ptr<NatCheckServer> nat;
  Relay relay;
  // Router port mappings (upnp = true). A router can take ~0.5 s per mapping, so mapping and
  // renewing run on their own thread and never stall the server; removed at shutdown.
  Upnp upnp;
  bool upnp_found = false;
  std::mutex upnp_mu;  // guards mapped
  std::vector<std::pair<const char*, uint16_t>> mapped;
  std::thread upnp_thread;
  std::atomic<bool> upnp_busy{false};
  std::chrono::steady_clock::time_point renew_at;
  static constexpr uint32_t kLease = 4 * 3600;

  void map_ports(bool log);
  void map_async(bool log) {
    if (upnp_busy.exchange(true)) return;
    if (upnp_thread.joinable()) upnp_thread.join();
    renew_at = std::chrono::steady_clock::now() + std::chrono::seconds(kLease / 2);
    upnp_thread = std::thread([this, log] {
      map_ports(log);
      upnp_busy = false;
    });
  }
  ~Impl() {
    if (upnp_thread.joinable()) upnp_thread.join();
    std::lock_guard<std::mutex> lk(upnp_mu);
    for (auto& m : mapped) upnp.remove(m.first, m.second);
    if (!mapped.empty()) LOGI("[upnp] removed %zu port mappings from the router", mapped.size());
  }
};

// Ports the server needs from outside, most important first (a router may cap the number).
static std::vector<std::pair<const char*, uint16_t>> wanted_ports(const Config& c) {
  std::vector<std::pair<const char*, uint16_t>> v;
  if (c.http_port) v.push_back({"TCP", c.http_port});
  for (uint16_t p : {c.auth_port, c.secure_port, c.nat_port1, c.nat_port2}) v.push_back({"UDP", p});
  for (uint16_t p : parse_port_list(c.upnp_extra_udp)) v.push_back({"UDP", p});
  for (uint16_t i = 0; i < c.relay_slots; i++) v.push_back({"UDP", (uint16_t)(c.relay_port_base + i)});
  return v;
}

int App::clear_router_ports(const Config& cfg) {
  Upnp u;
  if (!u.discover()) return -1;
  int n = 0;
  for (auto& w : wanted_ports(cfg)) n += u.remove(w.first, w.second) ? 1 : 0;
  LOGI("[upnp] router %s: removed %d of %zu port mappings", u.router().c_str(), n, wanted_ports(cfg).size());
  return n;
}

void App::Impl::map_ports(bool log) {
  std::vector<std::pair<const char*, uint16_t>> ok;
  for (auto& w : wanted_ports(ctx.cfg))
    if (upnp.add(w.first, w.second, kLease, "acr-dedicated")) ok.push_back(w);
  if (log) LOGI("[upnp] router %s: %zu port mappings to this PC (%s)", upnp.router().c_str(), ok.size(), upnp.internal_ip().c_str());
  std::lock_guard<std::mutex> lk(upnp_mu);
  mapped = ok;
}

App::App(const Config& cfg) : d_(std::make_unique<Impl>()) {
  d_->ctx.cfg = cfg;
  const Config& c = d_->ctx.cfg;
  d_->auth = std::make_unique<prudp::Server>("auth", c.access_key, false, &d_->auth_handler);
  d_->secure = std::make_unique<prudp::Server>("secure", c.access_key, true, &d_->secure_handler);
  d_->auth_handler.set_server(d_->auth.get());
  d_->secure_handler.set_server(d_->secure.get());
  d_->ctx.secure = d_->secure.get();
  d_->http = std::make_unique<OnlineConfigServer>(c);
  d_->nat = std::make_unique<NatCheckServer>(c);
  d_->auth->set_packet_logging(c.verbose);
  d_->secure->set_packet_logging(c.verbose);
}

App::~App() = default;

static void load_overrides(ServerContext& ctx) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path dir = fs::path(ctx.cfg.data_dir) / "override";
  if (!fs::is_directory(dir, ec)) return;
  for (auto& e : fs::directory_iterator(dir, ec)) {
    unsigned proto = 0, method = 0;
    std::string name = e.path().filename().string();
    if (std::sscanf(name.c_str(), "%u.%u.hex", &proto, &method) != 2) continue;
    std::ifstream f(e.path());
    std::string text((std::istreambuf_iterator<char>(f)), {}), digits;
    for (char ch : text)
      if (std::isxdigit((unsigned char)ch)) digits += ch;
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i + 1 < digits.size(); i += 2) bytes.push_back((uint8_t)std::stoul(digits.substr(i, 2), nullptr, 16));
    ctx.overrides[{proto, method}] = bytes;
    LOGW("override active: %u.%u replies with %zu bytes from %s", proto, method, bytes.size(), name.c_str());
  }
}

bool App::start() {
  if (!net::net_init()) return false;
  auto& ctx = d_->ctx;
  const Config& c = ctx.cfg;
  LOGI("acr-dedicated %s", ACR_VERSION);
  if (!ctx.store.open(c.data_dir, c.start_credits)) return false;
  ctx.store.load_bots(c.bots_file.empty() ? c.data_dir + "/bots.txt" : c.bots_file);
  std::ifstream gs(c.gamesettings_path, std::ios::binary);
  if (gs) {
    ctx.gamesettings.assign(std::istreambuf_iterator<char>(gs), {});
    LOGI("game settings: %s (%zu bytes)", c.gamesettings_path.c_str(), ctx.gamesettings.size());
  } else {
    LOGW("game settings file %s missing: matches will not load. See README (Game settings).", c.gamesettings_path.c_str());
  }
  load_overrides(ctx);
  bool ok = d_->auth->start(c.bind_ip, c.auth_port) && d_->secure->start(c.bind_ip, c.secure_port) &&
            d_->nat->start();
  if (!ok) return false;
  if (c.http_port && !d_->http->start()) return false;
  if (c.relay_slots) {
    if (!d_->relay.start(c.bind_ip, c.relay_port_base, c.relay_slots)) return false;
    ctx.relay = &d_->relay;
  }
  if (c.upnp) {
    if (d_->upnp.discover()) {
      d_->upnp_found = true;
      std::string ext = d_->upnp.external_ip();
      if (ctx.cfg.public_ip == "auto" && !ext.empty()) ctx.cfg.public_ip = ext;
      if (!ext.empty() && net::is_lan_ipv4(net::parse_ipv4(ext)))
        LOGW("[upnp] the router's own public address is %s, a private one: your provider shares one address between "
             "customers (CGNAT), so players outside cannot reach this server. Use a VPN such as Hamachi instead.",
             ext.c_str());
    } else {
      LOGW("[upnp] no router answered (UPnP off on the router?). Forward the ports below by hand.");
    }
  }
  if (ctx.cfg.public_ip == "auto") {
    uint32_t lan = net::local_ip_towards(0x08080808);  // sends nothing: only asks which interface is used
    ctx.cfg.public_ip = lan ? net::ipv4_str(lan) : "127.0.0.1";
    LOGW("public_ip = auto, but the router did not give its public address; using %s (this network only)",
         ctx.cfg.public_ip.c_str());
  }
  LOGI("public address handed to clients: %s", c.public_ip.c_str());
  if (ctx.cfg.behind_same_router(net::local_ip_towards(0x08080808)) || ctx.cfg.upnp) {
    LOGI("internet play: players outside your network use %s; players on it get this PC's own address", c.public_ip.c_str());
    if (d_->upnp_found) {
      LOGI("[upnp] asking the router %s to open the ports (in the background)", d_->upnp.router().c_str());
      d_->map_async(true);
    } else {
      std::string list;
      for (auto& w : wanted_ports(c)) {
        if (w.second >= c.relay_port_base && w.second < c.relay_port_base + c.relay_slots && w.second != c.relay_port_base) continue;
        if (!list.empty()) list += ", ";
        list += std::string(w.first) + " " + std::to_string(w.second);
        if (c.relay_slots > 1 && w.second == c.relay_port_base)
          list += "-" + std::to_string(c.relay_port_base + c.relay_slots - 1);
      }
      LOGI("internet play: forward these ports on your router to this PC: %s", list.c_str());
    }
    if (c.allowed_users.empty())
      LOGW("allowed_users is empty: anyone who finds this server can create an account. Set allowed_users = name1,name2");
    else
      LOGI("only these users may log in: %s", c.allowed_users.c_str());
  }
  return true;
}

void App::poll(int timeout_ms) {
  std::vector<intptr_t> fds = {d_->auth->fd(), d_->secure->fd(), d_->nat->fd1(), d_->nat->fd2()};
  if (d_->http->fd() >= 0) fds.push_back(d_->http->fd());
  for (auto f : d_->relay.fds()) fds.push_back(f);
  net::wait_readable(fds, timeout_ms);
  d_->auth->poll();
  d_->secure->poll();
  d_->nat->poll();
  d_->relay.poll();
  if (d_->http->fd() >= 0) d_->http->poll();
  if (d_->upnp_found && std::chrono::steady_clock::now() >= d_->renew_at) d_->map_async(false);
}

void App::run(const std::atomic<bool>& stop) {
  while (!stop) poll(20);
}

}  // namespace acr
