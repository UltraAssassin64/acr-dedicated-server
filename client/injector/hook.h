#pragma once
// Entry hooks for ACRMP.exe v1.03. A hook runs callbacks when the game enters a function, then
// lets the original function run unchanged. Several callbacks can share one hooked function.
#include <cstdint>

namespace acrc {

// regs: [0]=eflags [1]=edi [2]=esi [3]=ebp [4]=esp at entry (points at the return address)
//       [5]=ebx [6]=edx [7]=ecx [8]=eax
using HookCallback = void (*)(void* ctx, const uint32_t* regs);

struct HookSite {
  const char* name;
  uint32_t addr;              // at the exe's preferred base 0x400000
  unsigned steal;             // whole instructions to move into the stub (no relative branches)
  unsigned char orig[12];     // expected original bytes at the preferred base
  int reloc;                  // offset of an absolute address inside orig[] (-1 = none)
};

// Real load address minus 0x400000. The exe is built with ASLR.
uint32_t game_delta();
// Converts a preferred-base address to the running one.
inline uint32_t game_addr(uint32_t preferred) { return preferred + game_delta(); }
// Converts a running code address back to the preferred base (for logs); others pass through.
uint32_t game_unrelocate(uint32_t v);
bool game_code_address(uint32_t running);

// Bytes readable from p to the end of its memory region (0 if unreadable). Unlike IsBadReadPtr
// this never touches the memory, so it raises no exceptions (which our crash log would record).
uint32_t readable_bytes(const void* p);

// True if v is in game code right after a call instruction (a likely return address).
bool looks_like_return(uint32_t v);

// Installs (or reuses) the hook at site and adds the callback. False if the bytes don't match.
bool hook_add(const HookSite& site, HookCallback cb, void* ctx);

}  // namespace acrc
