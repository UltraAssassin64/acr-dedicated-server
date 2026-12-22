#include "profile.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include "../common/log.h"
#include "config.h"
#include "game_sites.h"
#include "hook.h"
#include "offline.h"

namespace acrc {
namespace {

// thiscall(levelManager, total XP) [ret 4]: what the game runs after login with the XP the server
// sent. Sets level and prestige, locks everything again and unlocks what that level gives, then
// tells the menus. Bought items are kept elsewhere and stay.
const HookSite kLoadXp = {"Profile.LoadXp", 0x008aefb0, 7, {0x55, 0x8b, 0xec, 0x51, 0x53, 0x56, 0x57}, -1};
// thiscall(shop): the shop's update, every frame, menus included, on the thread that runs kLoadXp.
const HookSite kShopUpdate = {"Shop.Update", 0x00ba2380, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, -1};
const uint32_t kShopCredits = 0x40;            // u32 balance
const uint32_t kShopState = 0x44;              // 4 = balance and bought items received
const uint32_t kLevelManagerNew = 0x026a87c4;  // set = replaces the one below on the next use
const uint32_t kLevelManager = 0x026a87c0;
const uint32_t kLevelManagerVtable = 0x02208eb0;
const uint32_t kLevelManagerLoaded = 0xa4;     // u8, set once a profile was loaded
// Players' stats as the server sent them; the menus read the local player's.
const uint32_t kRecordsPtr = 0x026ab400;       // -> {records*, ...}
const uint32_t kOnlinePtr = 0x026b2694;
const uint32_t kLocalRecordIndex = 0x11f8 + 0xedf0;
const uint32_t kRecordSize = 0x298, kRecordXp = 0x3c, kRecordPrestige = 0x50, kRecordValid = 0x290;

const DWORD kPollMs = 3000;
const DWORD kAfterMatchMs = 3000;  // the match's own XP has to reach the server first

struct Profile {
  uint32_t revision = 0, xp = 0, credits = 0;
  int prestige = -1;
  std::string text;
  DWORD at = 0;  // when it was asked for
};

CRITICAL_SECTION g_lock;
Profile g_latest;                        // guarded by g_lock
std::atomic<uint32_t> g_applied{0};      // revision the game has loaded
std::atomic<uint32_t> g_wanted{0};
std::atomic<DWORD> g_load_thread{0};     // thread the game itself loads profiles on
std::atomic<bool> g_in_match{false}, g_signed_in{false}, g_wrong_thread{false};
std::atomic<DWORD> g_match_seen{0};
bool g_installed = false;

uint32_t rd(uint32_t a) { return readable_bytes(reinterpret_cast<const void*>(a)) >= 4 ? *reinterpret_cast<const uint32_t*>(a) : 0; }

uint32_t level_manager() {
  uint32_t m = rd(game_addr(kLevelManagerNew));
  if (!m) m = rd(game_addr(kLevelManager));
  return m && rd(m) == game_addr(kLevelManagerVtable) ? m : 0;
}

uint32_t local_record() {
  uint32_t online = rd(game_addr(kOnlinePtr)), records = rd(rd(game_addr(kRecordsPtr)));
  if (!online || !records) return 0;
  uint32_t index = rd(online + kLocalRecordIndex);
  if (index > 1000) return 0;
  uint32_t r = records + index * kRecordSize;
  if (readable_bytes(reinterpret_cast<const void*>(r)) < kRecordSize) return 0;
  return *reinterpret_cast<const uint8_t*>(r + kRecordValid) ? r : 0;
}

bool in_match() {
  uint32_t mgr = rd(game_addr(site::kGameModeMgrPtr));
  if (!mgr) return false;
  using Fn = void*(__thiscall*)(void*);
  return reinterpret_cast<Fn>(game_addr(site::kGetLocalPlayer))(reinterpret_cast<void*>(mgr)) != nullptr;
}

void on_load_xp(void*, const uint32_t*) { g_load_thread = GetCurrentThreadId(); }

void on_shop_update(void*, const uint32_t* regs) {
  static bool busy = false;
  if (busy || (g_load_thread && GetCurrentThreadId() != g_load_thread)) {
    if (!busy && !g_wrong_thread.exchange(true))
      CLOG_W("profile: the game loads profiles on thread %lu but the shop runs on %lu; live changes are off",
             static_cast<unsigned long>(g_load_thread), static_cast<unsigned long>(GetCurrentThreadId()));
    return;
  }
  uint32_t shop = regs[7], mgr = level_manager(), record = local_record();
  bool ready = mgr && record && g_load_thread && *reinterpret_cast<const uint8_t*>(mgr + kLevelManagerLoaded) &&
               rd(shop + kShopState) == 4;
  g_signed_in = ready;
  if (!ready) return;
  DWORD now = GetTickCount();
  bool match = in_match();
  g_in_match = match;
  if (match) g_match_seen = now;
  if (g_wanted == g_applied || match) return;
  EnterCriticalSection(&g_lock);
  Profile p = g_latest;
  LeaveCriticalSection(&g_lock);
  // After a match, wait for an answer that already includes what the match gave.
  if (g_match_seen && static_cast<int32_t>(p.at - g_match_seen - kAfterMatchMs) < 0) return;
  *reinterpret_cast<uint32_t*>(record + kRecordXp) = p.xp;
  *reinterpret_cast<int32_t*>(record + kRecordPrestige) = p.prestige;
  *reinterpret_cast<uint32_t*>(shop + kShopCredits) = p.credits;
  busy = true;
  using Fn = void(__thiscall*)(void*, uint32_t);
  reinterpret_cast<Fn>(game_addr(kLoadXp.addr))(reinterpret_cast<void*>(mgr), p.xp);
  busy = false;
  g_applied = p.revision;
  CLOG_I("profile: loaded %s", p.text.c_str());
}

std::string escape(const std::string& s) {
  std::string o;
  char b[4];
  for (unsigned char c : s) {
    if (isalnum(c) || c == '_' || c == '-' || c == '.') o.push_back(static_cast<char>(c));
    else snprintf(b, sizeof b, "%%%02X", c), o += b;
  }
  return o;
}

// One request to the server the game uses. Returns the HTTP status (0 = no answer) and the text.
int ask(const std::string& change, std::string& text) {
  const std::string& host = redirect_target();
  std::string port = std::to_string(offline_active() ? kOfflineHttpPort : g_cfg.http_port);
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return 0;
  std::string reply;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s != INVALID_SOCKET) {
    DWORD t = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
    if (connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) == 0) {
      std::string name = g_cfg.username.empty() ? "Player" : g_cfg.username;  // as orbit_api logs in
      std::string req = "GET /acr/profile?name=" + escape(name) + change + " HTTP/1.1\r\nHost: " + host +
                        "\r\nX-ACR-Console: 1\r\nConnection: close\r\n\r\n";
      if (send(s, req.data(), static_cast<int>(req.size()), 0) == static_cast<int>(req.size())) {
        char buf[1024];
        int n;
        while (reply.size() < 8192 && (n = recv(s, buf, sizeof buf, 0)) > 0) reply.append(buf, n);
      }
    }
    closesocket(s);
  }
  freeaddrinfo(res);
  size_t body = reply.find("\r\n\r\n");
  if (reply.compare(0, 5, "HTTP/") != 0 || body == std::string::npos) return 0;
  text = reply.substr(body + 4);
  size_t sp = reply.find(' ');
  return sp == std::string::npos ? 0 : atoi(reply.c_str() + sp + 1);
}

