// See probe.h. Logs each call with ecx, the first stack arguments and likely callers.
#include "probe.h"

#include <windows.h>

#include <atomic>
#include <cstdio>

#include "../common/log.h"
#include "config.h"
#include "game_sites.h"

namespace acrc {
namespace {

struct ProbeTarget {
  const HookSite* site;
  unsigned args;
  int string_arg = -1;  // index of an argument that is a char* to print
  int slot = -1;        // per-site line counter (Probe=2 sites)
};
const ProbeTarget kTargets[] = {
    {&site::kLocalPlayerCreateEvent, 1}, {&site::kNetPlayerFactory, 1},  {&site::kOnlinePlayerFactory, 1},
    {&site::kNetGenericNPCFactory, 1, -1, 63},   {&site::kNetPlayerOnCreated, 0}, {&site::kGameModeAddPlayer, 1},
    {&site::kTeamWantToSelect, 3},       {&site::kSkinWantToSelect, 2},
    {&site::kHudAddPlayer, 3, 1},
};

// Probe=2: the match loop (spawn, kills, scores, contracts, NPC AI), for building full bots.
// Entry points of the Net-Z message handlers registered by the game mode and NetPlayer classes.
const HookSite kMapSites[] = {
    {"Spawn.AskPointHost", 0x00b91920, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c}, -1},  // host picks a spawn point for a player
    {"Spawn.AnswerPoint", 0x00b4cbd0, 7, {0x55, 0x8b, 0xec, 0x83, 0x79, 0x58, 0x00}, -1},  // player receives the spawn point
    {"Spawn.TellDone", 0x00b4cc30, 8, {0x55, 0x8b, 0xec, 0x51, 0x83, 0x79, 0x58, 0x00}, -1},  // player says spawn is done
    {"Spawn.ApplyAnswer", 0x00567870, 6, {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x0c}, -1},  // spawn answer applied (thiscall spawnComp, answer, handle, flag)
    {"Spawn.Done", 0x00578260, 8, {0x55, 0x8b, 0xec, 0x51, 0x0f, 0xb7, 0x41, 0x3e}, -1},  // spawn done on host
    {"Spawn.Choose", 0x005782f0, 6, {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08}, -1},  // spawn type switch
    {"Player.PostRespawn", 0x00d26660, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1},  // S2C_PostRespawn
    {"Player.WantsKill", 0x00d381c0, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1},  // M2All_WantsKill
    {"Player.WantsGameplayInfo", 0x00d38240, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c}, -1},  // M2All_WantsNotifyGameplayInfo
    {"Player.Suicide", 0x00d26a20, 7, {0x55, 0x8b, 0xec, 0x51, 0x8b, 0x49, 0x44}, -1},  // M2All_Suicide
    {"Player.StateEvent", 0x004b1f70, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, -1},  // player engine state event
    {"Mode.ChangeTarget", 0x009b5d80, 5, {0x55, 0x8b, 0xec, 0x53, 0x56}, -1},  // C2S_ChangeSingleTarget
    {"Mode.C2SDamageKill", 0x00999330, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x18}, -1},  // C2S_NotifyDamageKill
    {"Mode.SpecialScore", 0x00988740, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x30}, -1},  // U2A_NotifySpecialScore
    {"Mode.RequestChase", 0x009b5fb0, 7, {0x55, 0x8b, 0xec, 0x80, 0x7d, 0x10, 0x00}, -1},  // M2R_RequestChase
    {"Mode.DispatchConflict", 0x00998cc0, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1},  // R2M_DispatchConflict
    {"Mode.DispatchInteraction", 0x00999170, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x24}, -1},  // R2M_DispatchInteraction
    {"Mode.InteractionState", 0x00999260, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c}, -1},  // M2A_DispatchInteractionStateUpdate
    {"NPC.D2MWantsKill", 0x00998ff0, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1},  // D2M_NPCWantsKill
    {"NPC.M2DWantsKill", 0x00999100, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1},  // M2D_NPCWantsKill
    {"NPC.AssassinData", 0x00b5df20, 7, {0x55, 0x8b, 0xec, 0x56, 0x8b, 0x75, 0x08}, -1},  // NPCAssassinGameData ctor
    {"Mode.UpdateScoreApply", 0x00d6c540, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0x2c, 0x01, 0x00, 0x00}, -1},  // M2R_UpdateScore body (thiscall gameModeMgr, qBuffer*)
    {"Player.DamageKillApply", 0x00e481c0, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1},  // S2C_NotifyDamageKill on a player (thiscall gameModeMgr, ...)
};
ProbeTarget g_map_targets[sizeof kMapSites / sizeof kMapSites[0]];

std::atomic<int> g_lines{0};
const int kMaxLines = 6000;
const int kMaxPerSite = 60;  // some handlers run every frame; keep the first calls of each
std::atomic<int> g_site_lines[64];

void log_call(void* ctx, const uint32_t* regs) {
  if (g_lines.fetch_add(1) >= kMaxLines) return;
  const ProbeTarget& t = *static_cast<const ProbeTarget*>(ctx);
  if (t.slot >= 0 && g_site_lines[t.slot].fetch_add(1) >= kMaxPerSite) return;
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  uint32_t avail = readable_bytes(sp) / 4;
  if (avail < 1 + t.args) return;
  const int kWords = avail < 256 ? static_cast<int>(avail) : 256;
  char buf[512];
  int n = snprintf(buf, sizeof buf, "probe %s tid=%lu ecx=%08x ret=%08x args=", t.site->name,
                   GetCurrentThreadId(), regs[7], game_unrelocate(sp[0]));
  for (unsigned i = 0; i < t.args && n < (int)sizeof buf - 12; ++i) n += snprintf(buf + n, sizeof buf - n, "%08x ", sp[1 + i]);
  if (t.string_arg >= 0 && static_cast<unsigned>(t.string_arg) < t.args) {
    const char* str = reinterpret_cast<const char*>(sp[1 + t.string_arg]);
    char text[24] = "";
    uint32_t len = readable_bytes(str);
    for (uint32_t i = 0; i < len && i < sizeof text - 1 && str[i]; ++i) text[i] = (str[i] >= 32 && str[i] < 127) ? str[i] : '?';
    n += snprintf(buf + n, sizeof buf - n, "\"%s\" ", text);
  }
  n += snprintf(buf + n, sizeof buf - n, "stack=");
  int found = 0;
  for (int i = 1; i < kWords && found < 10 && n < (int)sizeof buf - 12; ++i) {
    uint32_t v = sp[i];
    if (game_code_address(v) && looks_like_return(v)) {
      n += snprintf(buf + n, sizeof buf - n, "%08x ", game_unrelocate(v));
      ++found;
    }
  }
  CLOG_I("%s", buf);
}

}  // namespace

void probe_install() {
  CLOG_I("probe: game loaded at %08x", 0x00400000 + game_delta());
  int ok = 0;
  for (const ProbeTarget& t : kTargets) ok += hook_add(*t.site, &log_call, const_cast<ProbeTarget*>(&t)) ? 1 : 0;
  if (g_cfg.probe_level >= 2) {
    int i = 0;
    for (const HookSite& site : kMapSites) {
      g_map_targets[i] = ProbeTarget{&site, 4, -1, i};
      ok += hook_add(site, &log_call, &g_map_targets[i]) ? 1 : 0;
      ++i;
    }
  }
  CLOG_I("probe: %d hooks installed (research logging, [Debug] Probe=%d)", ok, g_cfg.probe_level);
}

}  // namespace acrc
