#include "breakers.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "../common/log.h"
#include "hook.h"
#include "profile.h"

namespace acrc {
namespace {

// thiscall(trigger zone, listener or null): links a zone on the map to the object that tells the other
// games about it. Runs for every chase breaker while a match loads, and with null when it is taken down.
const HookSite kSetListener = {"Trigger.SetListener", 0x014214b0, 7, {0x55, 0x8b, 0xec, 0x51, 0x8b, 0x45, 0x08}, -1};
const HookSite kEveryFrame = {"Shop.Update", 0x00ba2380, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, -1};
const uint32_t kChaseBreakerListener = 0x022228cc;  // the listener's vtable
const uint32_t kIdOf = 0x01df37a0;                  // u32 thiscall(thing in the world): the id used in messages
const uint32_t kZoneOwner = 0xe8, kOwnerEntity = 0x08, kEntityWorld = 0x6c, kEntityPos = 0x40;
const DWORD kSettleMs = 2000;  // the zones come in one after another while the map loads

CRITICAL_SECTION g_lock;
std::vector<uint32_t> g_zones;  // guarded by g_lock, as the next three
DWORD g_changed = 0;            // 0 = nothing new
std::string g_report;           // to send
HANDLE g_wake = nullptr;

uint32_t rd(uint32_t a) { return readable_bytes(reinterpret_cast<const void*>(a)) >= 4 ? *reinterpret_cast<const uint32_t*>(a) : 0; }

uint32_t id_of(uint32_t thing) {
  using Fn = uint32_t(__thiscall*)(void*);
  return thing ? reinterpret_cast<Fn>(game_addr(kIdOf))(reinterpret_cast<void*>(thing)) : 0;
}

void on_set_listener(void*, const uint32_t* regs) {
  uint32_t zone = regs[7], listener = reinterpret_cast<const uint32_t*>(regs[4])[1];
  bool breaker = listener && *reinterpret_cast<const uint32_t*>(listener) == game_addr(kChaseBreakerListener);
  EnterCriticalSection(&g_lock);
  auto it = std::find(g_zones.begin(), g_zones.end(), zone);
  if (breaker && it == g_zones.end()) g_zones.push_back(zone);
  if (breaker) g_changed = GetTickCount() | 1;
  if (!breaker && it != g_zones.end()) g_zones.erase(it);
  LeaveCriticalSection(&g_lock);
}

void on_frame(void*, const uint32_t*) {
  if (!g_changed || GetTickCount() - g_changed < kSettleMs) return;
  EnterCriticalSection(&g_lock);
  std::vector<uint32_t> zones = g_zones;
  g_changed = 0;
  LeaveCriticalSection(&g_lock);
  std::string list;
  uint32_t world = 0;
  int n = 0;
  for (uint32_t z : zones) {
    uint32_t entity = rd(rd(z + kZoneOwner) + kOwnerEntity);
    if (!entity || readable_bytes(reinterpret_cast<const void*>(entity)) < 0x70) continue;
    if (!world) world = id_of(rd(entity + kEntityWorld));
    uint32_t id = id_of(entity);
    const float* p = reinterpret_cast<const float*>(entity + kEntityPos);
    if (!id || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
    char b[96];
    snprintf(b, sizeof b, "%s%x,%.2f,%.2f,%.2f", n ? ";" : "", id, p[0], p[1], p[2]);
    list += b;
    ++n;
  }
  if (!world || !n) {
    CLOG_W("breakers: could not read the %d chase breakers of this map", static_cast<int>(zones.size()));
    return;
  }
  char head[32];
  snprintf(head, sizeof head, "&world=%x&list=", world);
  CLOG_I("breakers: %d on this map: %s", n, list.c_str());
  EnterCriticalSection(&g_lock);
  g_report = head + list;
  LeaveCriticalSection(&g_lock);
  SetEvent(g_wake);
}

DWORD WINAPI sender(void*) {
  for (;;) {
    WaitForSingleObject(g_wake, INFINITE);
    for (int tries = 0; tries < 5; ++tries) {
      EnterCriticalSection(&g_lock);
      std::string report = g_report;
      LeaveCriticalSection(&g_lock);
      std::string text;
      int code = server_ask("/acr/breakers", report, text);
      if (code == 200) break;
      CLOG_W("breakers: the server did not take the list (%d) %s", code, text.c_str());
      if (code == 404) break;  // an older server, or the Animus one
      Sleep(5000);
    }
  }
}

}  // namespace

void breakers_install() {
  InitializeCriticalSection(&g_lock);
  g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
  if (!hook_add(kSetListener, &on_set_listener, nullptr) || !hook_add(kEveryFrame, &on_frame, nullptr)) {
    CLOG_W("breakers: unknown game version, bots only learn chase breakers from players");
    return;
  }
  HANDLE t = CreateThread(nullptr, 0, sender, nullptr, 0, nullptr);
  if (t) CloseHandle(t);
}

}  // namespace acrc
