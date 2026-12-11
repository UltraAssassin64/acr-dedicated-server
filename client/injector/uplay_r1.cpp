// The three uplay_r1_loader.dll functions ACRMP.exe imports (all __cdecl; the game checks the
// return value of UPLAY_Init and UPLAY_ACH_Write for non-zero).
#include <windows.h>
#include "../common/log.h"
#include "iat.h"

namespace acrc::uplay {
namespace {
int __cdecl UPLAY_Init() {
  CLOG_I("UPLAY_Init");
  return 1;
}
int __cdecl UPLAY_Quit() {
  CLOG_I("UPLAY_Quit");
  return 1;
}
int __cdecl UPLAY_ACH_Write(unsigned achievement) {
  CLOG_I("UPLAY_ACH_Write(%u)", achievement);
  return 1;
}
}  // namespace

int install(HMODULE game) {
  int n = 0;
  n += patch_import(game, "uplay_r1_loader.dll", "UPLAY_Init", reinterpret_cast<void*>(&UPLAY_Init));
  n += patch_import(game, "uplay_r1_loader.dll", "UPLAY_Quit", reinterpret_cast<void*>(&UPLAY_Quit));
  n += patch_import(game, "uplay_r1_loader.dll", "UPLAY_ACH_Write", reinterpret_cast<void*>(&UPLAY_ACH_Write));
  CLOG_I("uplay: %d of 3 imports redirected", n);
  return n;
}
}  // namespace acrc::uplay
