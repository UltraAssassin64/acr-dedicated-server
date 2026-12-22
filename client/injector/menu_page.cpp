#include "menu_page.h"
#include <windows.h>
#include <atomic>
#include <cstring>
#include "../common/log.h"
#include "hook.h"
#include "profile.h"

namespace acrc {
namespace {

// thiscall(player, const u8* movie, u32 size, ...) in the game's Flash player: starts reading a movie.
const HookSite kReadMovie = {"Flash.ReadMovie", 0x020cbc50, 5, {0x53, 0x8b, 0x5c, 0x24, 0x0c}, -1};
// thiscall(list, const wchar_t* name, binding): makes a game value readable and writable by the menus.
const HookSite kBindValue = {"Menu.BindValue", 0x0069c730, 6, {0x55, 0x8b, 0xec, 0x53, 0x56, 0x57}, -1};
const uint32_t kGameNew = 0x01f8fbd6;       // the game deletes its bindings itself
const uint32_t kBindingVtable = 0x021e8528;
const uint32_t kTypeInt = 5;

struct Binding {
  uint32_t vtable, get, set, type;
  void* data;
};

enum Value { kLevel, kPrestige, kCredits, kReady, kApply, kValues };
const wchar_t* const kNames[kValues] = {L"ACR_PROFILE_LEVEL", L"ACR_PROFILE_PRESTIGE", L"ACR_PROFILE_CREDITS",
                                        L"ACR_PROFILE_READY", L"ACR_PROFILE_APPLY"};
int g_ids[kValues] = {kLevel, kPrestige, kCredits, kReady, kApply};
int g_edit[3];  // what the page chose, until it says apply

// Called by the game as thiscall member functions of `data`.
int __fastcall get_value(void* data, void*) {
  int which = *static_cast<int*>(data), now[3];
  if (!profile_now(now)) return 0;
  return which < 3 ? now[which] : which == kReady ? 1 : 0;
}
void __fastcall set_value(void* data, void*, int v) {
  int which = *static_cast<int*>(data);
  if (which < 3) g_edit[which] = v;
  if (which == kApply && v == 1) profile_change(g_edit[kLevel], g_edit[kPrestige], g_edit[kCredits]);
}

void on_bind(void*, const uint32_t* regs) {
  // The game binds its own values in one go, SFX_VOLUME first: add ours to the same list.
  const wchar_t* name = reinterpret_cast<const wchar_t* const*>(regs[4])[1];
  if (!name || wcscmp(name, L"SFX_VOLUME") != 0) return;
  using New = void*(__cdecl*)(uint32_t);
  using Bind = void*(__thiscall*)(void*, const wchar_t*, Binding*);
  for (int i = 0; i < kValues; ++i) {
    Binding* b = static_cast<Binding*>(reinterpret_cast<New>(game_addr(kGameNew))(sizeof(Binding)));
    if (!b) return;
    *b = {game_addr(kBindingVtable), reinterpret_cast<uint32_t>(&get_value), reinterpret_cast<uint32_t>(&set_value),
          kTypeInt, &g_ids[i]};
    reinterpret_cast<Bind>(game_addr(kBindValue.addr))(reinterpret_cast<void*>(regs[7]), kNames[i], b);
  }
}

void on_read_movie(void*, const uint32_t* regs) {
  uint32_t* args = reinterpret_cast<uint32_t*>(regs[4]) + 1;
  const uint8_t* movie = reinterpret_cast<const uint8_t*>(args[0]);
  if (args[1] < 0x100000 || readable_bytes(movie) < args[1]) return;  // the main menu is 1.5 MB, the rest far less
  // The player keeps reading from the buffer, so a copy has to outlive the menu it was made for.
  static std::vector<uint8_t> copies[3];
  static unsigned next = 0;
  std::vector<uint8_t> made;
  if (!menu_page_add(movie, args[1], made)) return;
  std::vector<uint8_t>& copy = copies[next++ % 3];
  copy.swap(made);
  args[0] = reinterpret_cast<uint32_t>(copy.data());
  args[1] = static_cast<uint32_t>(copy.size());
  CLOG_I("menu: added Levels and Credits (Data Hub > Templar Profile)");
}

}  // namespace

void menu_page_install() {
  if (!hook_add(kBindValue, &on_bind, nullptr) || !hook_add(kReadMovie, &on_read_movie, nullptr))
    CLOG_W("menu: unknown game version, no Levels and Credits page");
}

}  // namespace acrc
