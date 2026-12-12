// See hook.h. Each hooked function gets a small generated stub: pushad/pushfd, call
// hook_dispatch(index, regs), popfd/popad, the moved original instructions, jmp back.
#include "hook.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "../common/log.h"

namespace acrc {
namespace {

const uint32_t kPreferredBase = 0x00400000;
const uint32_t kTextBegin = 0x00401000, kTextEnd = 0x02ab7000;

struct Hook {
  uint32_t addr = 0;
  int ncb = 0;
  HookCallback cb[4] = {};
  void* ctx[4] = {};
};
const int kMaxHooks = 64;
Hook g_hooks[kMaxHooks];
int g_nhooks = 0;
CRITICAL_SECTION g_lock;
bool g_lock_ready = false;

extern "C" void __cdecl hook_dispatch(int index, const uint32_t* regs) {
  Hook& h = g_hooks[index];
  for (int i = 0; i < h.ncb; ++i) h.cb[i](h.ctx[i], regs);
}

bool patch(const HookSite& site, int index) {
  unsigned char* target = reinterpret_cast<unsigned char*>(game_addr(site.addr));
  unsigned char want[sizeof site.orig];
  memcpy(want, site.orig, sizeof want);
  if (site.reloc >= 0) {
    uint32_t abs;
    memcpy(&abs, want + site.reloc, 4);
    abs += game_delta();
    memcpy(want + site.reloc, &abs, 4);
  }
  if (readable_bytes(target) < site.steal || memcmp(target, want, site.steal) != 0) {
    char got[3 * 12 + 1] = "";
    if (readable_bytes(target) >= site.steal)
      for (unsigned i = 0; i < site.steal; ++i) snprintf(got + 3 * i, 4, "%02x ", target[i]);
    CLOG_W("hook: %s at %08x does not match v1.03 (found %s), skipped", site.name, site.addr, got);
    return false;
  }
  unsigned char* stub = static_cast<unsigned char*>(
      VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  if (!stub) return false;
  unsigned char* p = stub;
  *p++ = 0x60;                                      // pushad
  *p++ = 0x9c;                                      // pushfd
  *p++ = 0x54;                                      // push esp
  *p++ = 0x68; memcpy(p, &index, 4); p += 4;        // push index
  *p++ = 0xe8;                                      // call hook_dispatch
  int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hook_dispatch) - reinterpret_cast<uintptr_t>(p + 4));
  memcpy(p, &rel, 4); p += 4;
  *p++ = 0x83; *p++ = 0xc4; *p++ = 0x08;            // add esp, 8
  *p++ = 0x9d;                                      // popfd
  *p++ = 0x61;                                      // popad
  memcpy(p, target, site.steal); p += site.steal;   // moved original instructions
  *p++ = 0xe9;                                      // jmp back
  rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(target + site.steal) - reinterpret_cast<uintptr_t>(p + 4));
  memcpy(p, &rel, 4); p += 4;
  FlushInstructionCache(GetCurrentProcess(), stub, p - stub);

  DWORD old;
  if (!VirtualProtect(target, site.steal, PAGE_EXECUTE_READWRITE, &old)) return false;
  target[0] = 0xe9;
  rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(stub) - reinterpret_cast<uintptr_t>(target + 5));
  memcpy(target + 1, &rel, 4);
  for (unsigned i = 5; i < site.steal; ++i) target[i] = 0x90;
  VirtualProtect(target, site.steal, old, &old);
  FlushInstructionCache(GetCurrentProcess(), target, site.steal);
  return true;
}

}  // namespace

uint32_t game_delta() {
  static uint32_t delta = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))) - kPreferredBase;
  return delta;
}

bool game_code_address(uint32_t v) { return v >= kTextBegin + game_delta() && v < kTextEnd + game_delta(); }
uint32_t game_unrelocate(uint32_t v) { return game_code_address(v) ? v - game_delta() : v; }

bool looks_like_return(uint32_t v) {
  if (!game_code_address(v)) return false;
  const unsigned char* p = reinterpret_cast<const unsigned char*>(v);
  if (p[-5] == 0xe8) return true;                                 // call rel32
  if (p[-2] == 0xff && ((p[-1] >> 3) & 7) == 2) return true;      // call reg / [reg]
  if (p[-3] == 0xff && ((p[-2] >> 3) & 7) == 2) return true;      // call [reg+d8]
  if (p[-6] == 0xff && ((p[-5] >> 3) & 7) == 2) return true;      // call [reg+d32] / [abs]
  if (p[-7] == 0xff && ((p[-6] >> 3) & 7) == 2) return true;      // call [sib+d32]
  return false;
}

uint32_t readable_bytes(const void* p) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return 0;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
  const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                         PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  if (!(mbi.Protect & readable)) return 0;
  return static_cast<uint32_t>(static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize - static_cast<const char*>(p));
}

bool hook_add(const HookSite& site, HookCallback cb, void* ctx) {
  if (!g_lock_ready) {
    InitializeCriticalSection(&g_lock);
    g_lock_ready = true;
  }
  EnterCriticalSection(&g_lock);
  bool ok = false;
  int index = -1;
  for (int i = 0; i < g_nhooks; ++i)
    if (g_hooks[i].addr == site.addr) index = i;
  if (index < 0 && g_nhooks < kMaxHooks && patch(site, g_nhooks)) {
    index = g_nhooks++;
    g_hooks[index].addr = site.addr;
  }
  if (index >= 0 && g_hooks[index].ncb < 4) {
    Hook& h = g_hooks[index];
    h.cb[h.ncb] = cb;
    h.ctx[h.ncb] = ctx;
    ++h.ncb;
    ok = true;
  }
  LeaveCriticalSection(&g_lock);
  return ok;
}

}  // namespace acrc
