// See bot_test.h. Runs inside the game's own game-mode update, so the game calls are made on the
// thread the game uses for them. Follows the order seen in the game itself (probe run 2026-12-11):
// create NetPlayer -> publish it -> add it to the player list -> team pick -> character pick.
#include "bot_test.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "../common/log.h"
#include "config.h"
#include "game_sites.h"

namespace acrc {
namespace {

struct QBuffer {  // Quazal::qBuffer, passed by value to the skin pick (the callee frees it)
  uint32_t w[7];
};

using FnGetLocal = void*(__thiscall*)(void* mgr);
using FnFactory = void**(__cdecl*)(void** out);
using FnPublish = void*(__thiscall*)(void* doMgr, void* obj);
using FnActivate = void(__thiscall*)(void* doMgr, void* obj);
using FnAddPlayer = void(__thiscall*)(void* mgr, void* player);
using FnGetHandle = uint32_t(__thiscall*)(void* obj);
using FnIsMaster = bool(__thiscall*)(void* obj);
using FnRelease = void(__cdecl*)(void* obj);
using FnTeamPick = void(__thiscall*)(void* info, uint32_t handle, uint32_t team, uint32_t autobalance);
// The last argument is a byte the game reads from its character-select screen (+0x6f); we copy the host's.
// The callee pops 0x28 bytes: handle, skin, the 0x1c-byte qBuffer and that byte.
using FnSkinPick = void(__thiscall*)(void* info, uint32_t handle, uint32_t skin, QBuffer abilities, uint32_t extra);
using FnQCtor = void*(__thiscall*)(void* buf, int capacity, int offset);
using FnQReset = void(__thiscall*)(void* buf);
using FnQWrite = void(__thiscall*)(void* buf, const void* data, uint32_t size);

template <class F>
F fn(uint32_t preferred) { return reinterpret_cast<F>(game_addr(preferred)); }
void** vtable(void* obj) { return *static_cast<void***>(obj); }

struct State {
  void* mgr = nullptr;      // game mode manager of the current match
  int frames = 0;           // updates since the local player appeared
  void* bot = nullptr;      // bot NetPlayer
  uint32_t handle = 0;      // bot's object handle
  int host_team = -1;       // host's last picks, so a bot that joins later can follow them
  int host_skin = -1;
  bool failed = false;
} g;

void* team_info(void* mgr) { return *reinterpret_cast<void**>(static_cast<char*>(mgr) + site::kGameModeTeamInfo); }

bool is_host(void* mgr) {
  void* info = team_info(mgr);
  if (!info) return false;
  void* obj = static_cast<char*>(info) + 0x30;
  return reinterpret_cast<FnIsMaster>(vtable(obj)[0])(obj);
}

void spawn_bot(void* mgr) {
  void* doMgr = *reinterpret_cast<void**>(game_addr(site::kDoManagerPtr));
  if (!doMgr) { g.failed = true; CLOG_W("bot test: no object manager"); return; }
  void* holder = nullptr;
  void** out = fn<FnFactory>(site::kNetPlayerFactory.addr)(&holder);
  char* created = static_cast<char*>(*out);
  CLOG_I("bot test: NetPlayer created at %p", created);
  void* published = created ? reinterpret_cast<FnPublish>(vtable(doMgr)[0x24 / 4])(doMgr, created + 0x30) : nullptr;
  char* player = published ? static_cast<char*>(published) - 0x30 : nullptr;
  if (holder) {  // drop the factory's reference the same way the game does
    long* refs = reinterpret_cast<long*>(static_cast<char*>(holder) + 4);
    if (InterlockedDecrement(refs) < 1) fn<FnRelease>(site::kObjectRelease)(holder);
  }
  if (!player) { g.failed = true; CLOG_W("bot test: publishing the NetPlayer failed"); return; }
  reinterpret_cast<FnActivate>(vtable(doMgr)[0x18 / 4])(doMgr, player + 0x30);
  fn<FnAddPlayer>(site::kGameModeAddPlayer.addr)(mgr, player);
  void* obj = player + 0x30;
  g.handle = reinterpret_cast<FnGetHandle>(vtable(obj)[0x10 / 4])(obj);
  g.bot = player;
  CLOG_I("bot test: bot added to the match, NetPlayer %p handle %08x", player, g.handle);
}

void pick_team(void* mgr, int team) {
  CLOG_I("bot test: team pick %d for %08x", team, g.handle);
  fn<FnTeamPick>(site::kTeamWantToSelect.addr)(team_info(mgr), g.handle, static_cast<uint32_t>(team), 0);
  CLOG_I("bot test: team pick returned");
}

void pick_skin(void* mgr, int skin, uint32_t extra) {
  QBuffer abilities;
  fn<FnQCtor>(site::kQBufferCtor)(&abilities, 0x400, 0);
  fn<FnQReset>(site::kQBufferReset)(&abilities);
  const unsigned char none = 0;  // ability count 0
  fn<FnQWrite>(site::kQBufferWrite)(&abilities, &none, 1);
  CLOG_I("bot test: character pick %d (extra %u) for %08x", skin, extra, g.handle);
  fn<FnSkinPick>(site::kSkinWantToSelect.addr)(team_info(mgr), g.handle, static_cast<uint32_t>(skin), abilities, extra);
  CLOG_I("bot test: character pick returned");
}

int bot_team(int host) { return g_cfg.bot_test_team >= 0 ? g_cfg.bot_test_team : (host == 0 ? 1 : 0); }
// -2 = skip the character pick, -1 = the host's character + 1, otherwise that character.
// Picking the host's own character first locked it for the host (test run 3).
int bot_skin(int host) { return g_cfg.bot_test_skin == -1 ? host + 1 : g_cfg.bot_test_skin; }

void on_update(void*, const uint32_t* regs) {
  void* mgr = reinterpret_cast<void*>(regs[7]);
  if (mgr != g.mgr) {
    g = State();
    g.mgr = mgr;
  }
  if (g.bot || g.failed || !fn<FnGetLocal>(site::kGetLocalPlayer)(mgr)) return;
  if (++g.frames < 120 || !is_host(mgr)) return;  // wait ~2 s after the local player appears
  spawn_bot(mgr);
}

// The host's own picks: the bot picks right before them, on the same thread the game uses.
void on_team(void*, const uint32_t* regs) {
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  if (g.bot && sp[1] == g.handle) return;
  g.host_team = static_cast<int>(sp[2] & 0xff);
  if (g.bot && g.mgr) pick_team(g.mgr, bot_team(g.host_team));
}

void on_skin(void*, const uint32_t* regs) {
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  if (g.bot && sp[1] == g.handle) return;
  g.host_skin = static_cast<int>(sp[2] & 0xff);
  int skin = bot_skin(g.host_skin);
  uint32_t extra = sp[1 + 2 + 7] & 0xff;  // after handle, skin and the 7-dword qBuffer
  if (g.bot && g.mgr && skin >= 0) pick_skin(g.mgr, skin, extra);
}

}  // namespace

void bot_test_install() {
  bool ok = hook_add(site::kGameModeUpdate, &on_update, nullptr);
  ok = hook_add(site::kTeamWantToSelect, &on_team, nullptr) && ok;
  ok = hook_add(site::kSkinWantToSelect, &on_skin, nullptr) && ok;
  CLOG_I("bot test: %s ([Bots] Test=1)", ok ? "ready, one bot joins matches this machine hosts" : "hooks missing, disabled");
}

}  // namespace acrc
