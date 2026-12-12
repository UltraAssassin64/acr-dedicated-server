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
};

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
  LOGI("public address handed to clients: %s", c.public_ip.c_str());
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
}

void App::run(const std::atomic<bool>& stop) {
  while (!stop) poll(20);
}

}  // namespace acr
