// acr-client injector: a dinput8.dll proxy that, inside ACRMP.exe,
//   * answers the Orbit (ubiorbitapi_r2_loader.dll) and Uplay R1 calls itself: login details from
//     acr-client.ini, multiplayer saves in a local folder, no launcher needed;
//   * sends onlineconfigservice.ubi.com (and any other configured host) to our server;
//   * applies small compatibility fixes.
// Everything else (DirectInput8Create, ...) is forwarded to the system dinput8.dll.
#include <windows.h>
#include <string>
#include "../common/log.h"
#include "bot_test.h"
#include "crash_log.h"
#include "probe.h"
#include "console.h"
#include "../common/text.h"
#include "breakers.h"
#include "config.h"
#include "input.h"
#include "net_redirect.h"
#include "offline.h"
#include "pb_bots.h"
#include "menu_page.h"
#include "profile.h"
#include "orbit_api.h"
#include "../common/version.h"

namespace acrc {
namespace uplay { int install(HMODULE game); }

namespace {
bool is_target_process() {
  std::wstring exe = file_name([] {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, n);
  }());
  for (const auto& e : g_cfg.executables)
    if (_wcsicmp(e.c_str(), exe.c_str()) == 0) return true;
  return false;
}

void apply_cpu_affinity() {
  DWORD_PTR proc = 0, sys = 0;
  if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) return;
  DWORD_PTR want = proc & ~static_cast<DWORD_PTR>(1);
  if (want == 0) return;  // single core: nothing to do
  if (SetProcessAffinityMask(GetCurrentProcess(), want)) CLOG_I("cpu affinity: CPU 0 excluded");
}

void init(HMODULE self) {
  g_game_dir = module_dir(nullptr);
  std::wstring ini = module_dir(self) + L"acr-client.ini";
  bool have_ini = g_cfg.load(ini);
  if (!is_target_process()) return;
  if (g_cfg.log) {
    std::wstring log = g_cfg.log_file;
    if (log.size() < 2 || log[1] != L':') log = g_game_dir + log;
    log_open(log, "acr-client injector " ACR_CLIENT_VERSION);
  }
  if (!have_ini) CLOG_W("acr-client.ini not found next to dinput8.dll; using defaults (server 127.0.0.1)");
  CLOG_I("game folder: %s", narrow(g_game_dir).c_str());
  HMODULE game = GetModuleHandleW(nullptr);
  orbit::install(game);
  uplay::install(game);
  offline_begin();
  install_hostname_redirect(game);
  if (g_cfg.cpu_affinity) apply_cpu_affinity();
  input_install();
  if (g_cfg.pb_skip_bots) pb_bots_install();
  const bool research = g_cfg.console || !g_cfg.autorun.empty() || !g_cfg.net_log.empty() ||
                        !g_cfg.peer_log.empty() || !g_cfg.anim_log.empty();
  if (g_cfg.bot_test || g_cfg.probe || research) crash_log_install();
  if (g_cfg.bot_test) bot_test_install();
  if (g_cfg.probe) probe_install();
  if (g_cfg.profile_sync) {
    profile_install();
    breakers_install();
    if (g_cfg.menu_page) menu_page_install();
  }
  if (research) console_install();  // the TCP console itself only listens with Console=1
  CLOG_I("initialization complete");
}
}  // namespace
}  // namespace acrc

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(inst);
    acrc::init(inst);
  } else if (reason == DLL_PROCESS_DETACH) {
    acrc::input_stop();
    acrc::offline_stop();
    acrc::log_close();
  }
  return TRUE;
}
