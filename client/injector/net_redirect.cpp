#include "net_redirect.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include <cstring>
#include <string>
#include "../common/log.h"
#include "../common/text.h"
#include "config.h"
#include "iat.h"
#include "offline.h"

namespace acrc {
namespace {

using getaddrinfo_t = int(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using GetAddrInfoW_t = int(WSAAPI*)(PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*);
using gethostbyname_t = hostent*(WSAAPI*)(const char*);
using GetProcAddress_t = FARPROC(WINAPI*)(HMODULE, LPCSTR);
using connect_t = int(WSAAPI*)(SOCKET, const sockaddr*, int);
using WSAConnect_t = int(WSAAPI*)(SOCKET, const sockaddr*, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);

getaddrinfo_t real_getaddrinfo = nullptr;
GetAddrInfoW_t real_GetAddrInfoW = nullptr;
gethostbyname_t real_gethostbyname = nullptr;
GetProcAddress_t real_GetProcAddress = nullptr;
connect_t real_connect = nullptr;
WSAConnect_t real_WSAConnect = nullptr;

template <typename To, typename From>
To fn_cast(From f) {
  return reinterpret_cast<To>(reinterpret_cast<void*>(f));
}

// Exact (case-insensitive) match, or "*.example.com" for any subdomain.
bool should_redirect(const char* name) {
  if (!name) return false;
  for (const auto& pat : g_cfg.redirect_hosts) {
    if (pat.size() > 2 && pat[0] == '*' && pat[1] == '.') {
      std::string suf = pat.substr(1);
      size_t n = std::strlen(name);
      if (n > suf.size() && _stricmp(name + n - suf.size(), suf.c_str()) == 0) return true;
    } else if (_stricmp(name, pat.c_str()) == 0) {
      return true;
    }
  }
  return false;
}

int WSAAPI hook_getaddrinfo(PCSTR node, PCSTR service, const ADDRINFOA* hints, PADDRINFOA* res) {
  std::string node_target;
  if (should_redirect(node)) {
    node_target = redirect_target();
    CLOG_I("getaddrinfo %s -> %s", node, node_target.c_str());
    node = node_target.c_str();
  }
  return real_getaddrinfo(node, service, hints, res);
}

int WSAAPI hook_GetAddrInfoW(PCWSTR node, PCWSTR service, const ADDRINFOW* hints, PADDRINFOW* res) {
  std::wstring host;
  if (node && should_redirect(narrow(node).c_str())) {
    host = widen(redirect_target());
    CLOG_I("GetAddrInfoW %s -> %s", narrow(node).c_str(), narrow(host).c_str());
    node = host.c_str();
  }
  return real_GetAddrInfoW(node, service, hints, res);
}

hostent* WSAAPI hook_gethostbyname(const char* name) {
  if (should_redirect(name)) {
    const std::string& t = redirect_target();
    CLOG_I("gethostbyname %s -> %s", name, t.c_str());
    name = t.c_str();
  }
  return real_gethostbyname(name);
}

// IPv4 address of [Server] Host (resolved once), for the HttpPort redirect.
uint32_t host_ipv4() {
  static uint32_t ip = 0;
  static bool done = false;
  if (done) return ip;
  done = true;
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_INET;
  if (getaddrinfo(g_cfg.host.c_str(), nullptr, &hints, &res) == 0 && res) {
    ip = reinterpret_cast<const sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
  }
  return ip;
}

// The game always asks port 80 for its online config. In offline mode that request (to 127.0.0.1) goes to the
// built-in server's port; with [Server] HttpPort set, a request to the server's address goes to that port.
const sockaddr* offline_port(const sockaddr* addr, int len, sockaddr_in& tmp) {
  if (!addr || len < (int)sizeof(sockaddr_in) || addr->sa_family != AF_INET) return addr;
  auto in = reinterpret_cast<const sockaddr_in*>(addr);
  if (in->sin_port != htons(80)) return addr;
  unsigned port = 0;
  if (offline_active()) {
    if (in->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) port = kOfflineHttpPort;
  } else if (g_cfg.http_port != 80 && in->sin_addr.s_addr == host_ipv4()) {
    port = g_cfg.http_port;
  }
  if (!port) return addr;
  tmp = *in;
  tmp.sin_port = htons(static_cast<u_short>(port));
  return reinterpret_cast<const sockaddr*>(&tmp);
}

int WSAAPI hook_connect(SOCKET s, const sockaddr* addr, int len) {
  sockaddr_in tmp;
  return real_connect(s, offline_port(addr, len, tmp), len);
}

int WSAAPI hook_WSAConnect(SOCKET s, const sockaddr* addr, int len, LPWSABUF a, LPWSABUF b, LPQOS c, LPQOS d) {
  sockaddr_in tmp;
  return real_WSAConnect(s, offline_port(addr, len, tmp), len, a, b, c, d);
}

FARPROC WINAPI hook_GetProcAddress(HMODULE mod, LPCSTR name) {
  FARPROC p = real_GetProcAddress(mod, name);
  if (!p || IS_INTRESOURCE(name)) return p;
  if (std::strcmp(name, "getaddrinfo") == 0) return fn_cast<FARPROC>(&hook_getaddrinfo);
  if (std::strcmp(name, "GetAddrInfoW") == 0) return fn_cast<FARPROC>(&hook_GetAddrInfoW);
  if (std::strcmp(name, "gethostbyname") == 0) return fn_cast<FARPROC>(&hook_gethostbyname);
  if (std::strcmp(name, "connect") == 0) return fn_cast<FARPROC>(&hook_connect);
  if (std::strcmp(name, "WSAConnect") == 0) return fn_cast<FARPROC>(&hook_WSAConnect);
  return p;
}

}  // namespace

bool install_hostname_redirect(HMODULE game) {
  HMODULE ws2 = GetModuleHandleW(L"ws2_32.dll");
  if (!ws2) ws2 = LoadLibraryW(L"ws2_32.dll");
  if (!ws2) { CLOG_E("ws2_32.dll not available"); return false; }
  real_getaddrinfo = fn_cast<getaddrinfo_t>(GetProcAddress(ws2, "getaddrinfo"));
  real_GetAddrInfoW = fn_cast<GetAddrInfoW_t>(GetProcAddress(ws2, "GetAddrInfoW"));
  real_gethostbyname = fn_cast<gethostbyname_t>(GetProcAddress(ws2, "gethostbyname"));
  real_connect = fn_cast<connect_t>(GetProcAddress(ws2, "connect"));
  real_WSAConnect = fn_cast<WSAConnect_t>(GetProcAddress(ws2, "WSAConnect"));
  real_GetProcAddress = &GetProcAddress;
  for (const auto& h : g_cfg.redirect_hosts) CLOG_I("redirect %s -> %s (offline mode: %s)", h.c_str(), g_cfg.host.c_str(), g_cfg.offline_mode.c_str());
  int n = 0;
  n += patch_import(game, "WS2_32.dll", "getaddrinfo", reinterpret_cast<void*>(&hook_getaddrinfo));
  n += patch_import(game, "WS2_32.dll", "gethostbyname", reinterpret_cast<void*>(&hook_gethostbyname));
  n += patch_import(game, "WS2_32.dll", "GetAddrInfoW", reinterpret_cast<void*>(&hook_GetAddrInfoW));
  // ACRMP.exe imports connect by ordinal (4); other builds may import it by name.
  int c = 0;
  c += patch_import(game, "WS2_32.dll", "connect", reinterpret_cast<void*>(&hook_connect));
  c += patch_import(game, "WS2_32.dll", "#4", reinterpret_cast<void*>(&hook_connect));
  c += patch_import(game, "WS2_32.dll", "WSAConnect", reinterpret_cast<void*>(&hook_WSAConnect));
  CLOG_I("connect hooks: %d", c);
  void* orig = nullptr;
  if (patch_import(game, "KERNEL32.dll", "GetProcAddress", reinterpret_cast<void*>(&hook_GetProcAddress), &orig)) {
    real_GetProcAddress = reinterpret_cast<GetProcAddress_t>(orig);
    n++;
  }
  CLOG_I("hostname redirect: %d import(s) hooked", n);
  return n > 0;
}

}  // namespace acrc
