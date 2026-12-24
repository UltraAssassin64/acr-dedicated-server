#include "http/online_config.h"
#include "core/log.h"
#include "crypto/sha256.h"
#include "dist/client_manifest.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace acr {

namespace fs = std::filesystem;

static const char* kClientPrefix = "/acr/client/";
static const uint64_t kMaxClientFile = 16u << 20;  // bigger files belong on a static web host

bool OnlineConfigServer::start() {
  load_client_files();
  if (!listener_.listen(cfg_.bind_ip, cfg_.http_port)) {
    LOGE("[http] cannot listen on TCP %s:%u", cfg_.bind_ip.c_str(), cfg_.http_port);
    return false;
  }
  LOGI("[http] online config service on TCP %s:%u", cfg_.bind_ip.c_str(), cfg_.http_port);
  return true;
}

bool OnlineConfigServer::load_client_files() {
  client_files_.clear();
  manifest_.clear();
  if (cfg_.client_files_dir.empty()) return false;
  std::error_code ec;
  fs::path root(cfg_.client_files_dir);
  if (!fs::is_directory(root, ec)) {
    LOGW("[http] client_files_dir %s is not a directory; client files not published", cfg_.client_files_dir.c_str());
    return false;
  }
  dist::Manifest m;
  m.name = cfg_.client_server_name;
  m.server_host = cfg_.client_server_host.empty() ? cfg_.public_ip : cfg_.client_server_host;
  std::stringstream hashes(cfg_.client_acrmp_sha256);
  std::string h;
  while (std::getline(hashes, h, ',')) {
    size_t a = h.find_first_not_of(" \t"), b = h.find_last_not_of(" \t");
    if (a != std::string::npos) m.acrmp_sha256.push_back(h.substr(a, b - a + 1));
  }
  for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    std::string rel = fs::relative(it->path(), root, ec).generic_string();
    if (!dist::is_safe_relative_path(rel)) { LOGW("[http] skipping client file with unsafe name: %s", rel.c_str()); continue; }
    if (dist::is_protected_game_path(rel)) {
      LOGW("[http] not publishing %s: game files go in client_manifest_extra as game_file lines", rel.c_str());
      continue;
    }
    uint64_t size = it->file_size(ec);
    if (size > kMaxClientFile) { LOGW("[http] %s is too big to serve here; host it elsewhere", rel.c_str()); continue; }
    std::ifstream f(it->path(), std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    dist::ManifestFile mf;
    mf.path = rel;
    mf.size = data.size();
    mf.sha256 = crypto::sha256_hex(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    m.files.push_back(mf);
    client_files_[rel] = std::move(data);
  }
  manifest_ = m.serialize();
  if (!cfg_.client_manifest_extra.empty()) {
    std::ifstream f(cfg_.client_manifest_extra);
    std::string extra((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!f) LOGW("[http] client_manifest_extra %s not readable", cfg_.client_manifest_extra.c_str());
    manifest_ += extra;
  }
  std::string err;
  dist::Manifest check;
  if (!check.parse(manifest_, err)) {
    LOGE("[http] client manifest is invalid (%s); client files not published", err.c_str());
    manifest_.clear();
    client_files_.clear();
    return false;
  }
  LOGI("[http] publishing %zu client file(s) at %s", client_files_.size(), kClientPrefix);
  return true;
}

std::string OnlineConfigServer::config_json(uint32_t client_ip) const {
  const std::string ip = cfg_.address_for(client_ip);
  std::string auth = std::to_string(cfg_.auth_port);
  auto entry = [](const std::string& name, const std::string& value) {
    return "{\"Name\":\"" + name + "\",\"Values\":[\"" + value + "\"]}";
  };
  std::string j = "[";
  j += entry("SandboxUrl", "prudp:/address=" + ip + ";port=" + auth) + ",";
  j += entry("SandboxUrlWS", ip + ":" + auth) + ",";
  j += entry("NatServer1", ip + " " + std::to_string(cfg_.nat_port1)) + ",";
  j += entry("NatServer2", ip + " " + std::to_string(cfg_.nat_port2)) + ",";
  j += entry("uplay_DownloadServiceUrl", ip + "/UplayServices/UplayFacade/DownloadServicesRESTXML.svc/REST/XML/?url=") + ",";
  j += entry("uplay_DynContentBaseUrl", ip + "/u/Uplay/") + ",";
  j += entry("uplay_DynContentSecureBaseUrl", ip + "/") + ",";
  j += entry("uplay_LinkappBaseUrl", ip + "/u/Uplay/Packages/linkapp/1.1/") + ",";
  j += entry("uplay_PackageBaseUrl", ip + "/u/Uplay/Packages/1.0.1/") + ",";
  j += entry("uplay_WebServiceBaseUrl", ip + "/UplayServices/UplayFacade/ProfileServicesFacadeRESTXML.svc/REST/");
  j += "]";
  return j;
}

OnlineConfigServer::Response OnlineConfigServer::handle(const std::string& full, uint32_t client_ip) const {
  Response r;
  std::string path = full.substr(0, full.find_first_of("?#"));
  if (full.find("GetOnlineConfig") != std::string::npos) {
    r.code = 200;
    r.type = "application/json; charset=utf-8";
    r.body = config_json(client_ip);
  } else if (!manifest_.empty() && path.rfind(kClientPrefix, 0) == 0) {
    std::string rel = path.substr(std::string(kClientPrefix).size());
    if (rel == "manifest.txt") {
      r.code = 200;
      r.type = "text/plain; charset=utf-8";
      r.body = manifest_;
    } else if (dist::is_safe_relative_path(rel)) {
      auto it = client_files_.find(rel);
      if (it != client_files_.end()) {
        r.code = 200;
        r.type = "application/octet-stream";
        r.body = it->second;
      }
    }
  }
  return r;
}

void OnlineConfigServer::respond(Client& c) {
  auto sp1 = c.buf.find(' ');
  auto sp2 = c.buf.find(' ', sp1 + 1);
  std::string path = (sp1 == std::string::npos || sp2 == std::string::npos) ? "" : c.buf.substr(sp1 + 1, sp2 - sp1 - 1);
  Response r;
  // What a game with our client asks or tells about itself.
  auto question = path.find('?');
  const std::string what = path.substr(0, question);
  const std::function<std::string(const std::string&, uint32_t, bool, int&)>* answer = nullptr;
  if (what == "/acr/profile") answer = &on_profile;
  if (what == "/acr/breakers") answer = &on_breakers;
  if (what == "/acr/rules") answer = &on_rules;
  if (what == "/acr/match") answer = &on_match;
  if (what == "/acr/maps") answer = &on_maps;
  const bool from_game = question != std::string::npos && answer && *answer;
  if (from_game) {
    // The header keeps web pages from changing a profile: a browser won't send it to another site.
    std::string head = c.buf;
    std::transform(head.begin(), head.end(), head.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    bool console = head.find("\r\nx-acr-console: 1\r\n") != std::string::npos;
    r.type = "text/plain; charset=utf-8";
    r.body = (*answer)(path.substr(question + 1), c.from.ip, console, r.code);
  } else {
    r = handle(path, c.from.ip);
  }
  const char* status = r.code == 200 ? "200 OK" : r.code == 403 ? "403 Forbidden" : r.code == 400 ? "400 Bad Request" : "404 Not Found";
  // Games ask for their profile every few seconds: not logged here (edits are, in services/profile.cpp).
  if (!from_game) {
    if (r.code == 200) LOGI("[http] %s GET %s (%zu bytes)", c.from.str().c_str(), path.c_str(), r.body.size());
    else LOGD("[http] %s 404 %s", c.from.str().c_str(), path.c_str());
  }
  c.out = "HTTP/1.1 " + std::string(status) + "\r\nContent-Type: " + r.type +
          "\r\nContent-Length: " + std::to_string(r.body.size()) + "\r\nConnection: close\r\n\r\n" + r.body;
  c.sent = 0;
  c.responding = true;
}

void OnlineConfigServer::poll() {
  for (;;) {
    net::Endpoint from;
    intptr_t fd = listener_.accept(from);
    if (fd < 0) break;
    clients_[fd].from = from;
  }
  for (auto it = clients_.begin(); it != clients_.end();) {
    Client& c = it->second;
    bool done = false;
    if (!c.responding) {
      uint8_t buf[2048];
      int n = net::tcp_recv(it->first, buf, sizeof buf);
      if (n > 0) {
        c.buf.append(reinterpret_cast<char*>(buf), (size_t)n);
        if (c.buf.find("\r\n\r\n") != std::string::npos) respond(c);
        else if (c.buf.size() > 16384) done = true;
      } else if (n == 0 || n == -2) {
        done = true;
      }
    }
    while (c.responding && !done) {
      int n = net::tcp_send_some(it->first, reinterpret_cast<const uint8_t*>(c.out.data()) + c.sent, c.out.size() - c.sent);
      if (n > 0) c.sent += (size_t)n;
      if (n == -2 || c.sent >= c.out.size()) done = true;
      if (n == 0) break;  // socket buffer full; continue on the next poll
    }
    if (done) {
      net::close_fd(it->first);
      it = clients_.erase(it);
    } else {
      ++it;
    }
  }
}

}  // namespace acr