int update(const std::string& change, std::string& text) {
  Profile p;
  p.at = GetTickCount();
  int code = ask(change, text);
  if (code != 200) return code;
  std::istringstream in(text);
  bool seen = false;
  for (std::string line; std::getline(in, line);) {
    size_t sp = line.find(' ');
    if (sp == std::string::npos) continue;
    std::string k = line.substr(0, sp), v = line.substr(sp + 1);
    if (k == "revision") p.revision = strtoul(v.c_str(), nullptr, 10), seen = true;
    else if (k == "xp") p.xp = strtoul(v.c_str(), nullptr, 10);
    else if (k == "prestige") p.prestige = atoi(v.c_str());
    else if (k == "credits") p.credits = strtoul(v.c_str(), nullptr, 10);
    else if (k == "text") p.text = v;
  }
  if (!seen) return 0;
  text = p.text;
  EnterCriticalSection(&g_lock);
  // The console and the poller ask at the same time: keep the later answer.
  if (static_cast<int32_t>(p.at - g_latest.at) >= 0) {
    g_latest = p;
    if (p.revision) g_wanted = p.revision;
    else g_applied = 0, g_wanted = 0;  // no edits, or the server restarted
  }
  LeaveCriticalSection(&g_lock);
  return code;
}

DWORD WINAPI poller(void*) {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  int failures = 0;
  for (;;) {
    Sleep(kPollMs);
    if (!g_signed_in) continue;
    std::string text;
    int code = update("", text);
    if (code == 404) {
      CLOG_I("profile: this server has no live profile changes");
      return 0;
    }
    if (code == 200) failures = 0;
    else if (++failures == 1) CLOG_W("profile: no usable answer from the server (%d) %s", code, text.c_str());
    if (failures) Sleep(10 * kPollMs);
  }
}

}  // namespace

void profile_install() {
  InitializeCriticalSection(&g_lock);
  if (!hook_add(kLoadXp, &on_load_xp, nullptr) || !hook_add(kShopUpdate, &on_shop_update, nullptr)) {
    CLOG_W("profile: unknown game version, live profile changes are off");
    return;
  }
  g_installed = true;
  HANDLE t = CreateThread(nullptr, 0, poller, nullptr, 0, nullptr);
  if (t) CloseHandle(t);
}

std::string profile_command(const std::vector<std::string>& a) {
  static const char* usage = "usage: profile | profile level 1-50 | prestige 0-99 | xp <n> | credits <n>   (several at once work)\n";
  if (!g_installed) return "error: live profile changes are off (see acr-client.log)\n";
  if (a.size() % 2 == 0) return usage;
  std::string change;
  for (size_t i = 1; i + 1 < a.size(); i += 2) {
    const std::string& f = a[i];
    if (f != "level" && f != "prestige" && f != "xp" && f != "credits") return usage;
    change += "&" + f + "=" + escape(a[i + 1]);
  }
  std::string text;
  int code = update(change, text);
  if (code == 0) return "error: the server did not answer\n";
  if (code == 404) return "error: this server is too old for profile changes\n";
  if (code != 200) return text.compare(0, 6, "error ") == 0 ? "error: " + text.substr(6) : "error: " + text + "\n";
  text += "\n";
  if (change.empty() && g_wanted == g_applied) return text;
  for (int i = 0; i < 20 && g_wanted != g_applied && !g_in_match; ++i) Sleep(100);
  if (g_wanted == g_applied) return text + "loaded in the game\n";
  if (g_in_match) return text + "saved; the game loads it a few seconds after you leave the match\n";
  if (g_wrong_thread) return text + "saved; the game could not load it live, it shows after the next login\n";
  return text + "saved; the game loads it once its menus are ready\n";
}

}  // namespace acrc
