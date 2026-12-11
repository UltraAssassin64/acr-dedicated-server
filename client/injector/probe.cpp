// See probe.h. Each hook is an entry-only detour: a small generated stub saves the registers,
// calls log_call(), restores them, runs the copied original bytes and jumps back.
#include "probe.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../common/log.h"

namespace acrc {
namespace {

struct Target {
  const char* name;
  uint32_t addr;
  unsigned steal;            // whole instructions, no relative jumps or calls
  unsigned char orig[12];    // expected bytes (only the first `steal` are copied)
  unsigned args;             // stack arguments to log
};

// Addresses are ACRMP.exe v1.03 (sha256 a3e6d2bf...). Findings: re/platform-comparison.md.
const Target kTargets[] = {
    {"LocalPlayerCreateEvent", 0x005a32e0, 9, {0x55, 0x8b, 0xec, 0x81, 0xec, 0x0c, 0x01, 0x00, 0x00}, 1},
    {"NetPlayer.Factory", 0x00d61090, 8, {0x55, 0x8b, 0xec, 0xa1, 0xd8, 0x5a, 0x79, 0x02}, 1},
    {"OnlinePlayer.Factory", 0x006cf1b0, 8, {0x55, 0x8b, 0xec, 0xa1, 0xd8, 0x5a, 0x79, 0x02}, 1},
    {"NetGenericNPC.Factory", 0x009dbf90, 8, {0x55, 0x8b, 0xec, 0xa1, 0xd8, 0x5a, 0x79, 0x02}, 1},
    {"NetPlayer.OnCreated", 0x00d14450, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x10}, 0},
    {"GameMode.AddPlayer", 0x00e5d690, 6, {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08}, 1},
    {"Team.WantToSelect", 0x006da510, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, 3},
    {"Skin.WantToSelect", 0x006d96a0, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x64}, 2},
};

std::atomic<int> g_lines{0};
const int kMaxLines = 3000;

bool in_text(uint32_t v) { return v >= 0x00401000 && v < 0x02ab7000; }

// True if the bytes before `ret` look like a call instruction that returns to it.
bool after_call(uint32_t ret) {
  // Only called for addresses inside the exe's code section, which is always mapped.
  const unsigned char* p = reinterpret_cast<const unsigned char*>(ret);
  if (p[-5] == 0xe8) return true;                                 // call rel32
  if (p[-2] == 0xff && ((p[-1] >> 3) & 7) == 2) return true;      // call reg / [reg]
  if (p[-3] == 0xff && ((p[-2] >> 3) & 7) == 2) return true;      // call [reg+d8]
  if (p[-6] == 0xff && ((p[-5] >> 3) & 7) == 2) return true;      // call [reg+d32] / [abs]
  if (p[-7] == 0xff && ((p[-6] >> 3) & 7) == 2) return true;      // call [sib+d32]
  return false;
}

// regs: [0]=eflags [1]=edi [2]=esi [3]=ebp [4]=esp at entry [5]=ebx [6]=edx [7]=ecx [8]=eax
extern "C" void __cdecl probe_log_call(int id, const uint32_t* regs) {
  if (g_lines.fetch_add(1) >= kMaxLines) return;
  if (IsBadReadPtr(reinterpret_cast<const void*>(regs[4]), 4 * 8)) return;
  const Target& t = kTargets[id];
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  char buf[512];
  int n = snprintf(buf, sizeof buf, "probe %s tid=%lu ecx=%08x ret=%08x args=", t.name,
                   GetCurrentThreadId(), regs[7], sp[0]);
  for (unsigned i = 0; i < t.args && n < (int)sizeof buf - 12; ++i) n += snprintf(buf + n, sizeof buf - n, "%08x ", sp[1 + i]);
  n += snprintf(buf + n, sizeof buf - n, "stack=");
  int found = 0;
  const int kWords = 256;
  if (IsBadReadPtr(sp, kWords * 4)) return;
  for (int i = 1; i < kWords && found < 10 && n < (int)sizeof buf - 12; ++i) {
    uint32_t v = sp[i];
    if (in_text(v) && after_call(v)) {
      n += snprintf(buf + n, sizeof buf - n, "%08x ", v);
      ++found;
    }
  }
  CLOG_I("%s", buf);
}

bool install_one(int id) {
  const Target& t = kTargets[id];
  unsigned char* target = reinterpret_cast<unsigned char*>(t.addr);
  if (IsBadReadPtr(target, t.steal) || memcmp(target, t.orig, t.steal) != 0) {
    CLOG_W("probe: %s at %08x does not match v1.03, skipped", t.name, t.addr);
    return false;
  }
  unsigned char* stub = static_cast<unsigned char*>(
      VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  if (!stub) return false;
  unsigned char* p = stub;
  *p++ = 0x60;                                   // pushad
  *p++ = 0x9c;                                   // pushfd
  *p++ = 0x54;                                   // push esp
  *p++ = 0x68; memcpy(p, &id, 4); p += 4;        // push id
  *p++ = 0xe8;                                   // call probe_log_call
  int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&probe_log_call) - reinterpret_cast<uintptr_t>(p + 4));
  memcpy(p, &rel, 4); p += 4;
  *p++ = 0x83; *p++ = 0xc4; *p++ = 0x08;         // add esp, 8
  *p++ = 0x9d;                                   // popfd
  *p++ = 0x61;                                   // popad
  memcpy(p, target, t.steal); p += t.steal;      // original instructions
  *p++ = 0xe9;                                   // jmp back
  rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(target + t.steal) - reinterpret_cast<uintptr_t>(p + 4));
  memcpy(p, &rel, 4); p += 4;
  FlushInstructionCache(GetCurrentProcess(), stub, p - stub);

  DWORD old;
  if (!VirtualProtect(target, t.steal, PAGE_EXECUTE_READWRITE, &old)) return false;
  target[0] = 0xe9;
  rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(stub) - reinterpret_cast<uintptr_t>(target + 5));
  memcpy(target + 1, &rel, 4);
  for (unsigned i = 5; i < t.steal; ++i) target[i] = 0x90;
  VirtualProtect(target, t.steal, old, &old);
  FlushInstructionCache(GetCurrentProcess(), target, t.steal);
  return true;
}

}  // namespace

void probe_install() {
  int ok = 0;
  for (int i = 0; i < (int)(sizeof kTargets / sizeof kTargets[0]); ++i) ok += install_one(i) ? 1 : 0;
  CLOG_I("probe: %d hooks installed (research logging, [Debug] Probe=1)", ok);
}

}  // namespace acrc
