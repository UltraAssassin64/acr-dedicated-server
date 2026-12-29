#include "offline.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <memory>
#include "../common/log.h"
#include "../common/text.h"
#include "app.h"
#include "core/log.h"
#include "config.h"

namespace acrc {
namespace {

HANDLE g_decided = nullptr;           // manual-reset event, set once the target is known
std::string g_target;                 // host the game is sent to
std::atomic<bool> g_offline{false};
std::atomic<bool> g_stop{false};

// The server core takes narrow paths and opens them with the C runtime: use the ANSI code page.
std::string ansi(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_ACP, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_ACP, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

std::wstring in_game_dir(const std::wstring& p) {
  return (p.size() > 1 && (p[1] == L':' || p[0] == L'\\')) ? p : g_game_dir + p;
}

// True if host:80 answers the game's online config request like an ACR server (reply names a
// SandboxUrl) within timeout_ms. A bare TCP connect is not enough: other programs listen on port 80.
bool server_answers(const std::string& host, unsigned timeout_ms) {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  bool ok = false;
  std::string port = std::to_string(g_cfg.http_port);
  if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) == 0 && res) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
      DWORD t = timeout_ms;
      setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
      setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
      u_long nb = 1;
      ioctlsocket(s, FIONBIO, &nb);
      connect(s, res->ai_addr, (int)res->ai_addrlen);
      fd_set w, e;
      FD_ZERO(&w); FD_SET(s, &w);
      FD_ZERO(&e); FD_SET(s, &e);
      timeval tv{(long)(timeout_ms / 1000), (long)(timeout_ms % 1000) * 1000};
      int err = 0, len = sizeof err;
      if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w) &&
          getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && err == 0) {
        nb = 0;
        ioctlsocket(s, FIONBIO, &nb);
        std::string req = "GET /OnlineConfigService.svc/GetOnlineConfig?onlineConfigID=31ba374e5cb44188b8372a39ebd93c4b"
                          "&target=client HTTP/1.1\r\nHost: onlineconfigservice.ubi.com\r\nConnection: close\r\n\r\n";
        std::string reply;
        if (send(s, req.data(), (int)req.size(), 0) == (int)req.size()) {
          char buf[2048];
          int n;
          DWORD start = GetTickCount();
          while (reply.size() < 65536 && GetTickCount() - start < timeout_ms &&
                 (n = recv(s, buf, sizeof buf, 0)) > 0)
            reply.append(buf, (size_t)n);
        }
        ok = reply.find("SandboxUrl") != std::string::npos;
        if (!ok) CLOG_W("offline: %s:%u accepted a connection but did not answer like an ACR server", host.c_str(), g_cfg.http_port);
      }
      closesocket(s);
    }
    freeaddrinfo(res);
  }
  WSACleanup();
  return ok;
}

void decide(const std::string& target, bool offline) {
  g_target = target;
  g_offline = offline;
  SetEvent(g_decided);
}

DWORD WINAPI worker(LPVOID) {
  const std::string& mode = g_cfg.offline_mode;
  if (mode != "always") {
    if (server_answers(g_cfg.host, g_cfg.offline_probe_ms)) {
      CLOG_I("offline: server %s answers, online mode", g_cfg.host.c_str());
      decide(g_cfg.host, false);
      return 0;
    }
    CLOG_W("offline: server %s did not answer within %u ms, starting the built-in server",
           g_cfg.host.c_str(), g_cfg.offline_probe_ms);
  }
  std::wstring dir = in_game_dir(g_cfg.offline_dir);
  CreateDirectoryW(dir.c_str(), nullptr);
  acr::Config c;
  c.bind_ip = "127.0.0.1";
  c.public_ip = "127.0.0.1";
  c.data_dir = ansi(dir);
  c.gamesettings_path = ansi(in_game_dir(g_cfg.offline_gamesettings));
  c.http_port = kOfflineHttpPort;
  c.relay_slots = 4;
  c.matchmaking_bots = "on";  // nobody else can come in
  c.news_title = "Offline mode";
  c.news_body = "You are playing on the built-in server.";
  c.log_file = ansi(dir + L"\\server.log");
  acr::set_log_file(c.log_file);
  c.verbose = g_cfg.offline_verbose;
  acr::set_log_level(c.verbose ? acr::LogLevel::Debug : acr::LogLevel::Info);
  auto app = std::make_unique<acr::App>(c);
  if (!app->start()) {
    CLOG_E("offline: built-in server failed to start (see %s); the game keeps the configured server",
           narrow(dir + L"\\server.log").c_str());
    decide(g_cfg.host, false);
    return 1;
  }
  CLOG_I("offline: built-in server running on 127.0.0.1, data in %s", narrow(dir).c_str());
  decide("127.0.0.1", true);
  app->run(g_stop);
  return 0;
}

}  // namespace

void offline_begin() {
  g_decided = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (g_cfg.offline_mode == "off") {
    decide(g_cfg.host, false);
    return;
  }
  // A thread may be created under the loader lock; it only starts running after DllMain returns.
  HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
  if (t) CloseHandle(t);
  else decide(g_cfg.host, false);
}

const std::string& redirect_target() {
  if (g_decided) WaitForSingleObject(g_decided, g_cfg.offline_probe_ms + 10000);
  return g_target.empty() ? g_cfg.host : g_target;
}

bool offline_active() { return g_offline; }
void offline_stop() { g_stop = true; }

}  // namespace acrc
