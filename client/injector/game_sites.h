#pragma once
// ACRMP.exe v1.03 functions used by the probe and the bot code, at the preferred base 0x400000.
// How they were found: /re/platform-comparison.md in the project files (private notes).
#include "hook.h"

namespace acrc {
namespace site {

// Local-player event handler; event type 1 creates the local character (NetPlayer).
const HookSite kLocalPlayerCreateEvent = {"LocalPlayerCreateEvent", 0x005a32e0, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0x0c, 0x01, 0x00, 0x00}, -1};
// Net-Z class factories: void* factory(void** out) (cdecl), *out = new object, refcount +1.
const HookSite kNetPlayerFactory = {"NetPlayer.Factory", 0x00d61090, 8, {0x55, 0x8b, 0xec, 0xa1, 0xd8, 0x5a, 0x79, 0x02}, 4};
const HookSite kOnlinePlayerFactory = {"OnlinePlayer.Factory", 0x006cf1b0, 8, {0x55, 0x8b, 0xec, 0xa1, 0xd8, 0x5a, 0x79, 0x02}, 4};
const HookSite kNetGenericNPCFactory = {"NetGenericNPC.Factory", 0x009dbf90, 8, {0x55, 0x8b, 0xec, 0xa1, 0xd8, 0x5a, 0x79, 0x02}, 4};
// NetPlayer DO vtable slot 28 (runs when a duplica is created). ecx = NetPlayer + 0x30.
const HookSite kNetPlayerOnCreated = {"NetPlayer.OnCreated", 0x00d14450, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x10}, -1};
// thiscall(gameModeMgr, NetPlayer*): adds a character to the match's player list.
const HookSite kGameModeAddPlayer = {"GameMode.AddPlayer", 0x00e5d690, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1};
// Game mode manager per-frame update. ecx = gameModeMgr.
const HookSite kGameModeUpdate = {"GameMode.Update", 0x00e53200, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, -1};
// Host side picks. thiscall(teamInfo, handle, team, autobalance) [ret 0xc] /
// thiscall(teamInfo, handle, skin, qBuffer by value (0x1c bytes), byte from the select screen) [ret 0x28].
const HookSite kTeamWantToSelect = {"Team.WantToSelect", 0x006da510, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, -1};
const HookSite kSkinWantToSelect = {"Skin.WantToSelect", 0x006d96a0, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x64}, -1};

// thiscall(NetPlayer*, state): a player's progress through the match flow, replicated to every peer.
// 0 just arrived, 1 team select, 2 character select, 3 ability select, 4 ready, 5 characters and crowd
// ready, 6 in game, 7 end of game. The menus call it for the local player only.
const HookSite kNetPlayerSetState = {"NetPlayer.SetState", 0x00d5a7b0, 9, {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x56, 0x8b, 0xf1}, -1};
const uint32_t kNetPlayerState = 0xb720;       // u8, current state

// Player teardown, in the order the game runs it. NetPlayer DO vtable slot 30 (ecx = NetPlayer + 0x30),
// then its helper (ecx = NetPlayer + 0x30), then thiscall(gameModeMgr, NetPlayer*) removing it from the match.
const HookSite kNetPlayerOnDeletion = {"NetPlayer.OnDeletion", 0x00d75f40, 6, {0x55, 0x8b, 0xec, 0x51, 0x53, 0x56}, -1};
const HookSite kNetPlayerTeardown = {"NetPlayer.Teardown", 0x00d75e50, 5, {0x53, 0x56, 0x57, 0x8b, 0xd9}, -1};
const HookSite kGameModeRemovePlayer = {"GameMode.RemovePlayer", 0x00e5dc00, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x54}, -1};

// HUD player list: thiscall(hud, handle, const char* name, ...) posts HUD_PLAYERLIST_ADDPLAYER.
const HookSite kHudAddPlayer = {"HUD.AddPlayer", 0x00874af0, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x7c}, -1};

// Plain functions and globals (preferred-base addresses).
const uint32_t kGameModeMgrPtr = 0x026b52a8;   // gameModeMgr* (FUN_00de4fe0 returns it)
const uint32_t kDoManagerPtr = 0x026a7f98;     // object with vfunc+0x24 publish, +0x18 activate
const uint32_t kGetLocalPlayer = 0x00dff7e0;   // NetPlayer* thiscall(gameModeMgr)
const uint32_t kObjectRelease = 0x004fbf00;    // cdecl(obj) when refcount drops below 1
const uint32_t kQBufferCtor = 0x019a5ca0;      // thiscall(qBuffer*, capacity, offset)
const uint32_t kQBufferReset = 0x01971b90;     // thiscall(qBuffer*)
const uint32_t kQBufferWrite = 0x0199c5b0;     // thiscall(qBuffer*, const void*, size)
const uint32_t kGameModeTeamInfo = 0x924;
// What a peer does when another player's character arrives (NetPlayer.OnCreated): add it to the match,
// register its name for its handle (thiscall(gameModeMgr, const char* name, handle)) and add it to the
// local player's list of other players (thiscall(localPlayer + 0xbbd8, NetPlayer*), 7 slots).
const uint32_t kSetPlayerName = 0x00e24c10;
const uint32_t kNetPlayerName = 0xb77a;        // char[20] in NetPlayer (DO part + 0xb74a)
const uint32_t kNetPlayerOthers = 0xbbd8;      // gameModeMgr + 0x924 -> team/skin manager (Net-Z object)

}  // namespace site
}  // namespace acrc
