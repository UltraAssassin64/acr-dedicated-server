// Controller hot-plug.
//
// The ACRMP.exe that the Animus Network launcher installs carries its own controller module (extra
// PE sections .fps/.hsx/.hsd, settings in ACRMP_AdvancedSettings.ini next to the exe, its log in
// ACRMP_AdvancedSettings.log). That module already watches the four XInput slots every second and
// registers a pad that is plugged in after the game started (Moonlight/Sunshine virtual pads,
// Steam Input's virtual pad, a pad switched on late). It only makes a newly registered pad the
// ACTIVE controller when its [Controls] HotSwapping setting is on, though, and that setting is off
// when the key is missing. With it off the game keeps reading the keyboard, so a late pad looks
// dead. Found by static analysis of the module (update hook at .fps+0x8b2f, settings read at
// .fps+0xe2e4); the in-game option behind it is ACR_HOT_SWAP.
//
// What this file does:
//   * [Input] HotSwap=true (default): before the game starts, set HotSwapping=1 in
//     ACRMP_AdvancedSettings.ini so pressing a button on any controller (or a key) switches to it.
//     false leaves the game's own setting alone (for players who toggle it in the game's options).
//   * [Input] LogPads=true (default): log XInput connects and disconnects (slot 1-4) to
//     acr-client.log, so a pad that never shows up can be told apart from one the game ignores.
// Neither touches game code.
#include "input.h"
#include <windows.h>
#include <atomic>
#include <cstring>
#include <string>
#include "../common/log.h"
#include "../common/text.h"
#include "config.h"

namespace acrc {
namespace {

// True if the exe image has a section with this name (the Animus modules add their own sections).
bool exe_has_section(const char* name) {
  auto base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
  auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
  auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
  const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
  for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
    char n[9] = {};
    std::memcpy(n, s[i].Name, 8);
    if (std::strcmp(n, name) == 0) return true;
  }
  return false;
}

void enable_hot_swap() {
  std::wstring ini = g_game_dir + L"ACRMP_AdvancedSettings.ini";
  bool have_file = GetFileAttributesW(ini.c_str()) != INVALID_FILE_ATTRIBUTES;
  bool have_module = exe_has_section(".fps");
  if (!have_module && !have_file) {
    CLOG_I("input: this ACRMP.exe has no controller module (no .fps section); hot swap setting not written");
    return;
  }
  // 0x7fff = key missing, the module's own "unset" marker (it treats that as off).
  UINT cur = GetPrivateProfileIntW(L"Controls", L"HotSwapping", 0x7fff, ini.c_str());
  if (cur != 0x7fff && cur != 0) {
    CLOG_I("input: controller hot swap already on in ACRMP_AdvancedSettings.ini");
    return;
  }
  if (WritePrivateProfileStringW(L"Controls", L"HotSwapping", L"1", ini.c_str()))
    CLOG_I("input: controller hot swap turned on (ACRMP_AdvancedSettings.ini [Controls] HotSwapping=1, was %s)",
           cur == 0x7fff ? "unset" : "0");
  else
    CLOG_W("input: could not write %s (error %lu); turn on hot swapping in the game's options instead",
           narrow(ini).c_str(), GetLastError());
}

// ---- pad connect/disconnect log ----
struct XState {
  DWORD packet;
  WORD buttons;
  BYTE lt, rt;
  SHORT lx, ly, rx, ry;
};
struct XCaps {
  BYTE type, sub_type;
  WORD flags;
  BYTE pad[16];  // XINPUT_GAMEPAD + XINPUT_VIBRATION; not read
};
using GetStateFn = DWORD(WINAPI*)(DWORD, XState*);
using GetCapsFn = DWORD(WINAPI*)(DWORD, DWORD, XCaps*);

std::atomic<bool> g_stop{false};
HANDLE g_thread = nullptr;

DWORD WINAPI pad_watch(void*) {
  // The game links xinput1_3.dll; load the same one so the answers match what the game sees.
  HMODULE x = LoadLibraryW(L"xinput1_3.dll");
  if (!x) {
    CLOG_W("input: xinput1_3.dll not found (error %lu); pad log off", GetLastError());
    return 0;
  }
  auto get_state = reinterpret_cast<GetStateFn>(reinterpret_cast<void*>(GetProcAddress(x, "XInputGetState")));
  auto get_caps = reinterpret_cast<GetCapsFn>(reinterpret_cast<void*>(GetProcAddress(x, "XInputGetCapabilities")));
  if (!get_state) return 0;
  bool was[4] = {};
  bool first = true;
  while (!g_stop.load()) {
    for (DWORD i = 0; i < 4; ++i) {
      XState st{};
      bool now = get_state(i, &st) == ERROR_SUCCESS;
      if (now != was[i] || (first && now)) {
        if (now) {
          XCaps c{};
          int sub = -1;
          if (get_caps && get_caps(i, 0, &c) == ERROR_SUCCESS) sub = c.sub_type;
          CLOG_I("input: XInput pad %lu %s (subtype %d)", i + 1, first ? "present at start" : "connected", sub);
        } else {
          CLOG_I("input: XInput pad %lu disconnected", i + 1);
        }
        was[i] = now;
      }
    }
    if (first) {
      if (!was[0] && !was[1] && !was[2] && !was[3]) CLOG_I("input: no XInput pad at start");
      first = false;
    }
    // Polling an empty XInput slot is slow-ish; once a second matches the game's own module.
    for (int t = 0; t < 10 && !g_stop.load(); ++t) Sleep(100);
  }
  return 0;
}

}  // namespace

void input_install() {
  if (g_cfg.input_hot_swap) enable_hot_swap();
  if (g_cfg.input_log_pads) g_thread = CreateThread(nullptr, 0, pad_watch, nullptr, 0, nullptr);
}

void input_stop() {
  g_stop.store(true);
  // No wait: this runs under the loader lock at process exit.
  if (g_thread) CloseHandle(g_thread);
  g_thread = nullptr;
}

}  // namespace acrc
