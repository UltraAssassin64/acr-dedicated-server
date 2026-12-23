#include "profile.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include "../common/log.h"
#include "config.h"
#include "game_sites.h"
#include "hook.h"
#include "offline.h"

namespace acrc {
namespace {

// thiscall(shop): the shop's update. The game calls it every frame, menus included, from the same
// function that runs its queued online requests, so an online request may be started from here.
const HookSite kShopUpdate = {"Shop.Update", 0x00ba2380, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, -1};
// bool thiscall(profile service, Delegate) [ret 0x10]: asks the server for the local player's profile,
// as login does. The answer replaces the local record and raises the event that reloads level,
// prestige and unlocks; the delegate then redraws the player's panel. False = a request is running.
const HookSite kFetchProfile = {"Profile.Fetch", 0x007dd0a0, 10, {0x55, 0x8b, 0xec, 0x83, 0xb9, 0x00, 0xee, 0x00, 0x00, 0x01}, -1};
// thiscall(settings manager): downloads the game settings bundle from the server and applies it, as login does. The
// answer comes a few frames later. The game only does this once per run, so a server's new rules need a second call.
const HookSite kLoadSettings = {"Settings.Load", 0x008d3b40, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x0c}, -1};
const uint32_t kSettingsDone = 0x124, kSettingsBusy = 0x125;  // u8
const uint32_t kSettingsFiles = 0x1dd;  // u8, files that arrived: only the first one is applied
const uint32_t kProfileFetched = 0x00780fb0;  // what login passes: cdecl(state, record index)
const uint32_t kCallPlain = 0x007f4c30;       // how a delegate calls a plain function
const uint32_t kShopCredits = 0x40;            // u32 balance
const uint32_t kShopState = 0x44;              // 4 = balance and bought items received
const uint32_t kLevelManagerNew = 0x026a87c4;  // set = replaces the one below on the next use
const uint32_t kLevelManager = 0x026a87c0;
const uint32_t kLevelManagerVtable = 0x02208eb0;
const uint32_t kLevelManagerLoaded = 0xa4;     // u8, set once a profile was loaded
// Players' stats as the server sent them; the menus read the local player's.
const uint32_t kRecordsPtr = 0x026ab400;       // -> {records*, ...}
const uint32_t kOnlinePtr = 0x026b2694;
const uint32_t kProfileService = 0x11f8;      // inside *kOnlinePtr
const uint32_t kLocalRecordIndex = kProfileService + 0xedf0;
const uint32_t kRecordSize = 0x298, kRecordXp = 0x3c, kRecordValid = 0x290;

const DWORD kPollMs = 3000;
const DWORD kWatchMs = 800;        // the same while a page shows the match settings
const DWORD kAfterMatchMs = 3000;  // the match's own XP has to reach the server first
const DWORD kAnswerMs = 8000;      // how long to wait for the profile before asking again
const int kMaxTries = 3;
const DWORD kRulesWaitMs = 4000;   // changes come one after the other
const DWORD kRulesAnswerMs = 30000;
const int kMaxRulesTries = 2;

struct Delegate {
  uint32_t function, unused, object, call;
};
static_assert(sizeof(Delegate) == 16, "passed by value to the game");

struct Profile {
  uint32_t revision = 0, xp = 0, credits = 0;
  int prestige = -1, level = 0;  // level 0 = an older server
  std::string text;
  DWORD at = 0;  // when it was asked for
};

// As the server's match_<name> lines and GET /acr/match name them. The dials: page_dials() in src/bots/skill.cpp.
#define ACR_DIALS "notice", "stealth", "reaction", "abilities", "breakers", "climbs", "hide", "check"
const char* const kMatchNames[kMatchFields] = {"bots", "difficulty", "attack", "near", "set", ACR_DIALS, "xp", "credits",
    "cooldowns", "length", "rounds", "players", "most", "wait", "finish", "idle", "reset"};
const char* const kBotNames[kBotFields] = {"own", "difficulty", "attack", "set", ACR_DIALS};
#undef ACR_DIALS
struct Bot {
  std::string name;
  int v[kBotFields] = {};
};
struct Match {
  int v[kMatchFields] = {};
  bool known = false;
  std::vector<Bot> bots;
  DWORD at = 0;  // when it was asked for
};

CRITICAL_SECTION g_lock;
Profile g_latest;                        // guarded by g_lock
Match g_match;                           // guarded by g_lock
std::atomic<uint32_t> g_applied{0};      // revision the game has loaded
std::atomic<uint32_t> g_wanted{0};
std::atomic<bool> g_in_match{false}, g_signed_in{false}, g_gave_up{false};
std::atomic<DWORD> g_match_seen{0}, g_watched{0};
std::atomic<DWORD> g_rules_due{0};  // since when the server has rules this game hasn't loaded, 0 = none
std::atomic<bool> g_rules_fine{false};  // the server said this game has its rules, or is in a match
uint32_t g_settings = 0;            // the game's settings manager, seen at login; only used on the game's thread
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

bool fetch_profile() {
  uint32_t online = rd(game_addr(kOnlinePtr));
  if (!online) return false;
  Delegate done = {game_addr(kProfileFetched), 0, 0, game_addr(kCallPlain)};
  using Fn = bool(__thiscall*)(void*, Delegate);
  return reinterpret_cast<Fn>(game_addr(kFetchProfile.addr))(reinterpret_cast<void*>(online + kProfileService), done);
}

void on_load_settings(void*, const uint32_t* regs) { g_settings = regs[7]; }

// Loads the server's changed rules while in the menus.
void update_rules(DWORD now) {
  static int tries = 0;
  static DWORD started = 0;  // 0 = not loading
  static bool unlocks = false;
  if (unlocks && fetch_profile()) unlocks = false;  // the bundle resets what the player's level has unlocked
  if (!g_settings || readable_bytes(reinterpret_cast<const void*>(g_settings)) < 0x200) return;
  uint8_t* settings = reinterpret_cast<uint8_t*>(g_settings);
  if (started) {
    if (settings[kSettingsBusy]) {
      if (now - started < kRulesAnswerMs) return;
      CLOG_W("rules: the game is still loading the server's settings; they count after the next start");
      tries = kMaxRulesTries;
      g_rules_due = 0;
    } else {
      CLOG_I("rules: the game finished loading the server's settings (%u file, done %u)", settings[kSettingsFiles], settings[kSettingsDone]);
      unlocks = true;
      g_rules_due = 0;  // the next answer says whether that was enough
    }
    started = 0;
    return;
  }
  if (g_rules_fine.exchange(false)) tries = 0;
  DWORD due = g_rules_due;
  if (!due) return;
  if (now - due < kRulesWaitMs || settings[kSettingsBusy]) return;
  if (tries >= kMaxRulesTries) return;
  ++tries;
  started = now ? now : 1;
  CLOG_I("rules: loading the server's new game settings");
  settings[kSettingsFiles] = 0;
  using Fn = void(__thiscall*)(void*);
  reinterpret_cast<Fn>(game_addr(kLoadSettings.addr))(settings);
}

void on_shop_update(void*, const uint32_t* regs) {
  static uint32_t asked = 0;  // revision last asked for, how often and when
  static int tries = 0;
  static DWORD asked_at = 0;
  uint32_t shop = regs[7], mgr = level_manager(), record = local_record();
  bool ready = mgr && record && *reinterpret_cast<const uint8_t*>(mgr + kLevelManagerLoaded) && rd(shop + kShopState) == 4;
  g_signed_in = ready;
  if (!ready) return;
  DWORD now = GetTickCount();
  bool match = in_match();
  g_in_match = match;
  if (match) g_match_seen = now;
  else if (g_cfg.live_rules) update_rules(now);
  if (g_wanted == g_applied || match) return;
  EnterCriticalSection(&g_lock);
  Profile p = g_latest;
  LeaveCriticalSection(&g_lock);
  // After a match, wait for an answer that already includes what the match gave.
  if (g_match_seen && static_cast<int32_t>(p.at - g_match_seen - kAfterMatchMs) < 0) return;
  if (asked != p.revision) {
    asked = p.revision, tries = 0, g_gave_up = false;
    *reinterpret_cast<uint32_t*>(shop + kShopCredits) = p.credits;
  }
  if (rd(record + kRecordXp) == p.xp) {  // the answer arrived, or login already had these values
    g_applied = p.revision;
    asked = 0;  // a restarted server counts from 1 again
    CLOG_I("profile: loaded %s", p.text.c_str());
    return;
  }
  if (g_gave_up || (tries && now - asked_at < kAnswerMs)) return;
  if (tries == kMaxTries) {
    g_gave_up = true;
    CLOG_W("profile: the game did not take over %s; it shows after the next login", p.text.c_str());
    return;
  }
  if (!fetch_profile()) return;  // busy with another profile request: next frame again
  ++tries;
  asked_at = now;
  CLOG_I("profile: asked the server for the profile again (%s)", p.text.c_str());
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
int ask(const char* path, const std::string& change, std::string& text) {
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
      std::string req = "GET " + std::string(path) + "?name=" + escape(name) + change + " HTTP/1.1\r\nHost: " + host +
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

// The "match_<name> <n>" and "bot_options <name> <n> ..." lines of an answer; none = this player may not change the
// match settings.
Match read_match(const std::string& text, DWORD at) {
  Match m;
  m.at = at;
  std::istringstream in(text);
  int found = 0;
  for (int i = kBotSettings; i < kMatchFields; ++i) m.v[i] = -1;
  m.v[kMatchFields - 1] = 0;
  for (std::string k, v; in >> k && std::getline(in, v);) {
    for (int i = 0; i < kMatchFields; ++i)
      if (k == std::string("match_") + kMatchNames[i]) m.v[i] = atoi(v.c_str()), found += i < kBotSettings;
    if (k == "bot_options") {
      Bot b;
      std::istringstream line(v);
      line >> b.name;
      for (int& n : b.v) line >> n;
      if (line) m.bots.push_back(b);
    }
  }
  m.known = found == kBotSettings;
  return m;
}

// Two threads ask: an answer to an older question must not undo a newer one. g_lock is held.
void keep_match(const Match& m) {
  if (static_cast<int32_t>(m.at - g_match.at) >= 0) g_match = m;
}

int update(const std::string& change, std::string& text) {
  Profile p;
  p.at = GetTickCount();
  int code = ask("/acr/profile", change, text);
  if (code != 200) return code;
  Match m = read_match(text, p.at);
  std::istringstream in(text);
  bool seen = false, rules = false;
  for (std::string line; std::getline(in, line);) {
    size_t sp = line.find(' ');
    if (sp == std::string::npos) continue;
    std::string k = line.substr(0, sp), v = line.substr(sp + 1);
    if (k == "revision") p.revision = strtoul(v.c_str(), nullptr, 10), seen = true;
    else if (k == "xp") p.xp = strtoul(v.c_str(), nullptr, 10);
    else if (k == "prestige") p.prestige = atoi(v.c_str());
    else if (k == "level") p.level = atoi(v.c_str());
    else if (k == "credits") p.credits = strtoul(v.c_str(), nullptr, 10);
    else if (k == "text") p.text = v;
    else if (k == "rules_due") rules = v == "1";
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
  keep_match(m);
  LeaveCriticalSection(&g_lock);
  if (!rules) g_rules_due = 0, g_rules_fine = true;
  else if (!g_rules_due) g_rules_due = p.at ? p.at : 1;
  return code;
}

DWORD WINAPI send_change(void* arg) {
  std::string* change = static_cast<std::string*>(arg);
  std::string text;
  int code = update(*change, text);
  if (code == 200) CLOG_I("profile: changed in the menu: %s", text.c_str());
  else CLOG_W("profile: the server did not take the menu's change (%d) %s", code, text.c_str());
  delete change;
  return 0;
}

DWORD WINAPI send_match(void* arg) {
  std::string* change = static_cast<std::string*>(arg);
  std::string text;
  EnterCriticalSection(&g_lock);
  g_match.at = GetTickCount();  // whatever was asked before this is out of date
  LeaveCriticalSection(&g_lock);
  int code = ask("/acr/match", *change, text);
  Match m = read_match(text, GetTickCount());
  if (code == 200 && m.known) {
    CLOG_I("menu: match settings sent:%s", change->c_str());
    EnterCriticalSection(&g_lock);
    keep_match(m);
    LeaveCriticalSection(&g_lock);
  } else {
    CLOG_W("menu: the server did not take the match settings (%d) %s", code, text.c_str());
  }
  delete change;
  return 0;
}

// A server on this PC (the built-in one, or acr-dedicated next to the game) reads the maps for its bots out of
// the game's own files; it only has to know where they are.
void tell_maps() {
  wchar_t wide[MAX_PATH * 2];
  std::wstring dir = g_game_dir + L"multi";
  // The server opens files by their name in the ANSI code page: the short name has only plain letters.
  DWORD n = GetShortPathNameW(dir.c_str(), wide, MAX_PATH * 2);
  if (n && n < MAX_PATH * 2) dir = wide;
  char path[MAX_PATH * 2];
  BOOL lost = FALSE;
  if (!WideCharToMultiByte(CP_ACP, 0, dir.c_str(), -1, path, sizeof path, nullptr, &lost) || lost) return;
  std::string text;
  int code = ask("/acr/maps", "&folder=" + escape(path), text);
  if (code == 200) CLOG_I("maps: the server on this PC answers: %s", text.c_str());
}

DWORD WINAPI poller(void*) {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  int failures = 0;
  bool told = false;
  for (;;) {
    DWORD from = GetTickCount();
    // On a page that shows the settings, or right after it opened, sooner.
    do Sleep(100);
    while (GetTickCount() - from < (GetTickCount() - g_watched < kPollMs ? kWatchMs : kPollMs));
    if (!g_signed_in) continue;
    std::string text;
    int code = update("", text);
    if (code == 404) {
      CLOG_I("profile: this server has no live profile changes");
      return 0;
    }
    if (code == 200 && !told) told = true, tell_maps();
    if (code == 200) failures = 0;
    else if (++failures == 1) CLOG_W("profile: no usable answer from the server (%d) %s", code, text.c_str());
    if (failures) Sleep(10 * kPollMs);
  }
}

}  // namespace

void profile_install() {
  InitializeCriticalSection(&g_lock);
  const void* fetch = reinterpret_cast<const void*>(game_addr(kFetchProfile.addr));
  if (readable_bytes(fetch) < kFetchProfile.steal || memcmp(fetch, kFetchProfile.orig, kFetchProfile.steal) != 0 ||
      !hook_add(kShopUpdate, &on_shop_update, nullptr)) {
    CLOG_W("profile: unknown game version, live profile changes are off");
    return;
  }
  g_installed = true;
  if (g_cfg.live_rules && !hook_add(kLoadSettings, &on_load_settings, nullptr))
    CLOG_W("rules: unknown game version, a server's new rules count after the next start");
  HANDLE t = CreateThread(nullptr, 0, poller, nullptr, 0, nullptr);
  if (t) CloseHandle(t);
}

int server_ask(const char* path, const std::string& args, std::string& text) { return ask(path, args, text); }

bool profile_now(int out[3]) {
  if (!g_installed || !g_signed_in) return false;
  EnterCriticalSection(&g_lock);
  Profile p = g_latest;
  LeaveCriticalSection(&g_lock);
  if (p.level < 1) return false;
  out[0] = p.level;
  out[1] = p.prestige > 0 ? p.prestige : 0;
  out[2] = static_cast<int>(p.credits > 999999999 ? 999999999 : p.credits);
  return true;
}

void profile_change(int level, int prestige, int credits) {
  if (!g_installed) return;
  std::string* change = new std::string("&level=" + std::to_string(level) + "&prestige=" + std::to_string(prestige) +
                                        "&credits=" + std::to_string(credits));
  HANDLE t = CreateThread(nullptr, 0, send_change, change, 0, nullptr);
  if (t) CloseHandle(t);
  else delete change;
}

bool match_now(int out[kMatchFields]) {
  if (!g_installed || !g_signed_in) return false;
  EnterCriticalSection(&g_lock);
  Match m = g_match;
  LeaveCriticalSection(&g_lock);
  if (m.known) memcpy(out, m.v, sizeof m.v);
  return m.known;
}

bool bot_now(const std::string& name, int out[kBotFields]) {
  if (!g_installed || !g_signed_in) return false;
  bool found = false;
  EnterCriticalSection(&g_lock);
  for (const Bot& b : g_match.bots)
    if (g_match.known && _stricmp(b.name.c_str(), name.c_str()) == 0) memcpy(out, b.v, sizeof b.v), found = true;
  LeaveCriticalSection(&g_lock);
  return found;
}

void match_watch() { g_watched = GetTickCount(); }

namespace {
void send_later(const std::string& text) {
  if (text.empty()) return;
  std::string* change = new std::string(text);
  HANDLE t = CreateThread(nullptr, 0, send_match, change, 0, nullptr);
  if (t) CloseHandle(t);
  else delete change;
}

// Only what differs. The difficulty 3 ("custom") only says that the dials are none of the three sets.
std::string differences(const char* const* names, const int* want, const int* now, int n) {
  std::string change;
  for (int i = 0; i < n; ++i)
    if (want[i] >= 0 && want[i] != now[i] && !(want[i] == 3 && strcmp(names[i], "difficulty") == 0))
      change += std::string("&") + names[i] + "=" + std::to_string(want[i]);
  return change;
}
}  // namespace

void match_change(const int want[kMatchFields]) {
  int now[kMatchFields];
  if (!match_now(now)) return;
  if (want[kMatchFields - 1] == 1)  // everything else counts from the standard then
    for (int& v : now) v = v < 0 ? v : -2;
  send_later(differences(kMatchNames, want, now, kMatchFields));
}

void bot_change(const std::string& name, const int want[kBotFields]) {
  int now[kBotFields];
  if (!bot_now(name, now)) return;
  int change[kBotFields];
  memcpy(change, want, sizeof change);
  if (change[0] != 0) change[0] = -1;  // "own" can only be taken back; it gets its own settings by any other change
  std::string text = differences(kBotNames, change, now, kBotFields);
  if (!text.empty()) send_later("&bot=" + escape(name) + text);
}

void bot_remove(const std::string& name) { send_later("&bot=" + escape(name) + "&remove=1"); }
void bot_add() { send_later("&add=1"); }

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
  for (int i = 0; i < 40 && g_wanted != g_applied && !g_in_match && !g_gave_up; ++i) Sleep(100);
  if (g_wanted == g_applied) return text + "loaded in the game\n";
  if (g_in_match) return text + "saved; the game loads it a few seconds after you leave the match\n";
  if (g_gave_up) return text + "saved; the game could not load it live, it shows after the next login\n";
  return text + "saved; the game loads it once its menus are ready\n";
}

}  // namespace acrc
