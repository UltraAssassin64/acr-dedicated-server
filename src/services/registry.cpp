#include "services/registry.h"
#include "core/log.h"
#include "nat/relay.h"
#include "services/game_session.h"

namespace acr {

ServerContext::ServerContext() : sessions(std::make_unique<GameSessions>()) {}
ServerContext::~ServerContext() = default;

std::string ServerContext::relay_url(uint32_t pid, uint32_t viewer_ip) const {
  uint16_t port = relay ? relay->port_of(pid) : 0;
  if (!port) return "";
  return "prudp:/address=" + cfg.address_for(viewer_ip) + ";port=" + std::to_string(port) + ";sid=15;type=3;PID=" +
         std::to_string(pid) + ";RVCID=" + std::to_string(pid);
}

uint32_t ServerContext::ip_of(uint32_t pid) const {
  auto it = online.find(pid);
  return it != online.end() && it->second ? it->second->endpoint.ip : 0;
}

void ServerContext::push(uint32_t pid, uint16_t proto, uint32_t method, const std::vector<uint8_t>& params) {
  auto it = online.find(pid);
  if (it == online.end() || !secure) return;
  auto& c = it->second;
  secure->send_message(c, rmc::build_request(proto, c->call_id_out++, method, params));
}

void ServerContext::notify(uint32_t to_pid, uint32_t source_pid, uint32_t type, uint32_t p1, uint32_t p2,
                           const std::string& s, uint32_t p3) {
  rmc::Writer w;
  w.u32(source_pid).u32(type).u32(p1).u32(p2).string(s).u32(p3);
  push(to_pid, 14, 1, w.take());
}

std::vector<uint8_t> Dispatcher::dispatch(const prudp::ConnectionPtr& c, ServerContext& ctx, const rmc::Message& m,
                                          const char* server_name) {
  if (!m.is_request) return {};  // responses to our pushes; nothing to do
  auto it = methods_.find({m.proto, m.method});
  if (it == methods_.end()) {
    LOGW("[%s] unhandled RMC %u.%u from pid %u (%zu bytes): %s", server_name, m.proto, m.method, c->pid,
         m.body.size(), hex(m.body, 64).c_str());
    return rmc::build_error(m.proto, m.call_id, rmc::kErrNotImplemented);
  }
  Call call{c, ctx, rmc::Reader(m.body), {}, 0};
  try {
    it->second(call);
  } catch (const rmc::ParseError& e) {
    LOGW("[%s] bad params for %u.%u: %s", server_name, m.proto, m.method, e.what());
    return rmc::build_error(m.proto, m.call_id, rmc::kErrNotImplemented);
  }
  LOGD("[%s] %u.%u pid=%u -> %s", server_name, m.proto, m.method, c->pid, call.error ? "error" : "ok");
  if (call.error) return rmc::build_error(m.proto, m.call_id, call.error);
  auto ov = ctx.overrides.find({m.proto, m.method});
  if (ov != ctx.overrides.end()) {
    LOGI("[%s] %u.%u reply replaced by override file (%zu bytes)", server_name, m.proto, m.method, ov->second.size());
    return rmc::build_response(m.proto, m.call_id, m.method, ov->second);
  }
  return rmc::build_response(m.proto, m.call_id, m.method, call.out.data());
}

RmcHandler::RmcHandler(ServerContext& ctx, bool secure) : ctx_(ctx), secure_(secure) {
  if (secure_) {
    register_secure(disp_);
    register_game_services(disp_);
    register_game_session(disp_);
    register_bots_service(disp_);
  } else {
    register_auth(disp_);
  }
}

std::optional<std::vector<uint8_t>> RmcHandler::on_connect(prudp::Connection& c, const std::vector<uint8_t>& payload) {
  if (!secure_) return std::vector<uint8_t>{};
  return secure_connect(ctx_, c, payload);
}

void RmcHandler::on_message(const prudp::ConnectionPtr& c, const std::vector<uint8_t>& msg) {
  auto m = rmc::parse(msg);
  if (!m) {
    LOGW("[%s] unparseable RMC from %s: %s", server_->name().c_str(), c->id().c_str(), hex(msg, 32).c_str());
    return;
  }
  auto resp = disp_.dispatch(c, ctx_, *m, server_->name().c_str());
  if (!resp.empty()) server_->send_message(c, resp);
}

void RmcHandler::on_disconnect(const prudp::ConnectionPtr& c) {
  if (!secure_ || c->pid == 0) return;
  auto it = ctx_.online.find(c->pid);
  if (it != ctx_.online.end() && it->second == c) {
    ctx_.online.erase(it);
    if (ctx_.relay) ctx_.relay->detach(c->pid);
    LOGI("pid %u (%s) went offline", c->pid, c->username.c_str());
    session_player_left(ctx_, c->pid);
    presence_changed(ctx_, c->pid, false);
  }
}

}  // namespace acr
