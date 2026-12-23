#include "http/online_config.h"
#include "core/log.h"

namespace acr {

bool OnlineConfigServer::start() {
  if (!listener_.listen(cfg_.bind_ip, cfg_.http_port)) {
    LOGE("[http] cannot listen on TCP %s:%u", cfg_.bind_ip.c_str(), cfg_.http_port);
    return false;
  }
  LOGI("[http] online config service on TCP %s:%u", cfg_.bind_ip.c_str(), cfg_.http_port);
  return true;
}

std::string OnlineConfigServer::config_json() const {
  const std::string& ip = cfg_.public_ip;
  std::string auth = std::to_string(cfg_.auth_port);
  auto entry = [](const std::string& name, const std::string& value) {
    return "{\"Name\":\"" + name + "\",\"Values\":[\"" + value + "\"]}";
  };
  std::string j = "[";
  j += entry("SandboxUrl", "prudp:/address=" + ip + ";port=" + auth) + ",";
  j += entry("SandboxUrlWS", ip + ":" + auth) + ",";
  // Xbox 360 build (with the community patch, which turns off the Xbox Live LSP lookup).
  j += entry("SandboxUrlX360", "prudp:/address=" + ip + ";port=" + auth) + ",";
  j += entry("TrackingSandboxURLX360", "prudp:/address=" + ip + ";port=" + auth) + ",";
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

void OnlineConfigServer::respond(intptr_t fd, const Client& c) {
  auto sp1 = c.buf.find(' ');
  auto sp2 = c.buf.find(' ', sp1 + 1);
  std::string path = (sp1 == std::string::npos || sp2 == std::string::npos) ? "" : c.buf.substr(sp1 + 1, sp2 - sp1 - 1);
  std::string status = "200 OK", body, type = "application/json; charset=utf-8";
  if (path.find("GetOnlineConfig") != std::string::npos) {
    body = config_json();
    LOGI("[http] %s requested online config (%s)", c.from.str().c_str(), path.c_str());
  } else if (sessions_.handle(path, c.from, body)) {
    type = "text/plain";
  } else {
    status = "404 Not Found";
    body = "not found";
    type = "text/plain";
    LOGD("[http] %s 404 %s", c.from.str().c_str(), path.c_str());
  }
  std::string resp = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " +
                     std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
  net::tcp_send_all(fd, reinterpret_cast<const uint8_t*>(resp.data()), resp.size());
}

void OnlineConfigServer::poll() {
  for (;;) {
    net::Endpoint from;
    intptr_t fd = listener_.accept(from);
    if (fd < 0) break;
    clients_[fd].from = from;
  }
  for (auto it = clients_.begin(); it != clients_.end();) {
    uint8_t buf[2048];
    int n = net::tcp_recv(it->first, buf, sizeof buf);
    bool done = false;
    if (n > 0) {
      it->second.buf.append(reinterpret_cast<char*>(buf), (size_t)n);
      if (it->second.buf.find("\r\n\r\n") != std::string::npos) {
        respond(it->first, it->second);
        done = true;
      } else if (it->second.buf.size() > 16384) {
        done = true;
      }
    } else if (n == 0 || n == -2) {
      done = true;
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
