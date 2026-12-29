// Research console: a line-based TCP command interface on 127.0.0.1 for poking the running game
// (read/write memory, call game functions, add logging hooks, find live objects). Off by default;
// enabled with [Debug] Console=1. Only for offline play or our own server: it changes game memory.
//
// Addresses: hex number = running address; @hex = address at the exe's preferred base 0x400000
// (relocated for ASLR); $ = last call result; [expr] = dword at expr; a+b / a-b. Example:
//   d [[@26b52a8]+938] 8
#include "console.h"

#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

#include <algorithm>
#include <atomic>
#include <csetjmp>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

#include "../common/log.h"
#include "../common/text.h"
#include "config.h"
#include "game_sites.h"
#include "hook.h"
#include "bots/navgraph.h"
#include "peerlog.h"
#include "animlog.h"
#include "profile.h"

namespace acrc {
namespace {

// ---- guarded execution: a fault inside a console command returns an error instead of crashing ----
thread_local jmp_buf* t_guard = nullptr;
thread_local uint32_t t_fault_eip = 0, t_fault_addr = 0;

LONG CALLBACK guard_handler(EXCEPTION_POINTERS* ep) {
  if (!t_guard) return EXCEPTION_CONTINUE_SEARCH;
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
      code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_PRIV_INSTRUCTION)
    return EXCEPTION_CONTINUE_SEARCH;
  t_fault_eip = static_cast<uint32_t>(ep->ContextRecord->Eip);
  t_fault_addr = ep->ExceptionRecord->NumberParameters > 1
                     ? static_cast<uint32_t>(ep->ExceptionRecord->ExceptionInformation[1]) : 0;
  jmp_buf* g = t_guard;
  t_guard = nullptr;
  longjmp(*g, 1);
}

// ---- output buffer for one command ----
struct Out {
  std::string s;
  void f(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    s += buf;
  }
};

uint32_t g_last = 0;

bool readable(uint32_t a, uint32_t n) { return readable_bytes(reinterpret_cast<const void*>(a)) >= n; }

// Annotates a dword: game code -> @preferred, readable pointer -> "ptr".
std::string note(uint32_t v) {
  char b[48] = "";
  if (game_code_address(v)) snprintf(b, sizeof b, " @%x", game_unrelocate(v));
  else if (v >= game_delta() + 0x2ab7000 && v < game_delta() + 0x2f00000) snprintf(b, sizeof b, " @%x(data)", v - game_delta());
  return b;
}

// ---- expression parser ----
struct Parser {
  const char* p;
  bool ok = true;
  void ws() { while (*p == ' ' || *p == '\t') ++p; }
  uint32_t hexnum() {
    char* e;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    unsigned long v = strtoul(p, &e, 16);
    if (e == p) ok = false;
    p = e;
    return static_cast<uint32_t>(v);
  }
  uint32_t term() {
    ws();
    if (*p == '@') { ++p; return hexnum() + game_delta(); }
    if (*p == '$') { ++p; return g_last; }
    if (*p == '[') {
      ++p;
      uint32_t a = expr();
      ws();
      if (*p == ']') ++p; else ok = false;
      if (!readable(a, 4)) { ok = false; return 0; }
      return *reinterpret_cast<const uint32_t*>(a);
    }
    if (*p == '-') { ++p; return 0u - term(); }
    return hexnum();
  }
  uint32_t expr() {
    uint32_t v = term();
    for (;;) {
      ws();
      if (*p == '+') { ++p; v += term(); }
      else if (*p == '-') { ++p; v -= term(); }
      else return v;
    }
  }
};

std::vector<std::string> split(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  int depth = 0;
  bool quoted = false;  // "a path with spaces" is one argument
  for (char c : line) {
    if (c == '"') { quoted = !quoted; continue; }
    if (c == '[') ++depth;
    if (c == ']') --depth;
    if ((c == ' ' || c == '\t') && depth == 0 && !quoted) {
      if (!cur.empty()) out.push_back(cur), cur.clear();
    } else cur += c;
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

bool eval(const std::string& s, uint32_t& v, Out& o) {
  Parser ps{s.c_str()};
  v = ps.expr();
  ps.ws();
  if (!ps.ok || *ps.p) { o.f("error: bad address or value '%s'\n", s.c_str()); return false; }
  return true;
}

// ---- calls ----
struct CallReq {
  int conv = 0;  // 0 cdecl, 1 stdcall, 2 thiscall
  uint32_t fn = 0, ecx = 0;
  uint32_t args[12] = {};
  int nargs = 0;
  uint32_t result = 0;
  bool faulted = false;
  uint32_t fault_eip = 0, fault_addr = 0;
};

uint32_t do_call_raw(const CallReq& r) {
  typedef uint32_t(__cdecl * C12)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                  uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
  const uint32_t* a = r.args;
  if (r.conv == 0) {
    // cdecl: extra zero args are harmless, the caller cleans the stack
    return reinterpret_cast<C12>(r.fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
  }
  // stdcall/thiscall: the callee pops exactly nargs, so build the call by hand
  uint32_t res = 0, fn = r.fn, self = r.ecx, n = static_cast<uint32_t>(r.nargs);
  const uint32_t* args = a;
#if defined(_MSC_VER)
  __asm {
    mov esi, args
    mov edi, n
    mov ebx, esp
  push_loop:
    test edi, edi
    jz do_it
    dec edi
    push dword ptr [esi + edi * 4]
    jmp push_loop
  do_it:
    mov ecx, self
    call fn
    mov esp, ebx
    mov res, eax
  }
#else
  __asm__ __volatile__(
      "mov %%esp, %%ebx\n\t"
      "1:\n\t"
      "test %%edi, %%edi\n\t"
      "jz 2f\n\t"
      "dec %%edi\n\t"
      "pushl (%%esi,%%edi,4)\n\t"
      "jmp 1b\n\t"
      "2:\n\t"
      "call *%%edx\n\t"
      "mov %%ebx, %%esp\n\t"
      : "=a"(res), "+S"(args), "+D"(n), "+c"(self), "+d"(fn)
      :
      : "ebx", "memory", "cc");
#endif
  return res;
}

void do_call(CallReq& r) {
  jmp_buf jb;
  if (setjmp(jb) == 0) {
    t_guard = &jb;
    r.result = do_call_raw(r);
    t_guard = nullptr;
  } else {
    r.faulted = true;
    r.fault_eip = t_fault_eip;
    r.fault_addr = t_fault_addr;
  }
}

// game-thread queue (served from the GameMode.Update hook, i.e. while a match runs)
CRITICAL_SECTION g_qlock;
CallReq* g_pending = nullptr;
HANDLE g_done = nullptr;
std::atomic<uint32_t> g_frames{0};

void vpad_restore();
void bot_tick();
void bb_tick();

void on_frame(void*, const uint32_t*) {
  g_frames.fetch_add(1);
  vpad_restore();
  bb_tick();
  bot_tick();
  EnterCriticalSection(&g_qlock);
  CallReq* r = g_pending;
  g_pending = nullptr;
  LeaveCriticalSection(&g_qlock);
  if (r) {
    do_call(*r);
    SetEvent(g_done);
  }
}

// ---- dynamic logging hooks ----
struct DynHook {
  char name[32];
  HookSite site;
  std::atomic<uint32_t> count{0};
  std::atomic<bool> on{true};
  int nargs = 4;
  int dump_src = -1;      // hdump: -1 off, 0..11 = stack arg index, 12 = ecx; the record keeps bytes at that pointer
  uint32_t dump_off = 0;  // optional: dump at [src]+off... (0 = at src itself)
  uint32_t dump_len = 0;  // up to 64
};
const int kMaxDyn = 24;
DynHook g_dyn[kMaxDyn];
int g_ndyn = 0;

struct Rec {
  uint32_t seq, hook, ret, ecx, edx, args[12], tid, callers[3], ms;
  uint8_t dlen;
  uint8_t dump[64];
};
const int kRing = 4096;
Rec g_ring[kRing];
std::atomic<uint32_t> g_seq{0};

// ---- game message names: every message descriptor is registered with its name by @14b5ed0(owner, desc, name) ----
struct MsgName {
  uint32_t desc, owner;
  const char* name;
};
const int kMaxNames = 512;
MsgName g_names[kMaxNames];
std::atomic<int> g_nnames{0};
const char* msg_name(uint32_t desc) {
  int n = g_nnames.load();
  for (int i = 0; i < n; ++i)
    if (g_names[i].desc == desc) return g_names[i].name;
  return nullptr;
}
void on_msgreg(void*, const uint32_t* regs) {
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  uint32_t owner = sp[1], desc = sp[2], name = sp[3];
  if (!desc || !name || readable_bytes(reinterpret_cast<const void*>(name)) < 2) return;
  int n = g_nnames.load();
  for (int i = 0; i < n; ++i)
    if (g_names[i].desc == desc) { g_names[i].owner = owner; return; }
  if (n >= kMaxNames) return;
  g_names[n] = {desc, owner, reinterpret_cast<const char*>(name)};  // names are static strings in .rdata
  g_nnames.store(n + 1);
}
int g_recv_tag = -1;  // index of the pseudo hook "recv" in g_dyn (delivered messages)
int g_send_tag = -1;  // index of the "netsend" hook (@1502790) set up by netlog
bool nr_skipped(uint32_t desc);


// ---- virtual pad: one character task reads its own stick/buttons from the shared pad Q ----
// vpad bind <hook name> <task> <Q>: around calls of that hook whose ecx == task, Q's axes
// (+230..+24f) and buttons (+20..+36) are swapped for the virtual values; the player's are put
// back at the next call of that hook or the next game frame.
struct VPad {
  DynHook* hook = nullptr;
  uint32_t task = 0, q = 0;
  float axes[8] = {};
  uint8_t btn[0x17] = {};
  bool swapped = false;
  uint8_t save_axes[0x20], save_btn[0x17];
  std::atomic<uint32_t> uses{0};
};
VPad g_vp;

void vpad_restore() {
  if (!g_vp.swapped) return;
  memcpy(reinterpret_cast<void*>(g_vp.q + 0x230), g_vp.save_axes, 0x20);
  memcpy(reinterpret_cast<void*>(g_vp.q + 0x20), g_vp.save_btn, 0x17);
  g_vp.swapped = false;
}

void vpad_on_call(uint32_t ecx) {
  if (!g_vp.q) return;
  vpad_restore();
  if (ecx != g_vp.task) return;
  memcpy(g_vp.save_axes, reinterpret_cast<void*>(g_vp.q + 0x230), 0x20);
  memcpy(g_vp.save_btn, reinterpret_cast<void*>(g_vp.q + 0x20), 0x17);
  memcpy(reinterpret_cast<void*>(g_vp.q + 0x230), g_vp.axes, 0x20);
  memcpy(reinterpret_cast<void*>(g_vp.q + 0x20), g_vp.btn, 0x17);
  g_vp.swapped = true;
  g_vp.uses++;
}

void on_dyn(void* ctx, const uint32_t* regs) {
  DynHook* h = static_cast<DynHook*>(ctx);
  h->count.fetch_add(1);
  if (h == g_vp.hook) vpad_on_call(regs[7]);
  if (!h->on.load(std::memory_order_relaxed)) return;
  if (static_cast<int>(h - g_dyn) == g_send_tag && nr_skipped(reinterpret_cast<const uint32_t*>(regs[4])[2])) return;
  uint32_t s = g_seq.fetch_add(1);
  Rec& r = g_ring[s % kRing];
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  r.hook = static_cast<uint32_t>(h - g_dyn);
  r.ret = sp[0];
  r.ecx = regs[7];
  r.edx = regs[6];
  uint32_t nst = readable_bytes(sp) / 4;
  for (int i = 0; i < 12; ++i) r.args[i] = 1u + i < nst ? sp[1 + i] : 0;
  r.tid = GetCurrentThreadId();
  r.ms = GetTickCount();
  r.dlen = 0;
  if (h->dump_src >= 0 && h->dump_len) {
    uint32_t p = h->dump_src == 12 ? regs[7] : r.args[h->dump_src];
    if (h->dump_off && readable(p, 4)) p = *reinterpret_cast<const uint32_t*>(p) + h->dump_off - 1;
    uint32_t n = h->dump_len > 64 ? 64 : h->dump_len;
    if (p && readable_bytes(reinterpret_cast<const void*>(p)) >= n) {
      memcpy(r.dump, reinterpret_cast<const void*>(p), n);
      r.dlen = static_cast<uint8_t>(n);
    }
  }
  // the next few likely return addresses further up the stack (callers of the caller)
  int found = 0;
  uint32_t avail = readable_bytes(sp) / 4;
  for (uint32_t i = 1; i < avail && i < 96 && found < 3; ++i)
    if (looks_like_return(sp[i])) r.callers[found++] = sp[i];
  for (; found < 3; ++found) r.callers[found] = 0;
  r.seq = s + 1;
}

// ---- commands ----
void cmd_dump(const std::vector<std::string>& a, Out& o, bool dwords) {
  uint32_t addr, n = dwords ? 16 : 64;
  if (a.size() < 2 || !eval(a[1], addr, o)) return;
  if (a.size() > 2 && !eval(a[2], n, o)) return;
  if (n > 4096) n = 4096;
  uint32_t can = readable_bytes(reinterpret_cast<const void*>(addr));
  if (dwords) {
    if (can / 4 < n) n = can / 4;
    if (!n) { o.f("error: %08x not readable\n", addr); return; }
    const uint32_t* p = reinterpret_cast<const uint32_t*>(addr);
    for (uint32_t i = 0; i < n; ++i) o.f("+%03x %08x%s\n", i * 4, p[i], note(p[i]).c_str());
  } else {
    if (can < n) n = can;
    if (!n) { o.f("error: %08x not readable\n", addr); return; }
    const unsigned char* p = reinterpret_cast<const unsigned char*>(addr);
    for (uint32_t i = 0; i < n; i += 16) {
      o.f("%08x ", addr + i);
      for (uint32_t j = 0; j < 16; ++j) i + j < n ? o.f("%02x ", p[i + j]) : o.f("   ");
      o.f(" ");
      for (uint32_t j = 0; j < 16 && i + j < n; ++j) o.f("%c", p[i + j] >= 32 && p[i + j] < 127 ? p[i + j] : '.');
      o.f("\n");
    }
  }
}

void cmd_write(const std::vector<std::string>& a, Out& o) {
  uint32_t addr;
  if (a.size() < 3 || !eval(a[1], addr, o)) { o.f("usage: w <addr> <hex bytes>\n"); return; }
  std::vector<unsigned char> b;
  for (size_t i = 2; i < a.size(); ++i)
    for (size_t j = 0; j + 1 < a[i].size(); j += 2) b.push_back(static_cast<unsigned char>(strtoul(a[i].substr(j, 2).c_str(), nullptr, 16)));
  if (!readable(addr, static_cast<uint32_t>(b.size()))) { o.f("error: not mapped\n"); return; }
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(addr), b.size(), PAGE_EXECUTE_READWRITE, &old);
  memcpy(reinterpret_cast<void*>(addr), b.data(), b.size());
  VirtualProtect(reinterpret_cast<void*>(addr), b.size(), old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), b.size());
  o.f("wrote %u bytes\n", static_cast<unsigned>(b.size()));
}

void cmd_wd(const std::vector<std::string>& a, Out& o) {
  uint32_t addr, v;
  if (a.size() < 3 || !eval(a[1], addr, o) || !eval(a[2], v, o)) { o.f("usage: wd <addr> <dword>\n"); return; }
  if (!readable(addr, 4)) { o.f("error: not mapped\n"); return; }
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(addr), 4, PAGE_EXECUTE_READWRITE, &old);
  *reinterpret_cast<uint32_t*>(addr) = v;
  VirtualProtect(reinterpret_cast<void*>(addr), 4, old, &old);
  o.f("ok\n");
}

void cmd_wf(const std::vector<std::string>& a, Out& o) {
  uint32_t addr;
  if (a.size() < 3 || !eval(a[1], addr, o)) { o.f("usage: wf <addr> <float>...\n"); return; }
  for (size_t i = 2; i < a.size(); ++i, addr += 4) {
    if (!readable(addr, 4)) { o.f("error: not mapped\n"); return; }
    float f = strtof(a[i].c_str(), nullptr);
    memcpy(reinterpret_cast<void*>(addr), &f, 4);
  }
  o.f("ok\n");
}

void cmd_floats(const std::vector<std::string>& a, Out& o) {
  uint32_t addr, n = 4;
  if (a.size() < 2 || !eval(a[1], addr, o)) return;
  if (a.size() > 2 && !eval(a[2], n, o)) return;
  if (n > 256) n = 256;
  if (!readable(addr, n * 4)) { o.f("error: not readable\n"); return; }
  const float* f = reinterpret_cast<const float*>(addr);
  for (uint32_t i = 0; i < n; ++i) o.f("+%03x %g\n", i * 4, f[i]);
}

void cmd_call(const std::vector<std::string>& a, Out& o) {
  // call [now] cdecl|std|this <fn> [ecx] args...
  size_t i = 1;
  bool now = false;
  if (i < a.size() && a[i] == "now") now = true, ++i;
  if (i + 1 >= a.size()) { o.f("usage: call [now] cdecl|std|this <fn> [ecx (this only)] args...\n"); return; }
  CallReq r;
  const std::string& c = a[i++];
  r.conv = c == "cdecl" ? 0 : c == "std" ? 1 : c == "this" ? 2 : -1;
  if (r.conv < 0) { o.f("error: convention must be cdecl, std or this\n"); return; }
  if (!eval(a[i++], r.fn, o)) return;
  if (r.conv == 2) {
    if (i >= a.size()) { o.f("error: thiscall needs ecx\n"); return; }
    if (!eval(a[i++], r.ecx, o)) return;
  }
  for (; i < a.size() && r.nargs < 12; ++i) {
    uint32_t v;
    if (a[i].size() > 2 && a[i][0] == 'f' && a[i][1] == ':') {
      float f = strtof(a[i].c_str() + 2, nullptr);
      memcpy(&v, &f, 4);
    } else if (!eval(a[i], v, o)) return;
    r.args[r.nargs++] = v;
  }
  if (!game_code_address(r.fn)) { o.f("error: %08x is not game code\n", r.fn); return; }
  if (now) {
    do_call(r);
  } else {
    uint32_t f0 = g_frames.load();
    EnterCriticalSection(&g_qlock);
    g_pending = &r;
    ResetEvent(g_done);
    LeaveCriticalSection(&g_qlock);
    if (WaitForSingleObject(g_done, 3000) != WAIT_OBJECT_0) {
      EnterCriticalSection(&g_qlock);
      bool still = g_pending == &r;
      if (still) g_pending = nullptr;
      LeaveCriticalSection(&g_qlock);
      if (still) {
        o.f("error: no game frame ran in 3 s (frames %u); not in a match? use 'call now' to run on the console thread\n", f0);
        return;
      }
      WaitForSingleObject(g_done, INFINITE);
    }
  }
  if (r.faulted) {
    o.f("fault at %08x%s touching %08x\n", r.fault_eip, note(r.fault_eip).c_str(), r.fault_addr);
    return;
  }
  g_last = r.result;
  o.f("eax=%08x%s\n", r.result, note(r.result).c_str());
}

void cmd_alloc(const std::vector<std::string>& a, Out& o) {
  uint32_t n = 256;
  if (a.size() > 1 && !eval(a[1], n, o)) return;
  void* p = VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  g_last = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
  o.f("%08x\n", g_last);
}

void cmd_str(const std::vector<std::string>& a, Out& o) {
  uint32_t addr;
  if (a.size() < 2 || !eval(a[1], addr, o)) return;
  uint32_t can = readable_bytes(reinterpret_cast<const void*>(addr));
  std::string s;
  const char* p = reinterpret_cast<const char*>(addr);
  for (uint32_t i = 0; i < can && i < 512 && p[i]; ++i) s += p[i] >= 32 && p[i] < 127 ? p[i] : '.';
  o.f("\"%s\"\n", s.c_str());
}

// Scans private read/write memory for dwords equal to value (e.g. a vtable: finds live objects).
void cmd_scan(const std::vector<std::string>& a, Out& o) {
  uint32_t v, max = 32;
  if (a.size() < 2 || !eval(a[1], v, o)) { o.f("usage: scan <dword> [max]\n"); return; }
  if (a.size() > 2 && !eval(a[2], max, o)) return;
  uint32_t found = 0;
  MEMORY_BASIC_INFORMATION mbi;
  // Whole 32-bit space: ACRMP.exe is large-address-aware, so on 64-bit Windows its heap also
  // lives above 0x80000000 (e7xxxxxx..efxxxxxx pointers are real objects).
  for (uint64_t p = 0x10000; p < 0xffff0000ull && found < max;) {
    if (!VirtualQuery(reinterpret_cast<void*>(static_cast<uintptr_t>(p)), &mbi, sizeof mbi)) break;
    uint64_t next = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mbi.BaseAddress)) + mbi.RegionSize;
    if (next <= p) break;
    if (mbi.State == MEM_COMMIT && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_MAPPED) &&
        (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD)) {
      const uint32_t* w = static_cast<const uint32_t*>(mbi.BaseAddress);
      size_t n = mbi.RegionSize / 4;
      for (size_t i = 0; i < n && found < max; ++i)
        if (w[i] == v && &w[i] != &v) {
          o.f("%08x\n", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&w[i])));
          ++found;
        }
    }
    p = next;
  }
  o.f("%u found\n", found);
}

void cmd_hook(const std::vector<std::string>& a, Out& o) {
  uint32_t addr, steal;
  if (a.size() < 3 || !eval(a[1], addr, o) || !eval(a[2], steal, o)) { o.f("usage: hook <fn> <steal bytes 5..12> [name]\n"); return; }
  if (steal < 5 || steal > 12) { o.f("error: steal must be 5..12 whole instructions without relative jumps/calls\n"); return; }
  if (g_ndyn >= kMaxDyn) { o.f("error: too many hooks\n"); return; }
  const unsigned char* p = reinterpret_cast<const unsigned char*>(addr);
  if (!game_code_address(addr) || !readable(addr, steal)) { o.f("error: not game code\n"); return; }
  if (p[0] == 0xe8 || p[0] == 0xe9 || p[0] == 0xeb || (p[0] & 0xf0) == 0x70) { o.f("error: starts with a relative branch\n"); return; }
  DynHook& h = g_dyn[g_ndyn];
  snprintf(h.name, sizeof h.name, "%s", a.size() > 3 ? a[3].c_str() : "dyn");
  h.site.name = h.name;
  h.site.addr = addr - game_delta();
  h.site.steal = steal;
  memcpy(h.site.orig, p, steal);
  h.site.reloc = -1;
  if (!hook_add(h.site, &on_dyn, &h)) { o.f("error: hook failed\n"); return; }
  o.f("hook %d on @%x (%s)\n", g_ndyn, h.site.addr, h.name);
  ++g_ndyn;
}

void cmd_hooks(Out& o) {
  for (int i = 0; i < g_ndyn; ++i)
    o.f("%d @%x %s count=%u%s\n", i, g_dyn[i].site.addr, g_dyn[i].name, g_dyn[i].count.load(), g_dyn[i].on ? "" : " (off)");
}

// hon/hoff <index|name|all>: start or stop logging a hook (calls are still counted)
void cmd_hset(const std::vector<std::string>& a, Out& o, bool on) {
  if (a.size() < 2) { o.f("usage: %s <index|name|all>\n", on ? "hon" : "hoff"); return; }
  int n = 0;
  for (int i = 0; i < g_ndyn; ++i)
    if (a[1] == "all" || a[1] == g_dyn[i].name || (isdigit((unsigned char)a[1][0]) && atoi(a[1].c_str()) == i)) {
      g_dyn[i].on = on;
      ++n;
    }
  o.f("%d hook(s) %s\n", n, on ? "on" : "off");
}

// hlog [n] [name]: last n records (of that hook only, if named)
void format_rec(const Rec& r, char* b, size_t n) {
  int k = snprintf(b, n,
                   "#%u t=%u %s ret=%x <%x <%x <%x ecx=%08x edx=%08x args=%08x %08x %08x %08x %08x %08x | %08x %08x %08x "
                   "%08x %08x %08x tid=%u",
                   r.seq, r.ms, g_dyn[r.hook].name, game_unrelocate(r.ret), game_unrelocate(r.callers[0]),
                   game_unrelocate(r.callers[1]), game_unrelocate(r.callers[2]), r.ecx, r.edx, r.args[0], r.args[1],
                   r.args[2], r.args[3], r.args[4], r.args[5], r.args[6], r.args[7], r.args[8], r.args[9], r.args[10],
                   r.args[11], r.tid);
  uint32_t desc = static_cast<int>(r.hook) == g_recv_tag ? r.ecx : strcmp(g_dyn[r.hook].name, "netsend") == 0 ? r.args[1] : 0;
  if (desc && k > 0 && static_cast<size_t>(k) + 80 < n) {
    const char* mn = msg_name(desc);
    k += snprintf(b + k, n - k, " msg=%s@%x", mn ? mn : "?", desc - game_delta());
  }
  if (r.dlen && k > 0 && static_cast<size_t>(k) + 8 + r.dlen * 2 < n) {
    k += snprintf(b + k, n - k, " dump=");
    for (int i = 0; i < r.dlen; ++i) k += snprintf(b + k, n - k, "%02x", r.dump[i]);
  }
}

void cmd_hlog(const std::vector<std::string>& a, Out& o) {
  uint32_t n = 20;
  if (a.size() > 1 && !eval(a[1], n, o)) return;
  const char* only = a.size() > 2 ? a[2].c_str() : nullptr;
  uint32_t end = g_seq.load();
  if (n > kRing) n = kRing;
  std::vector<uint32_t> pick;
  for (uint32_t s = end; s > 0 && end - s < kRing && pick.size() < n; --s) {
    const Rec& r = g_ring[(s - 1) % kRing];
    if (r.seq != s) continue;
    if (only && strcmp(g_dyn[r.hook].name, only) != 0) continue;
    pick.push_back(s - 1);
  }
  for (size_t k = pick.size(); k-- > 0;) {
    char line[700];
    format_rec(g_ring[pick[k] % kRing], line, sizeof line);
    o.f("%s\n", line);
  }
}

// hdump <index|name> <arg 0-11|ecx|off> [bytes<=64] [deref off]: each record of that hook also keeps the bytes at the
// pointer in that argument (or at [arg]+off when a deref offset is given).
void cmd_hdump(const std::vector<std::string>& a, Out& o) {
  if (a.size() < 3) { o.f("usage: hdump <index|name> <arg 0-11|ecx|off> [bytes] [deref off]\n"); return; }
  int src = a[2] == "off" ? -1 : a[2] == "ecx" ? 12 : atoi(a[2].c_str());
  if (src < -1 || src > 12) { o.f("error: arg index 0-11 or ecx\n"); return; }
  uint32_t len = a.size() > 3 ? strtoul(a[3].c_str(), nullptr, 16) : 0x40;
  uint32_t off = a.size() > 4 ? strtoul(a[4].c_str(), nullptr, 16) + 1 : 0;
  int n = 0;
  for (int i = 0; i < g_ndyn; ++i)
    if (a[1] == g_dyn[i].name || (isdigit((unsigned char)a[1][0]) && atoi(a[1].c_str()) == i)) {
      g_dyn[i].dump_src = src;
      g_dyn[i].dump_len = len > 64 ? 64 : len;
      g_dyn[i].dump_off = off;
      ++n;
    }
  o.f("%d hook(s) set\n", n);
}

// hcap <path> | hcap off: a background thread appends every hook record to the file as it happens
// (the ring holds 4096; a fast hook can still outrun it, the file then says how many were lost).
std::atomic<bool> g_cap_on{false};
char g_cap_path[260];
DWORD WINAPI cap_thread(void*) {
  FILE* f = fopen(g_cap_path, "a");
  if (!f) { g_cap_on = false; return 0; }
  uint32_t next = g_seq.load();
  fprintf(f, "# capture start, tick %lu, seq %u\n", GetTickCount(), next);
  while (g_cap_on.load()) {
    uint32_t end = g_seq.load();
    if (end - next > kRing - 64) {
      fprintf(f, "# lost %u records\n", end - next - (kRing - 64));
      next = end - (kRing - 64);
    }
    for (; next != end; ++next) {
      const Rec& r = g_ring[next % kRing];
      if (r.seq != next + 1) continue;  // not written yet / overwritten
      char line[700];
      format_rec(r, line, sizeof line);
      fprintf(f, "%s\n", line);
    }
    fflush(f);
    Sleep(50);
  }
  fprintf(f, "# capture stop, tick %lu\n", GetTickCount());
  fclose(f);
  return 0;
}
void cmd_hcap(const std::vector<std::string>& a, Out& o) {
  if (a.size() < 2) { o.f("capture %s %s\n", g_cap_on ? "on" : "off", g_cap_on ? g_cap_path : ""); return; }
  if (a[1] == "off") { g_cap_on = false; o.f("capture off\n"); return; }
  if (g_cap_on) { o.f("error: already capturing to %s\n", g_cap_path); return; }
  snprintf(g_cap_path, sizeof g_cap_path, "%s", a[1].c_str());
  g_cap_on = true;
  CreateThread(nullptr, 0, &cap_thread, nullptr, 0, nullptr);
  o.f("capturing to %s\n", g_cap_path);
}


// ---- network message log: sends (@1502790) and deliveries (slot 1 of every message descriptor vtable) ----
// Each message descriptor (vtable = 6 slots, [2] == [5] == @6ddea0) delivers a message with slot 1, a thunk
// thiscall(desc; receiver, payload) -> cdecl [desc+0x14](desc, receiver, payload), which unpacks the payload
// fields (from payload+0x14) and calls the receiver's handler. netrecv swaps slot 1 of all of them for
// nr_deliver, which logs the delivery and calls the original thunk. Fastcall(ecx, edx, a, b) matches a thiscall
// with two stack arguments on both compilers.
struct DescVt {
  uint32_t slot;  // address of the vtable's slot 1
  uint32_t orig;
};
DescVt g_dvt[160];
int g_ndvt = 0;
std::atomic<bool> g_nr_on{false};
std::atomic<uint32_t> g_nr_count{0};
std::string g_nr_skip = ",O2O_SendPunkBusterData,";
typedef uint32_t(__fastcall* FnTC2)(uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t(__cdecl* FnInvoke)(uint32_t, uint32_t, uint32_t);
#ifdef _MSC_VER
#define NR_RET_ADDR() _ReturnAddress()
#else
#define NR_RET_ADDR() __builtin_return_address(0)
#endif

bool nr_skipped(uint32_t desc) {
  const char* n = msg_name(desc);
  if (!n) return false;
  std::string k = std::string(",") + n + ",";
  return g_nr_skip.find(k) != std::string::npos;
}

uint32_t __fastcall nr_deliver(uint32_t desc, uint32_t, uint32_t recv, uint32_t payload) {
  uint32_t ret = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(NR_RET_ADDR()));
  uint32_t slot = *reinterpret_cast<const uint32_t*>(desc) + 4, orig = 0;
  for (int i = 0; i < g_ndvt; ++i)
    if (g_dvt[i].slot == slot) { orig = g_dvt[i].orig; break; }
  g_nr_count.fetch_add(1);
  if (g_nr_on.load(std::memory_order_relaxed) && g_recv_tag >= 0 && !nr_skipped(desc)) {
    uint32_t sq = g_seq.fetch_add(1);
    Rec& r = g_ring[sq % kRing];
    r.hook = static_cast<uint32_t>(g_recv_tag);
    r.ret = ret;
    r.ecx = desc;
    r.edx = 0;
    for (int i = 0; i < 12; ++i) r.args[i] = 0;
    r.args[0] = recv;
    r.args[1] = payload;
    r.tid = GetCurrentThreadId();
    r.ms = GetTickCount();
    r.callers[0] = r.callers[1] = r.callers[2] = 0;
    r.dlen = 0;
    if (payload && readable_bytes(reinterpret_cast<const void*>(payload)) >= 64) {
      memcpy(r.dump, reinterpret_cast<const void*>(payload), 64);
      r.dlen = 64;
    }
    r.seq = sq + 1;
  }
  if (orig) return reinterpret_cast<FnTC2>(orig)(desc, 0, recv, payload);
  return reinterpret_cast<FnInvoke>(*reinterpret_cast<const uint32_t*>(desc + 0x14))(desc, recv, payload);
}

void put_ptr(uint32_t a, uint32_t v) {
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(a), 4, PAGE_READWRITE, &old);
  InterlockedExchange(reinterpret_cast<volatile LONG*>(a), static_cast<LONG>(v));
  VirtualProtect(reinterpret_cast<void*>(a), 4, old, &old);
}

// Finds the descriptor vtables in the exe's .rdata (done once).
int nr_find_vtables() {
  if (g_ndvt) return g_ndvt;
  uint32_t base = game_delta() + 0x400000;
  auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
  uint32_t lo = 0, hi = 0;
  for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
    if (memcmp(sec[i].Name, ".rdata", 6) == 0) { lo = base + sec[i].VirtualAddress; hi = lo + sec[i].Misc.VirtualSize; }
  if (!lo) return 0;
  const uint32_t common = game_addr(0x6ddea0);
  static const unsigned char thunk[] = {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x0c, 0x8b, 0x55, 0x08, 0x50, 0x8b, 0x41, 0x14, 0x52};
  for (uint32_t a = lo; a + 24 <= hi && g_ndvt < 160; a += 4) {
    const uint32_t* v = reinterpret_cast<const uint32_t*>(a);
    if (v[2] != common || v[5] != common) continue;
    if (!game_code_address(v[1]) || readable_bytes(reinterpret_cast<const void*>(v[1])) < sizeof thunk) continue;
    if (memcmp(reinterpret_cast<const void*>(v[1]), thunk, sizeof thunk) != 0) continue;
    g_dvt[g_ndvt++] = {a + 4, v[1]};
  }
  return g_ndvt;
}

void nr_set(bool on) {
  if (on) nr_find_vtables();
  uint32_t mine = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&nr_deliver));
  for (int i = 0; i < g_ndvt; ++i) put_ptr(g_dvt[i].slot, on ? mine : g_dvt[i].orig);
  g_nr_on = on;
}

int find_dyn(const char* name) {
  for (int i = 0; i < g_ndyn; ++i)
    if (strcmp(g_dyn[i].name, name) == 0) return i;
  return -1;
}

// A named entry in g_dyn that is not a code hook (records made by our own code).
int tag_dyn(const char* name) {
  int i = find_dyn(name);
  if (i >= 0 || g_ndyn >= kMaxDyn) return i;
  DynHook& h = g_dyn[g_ndyn];
  snprintf(h.name, sizeof h.name, "%s", name);
  h.site.addr = 0;
  return g_ndyn++;
}

// netlog <file> [skip list] | netlog off | netlog: log every game message sent (netsend, with the payload) and
// delivered (recv), with names, to the file. The skip list is comma-separated message names (default skips
// O2O_SendPunkBusterData; "none" logs everything).
void cmd_netlog(const std::vector<std::string>& a, Out& o) {
  if (a.size() < 2) {
    o.f("netlog %s, %d message names known, %d descriptor vtables, %u deliveries, capture %s\n", g_nr_on ? "on" : "off",
        g_nnames.load(), g_ndvt, g_nr_count.load(), g_cap_on ? g_cap_path : "off");
    return;
  }
  if (a[1] == "off") {
    nr_set(false);
    int i = find_dyn("netsend");
    if (i >= 0) g_dyn[i].on = false;
    g_cap_on = false;
    o.f("netlog off\n");
    return;
  }
  if (a.size() > 2) g_nr_skip = a[2] == "none" ? std::string(",") : "," + a[2] + ",";
  if (find_dyn("netsend") < 0) {
    std::vector<std::string> h = {"hook", "@1502790", "6", "netsend"};
    cmd_hook(h, o);
  }
  int si = find_dyn("netsend");
  g_send_tag = si;
  if (si >= 0) {
    g_dyn[si].on = true;
    g_dyn[si].dump_src = 2;  // payload object
    g_dyn[si].dump_len = 64;
    g_dyn[si].dump_off = 0;
  }
  g_recv_tag = tag_dyn("recv");
  nr_set(true);
  o.f("netlog: send hook %s, %d descriptor vtables patched, %d names known\n", si >= 0 ? "on" : "MISSING", g_ndvt, g_nnames.load());
  if (!g_cap_on) {
    std::vector<std::string> c = {"hcap", a[1]};
    cmd_hcap(c, o);
  } else {
    o.f("already capturing to %s\n", g_cap_path);
  }
}

// msgs: the message names registered so far (desc, owner, name)
void cmd_msgs(Out& o) {
  int n = g_nnames.load();
  for (int i = 0; i < n; ++i) o.f("@%x owner=%08x %s\n", g_names[i].desc - game_delta(), g_names[i].owner, g_names[i].name);
  o.f("%d names\n", n);
}

// doclasses [methods]: the Net-Z DO class table (class id = DO handle >> 22) with each class's name and data set
// names, and with "methods" its method names (ids 0-63), for decoding peerlog captures. Table: [@278d5b4] =
// {count, DOClass*[]} (the getter @1ca67c0 uses it when byte @2785825 is 0). DOClass vf 0x44 = name,
// 0x48(dataset id) = data set name, 0x4c(method id) = method name.
typedef uint32_t(__fastcall* FnF0)(uint32_t, uint32_t);
typedef uint32_t(__fastcall* FnF1)(uint32_t, uint32_t, uint32_t);
std::string safe_cstr(uint32_t p) {
  if (!p) return "(null)";
  uint32_t n = readable_bytes(reinterpret_cast<const void*>(p));
  std::string r;
  for (uint32_t i = 0; i < n && i < 80; ++i) {
    char c = reinterpret_cast<const char*>(p)[i];
    if (!c) return r;
    r += (c >= 32 && c < 127) ? c : '?';
  }
  return r;
}
void cmd_doclasses(const std::vector<std::string>& a, Out& o) {
  bool methods = a.size() > 1 && a[1] == "methods";
  if (*reinterpret_cast<const uint8_t*>(game_addr(0x2785825))) { o.f("error: per-context tables (byte @2785825 set)\n"); return; }
  uint32_t t = *reinterpret_cast<const uint32_t*>(game_addr(0x278d5b4));
  if (!t || readable_bytes(reinterpret_cast<const void*>(t)) < 8) { o.f("no DO class table yet\n"); return; }
  uint32_t n = reinterpret_cast<const uint32_t*>(t)[0], arr = reinterpret_cast<const uint32_t*>(t)[1];
  o.f("%u DO classes (table %x)\n", n, t);
  for (uint32_t i = 0; i < n && i < 256; ++i) {
    uint32_t c = reinterpret_cast<const uint32_t*>(arr)[i];
    if (!c || readable_bytes(reinterpret_cast<const void*>(c)) < 4) continue;
    uint32_t vt = *reinterpret_cast<const uint32_t*>(c);
    if (readable_bytes(reinterpret_cast<const void*>(vt)) < 0x50) continue;
    const uint32_t* v = reinterpret_cast<const uint32_t*>(vt);
    std::string name = safe_cstr(reinterpret_cast<FnF0>(v[0x44 / 4])(c, 0));
    o.f("class %u (handles %08x..) %s  vt @%x\n", i, i << 22, name.c_str(), game_unrelocate(vt));
    uint32_t last = 0;
    for (uint32_t d = 0; d < 8; ++d) {
      uint32_t p = reinterpret_cast<FnF1>(v[0x48 / 4])(c, 0, d);
      if (p == last) continue;
      last = p;
      o.f("  dataset %u %s\n", d, safe_cstr(p).c_str());
    }
    if (!methods) continue;
    last = 0;
    for (uint32_t m = 0; m < 64; ++m) {
      uint32_t p = reinterpret_cast<FnF1>(v[0x4c / 4])(c, 0, m);
      if (!p || p == last) continue;
      last = p;
      std::string mn = safe_cstr(p);
      if (!mn.empty()) o.f("  method %u %s\n", m, mn.c_str());
    }
  }
}

// ---- hardware data watchpoints (DR0-DR3) ----
// watch <slot 0-3> <addr> <1|2|4> <w|rw>  traps every write (or read/write) of that memory in any
// thread that exists now; the handler records who did it (eip + frame-pointer callers + regs).
struct WatchHit {
  uint32_t eip, c1, c2, c3, ecx, esi, edi, eax, sp0;
  uint32_t count;
  uint8_t slot;
};
constexpr int kWatchHits = 64;
WatchHit g_whit[kWatchHits];
std::atomic<int> g_nwhit{0};
CRITICAL_SECTION g_wlock;
uint32_t g_waddr[4];
uint32_t g_wdr7 = 0;
std::atomic<uint32_t> g_wtotal{0};

uint32_t frame_caller(uint32_t& ebp) {
  if (!ebp || readable_bytes(reinterpret_cast<const void*>(ebp)) < 8) { ebp = 0; return 0; }
  const uint32_t* f = reinterpret_cast<const uint32_t*>(ebp);
  uint32_t ret = f[1];
  uint32_t next = f[0];
  ebp = next > ebp ? next : 0;
  return ret;
}

LONG CALLBACK watch_handler(EXCEPTION_POINTERS* ep) {
  if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT* c = ep->ContextRecord;
  DWORD hit = c->Dr6 & 0xf;
  if (!hit) return EXCEPTION_CONTINUE_SEARCH;
  uint32_t ebp = c->Ebp;
  uint32_t c1 = frame_caller(ebp), c2 = frame_caller(ebp), c3 = frame_caller(ebp);
  uint8_t slot = static_cast<uint8_t>(hit & 1 ? 0 : hit & 2 ? 1 : hit & 4 ? 2 : 3);
  // top of stack: the return address when the trapping code is a leaf without a frame
  uint32_t sp0 = readable_bytes(reinterpret_cast<const void*>(c->Esp)) >= 4 ? *reinterpret_cast<const uint32_t*>(c->Esp) : 0;
  g_wtotal++;
  EnterCriticalSection(&g_wlock);
  int n = g_nwhit.load(), i = 0;
  for (; i < n; ++i)
    if (g_whit[i].eip == c->Eip && g_whit[i].c1 == c1 && g_whit[i].slot == slot) break;
  if (i < n) {
    g_whit[i].count++;
    g_whit[i].ecx = c->Ecx; g_whit[i].esi = c->Esi; g_whit[i].edi = c->Edi; g_whit[i].eax = c->Eax;
  } else if (n < kWatchHits) {
    g_whit[n] = WatchHit{static_cast<uint32_t>(c->Eip), c1, c2, c3, static_cast<uint32_t>(c->Ecx),
                         static_cast<uint32_t>(c->Esi), static_cast<uint32_t>(c->Edi),
                         static_cast<uint32_t>(c->Eax), sp0, 1, slot};
    g_nwhit = n + 1;
  }
  LeaveCriticalSection(&g_wlock);
  c->Dr6 = 0;
  return EXCEPTION_CONTINUE_EXECUTION;
}

// Applies DR0-3/DR7 to every thread of the process except the calling one (which never runs game code).
int apply_watch() {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return -1;
  THREADENTRY32 te = {};
  te.dwSize = sizeof te;
  DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
  int n = 0;
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
    if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
    HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
    if (!t) continue;
    if (SuspendThread(t) != static_cast<DWORD>(-1)) {
      CONTEXT ctx = {};
      ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
      if (GetThreadContext(t, &ctx)) {
        ctx.Dr0 = g_waddr[0]; ctx.Dr1 = g_waddr[1]; ctx.Dr2 = g_waddr[2]; ctx.Dr3 = g_waddr[3];
        ctx.Dr7 = g_wdr7;
        ctx.Dr6 = 0;
        if (SetThreadContext(t, &ctx)) ++n;
      }
      ResumeThread(t);
    }
    CloseHandle(t);
  }
  CloseHandle(snap);
  return n;
}

void cmd_watch(const std::vector<std::string>& a, Out& o) {
  if (a.size() == 3 && a[2] == "off") {
    int s = atoi(a[1].c_str()) & 3;
    g_waddr[s] = 0;
    g_wdr7 &= ~((3u << (2 * s)) | (0xfu << (16 + 4 * s)));
    o.f("slot %d off, %d threads updated\n", s, apply_watch());
    return;
  }
  if (a.size() < 5) { o.f("usage: watch <slot 0-3> <addr> <1|2|4> <w|rw>   watch <slot> off\n"); return; }
  int s = atoi(a[1].c_str()) & 3;
  uint32_t addr, len;
  if (!eval(a[2], addr, o) || !eval(a[3], len, o)) return;
  uint32_t lenbits = len == 1 ? 0 : len == 2 ? 1 : 3;
  if (len != 1 && len != 2 && len != 4) { o.f("error: len must be 1, 2 or 4\n"); return; }
  if (addr % len) { o.f("error: addr must be aligned to len\n"); return; }
  uint32_t rw = a[4] == "rw" ? 3 : 1;
  g_waddr[s] = addr;
  g_wdr7 &= ~((3u << (2 * s)) | (0xfu << (16 + 4 * s)));
  g_wdr7 |= (1u << (2 * s)) | (((lenbits << 2) | rw) << (16 + 4 * s));
  o.f("slot %d = %08x len %u %s, %d threads armed\n", s, addr, len, rw == 3 ? "rw" : "w", apply_watch());
}

// wlog: unique (slot, eip, caller) hits with counts and the last registers.  wclear: forget them.
void cmd_wlog(Out& o) {
  EnterCriticalSection(&g_wlock);
  int n = g_nwhit.load();
  o.f("total traps %u, unique %d\n", g_wtotal.load(), n);
  for (int i = 0; i < n; ++i) {
    const WatchHit& h = g_whit[i];
    o.f("s%u x%u @%x <%x <%x <%x sp0=%x ecx=%08x esi=%08x edi=%08x eax=%08x\n", h.slot, h.count,
        game_unrelocate(h.eip), game_unrelocate(h.c1), game_unrelocate(h.c2), game_unrelocate(h.c3),
        game_unrelocate(h.sp0), h.ecx, h.esi, h.edi, h.eax);
  }
  LeaveCriticalSection(&g_wlock);
}

void cmd_wclear(Out& o) {
  EnterCriticalSection(&g_wlock);
  g_nwhit = 0;
  g_wtotal = 0;
  LeaveCriticalSection(&g_wlock);
  o.f("cleared\n");
}


// vpad bind <hook name> <task> <Q> | vpad axes <x> <y> [cam x] [cam y] | vpad btn <offset 0-16> <0|1> | vpad off | vpad
void cmd_vpad(const std::vector<std::string>& a, Out& o) {
  if (a.size() >= 5 && a[1] == "bind") {
    DynHook* h = nullptr;
    for (int i = 0; i < g_ndyn; ++i)
      if (a[2] == g_dyn[i].name) h = &g_dyn[i];
    if (!h) { o.f("error: no hook named %s (add one with 'hook <fn> <steal> <name>')\n", a[2].c_str()); return; }
    uint32_t task, q;
    if (!eval(a[3], task, o) || !eval(a[4], q, o)) return;
    if (!readable(q + 0x20, 0x250)) { o.f("error: Q not readable\n"); return; }
    g_vp.q = 0;
    g_vp.task = task;
    g_vp.hook = h;
    g_vp.q = q;
    o.f("vpad bound: hook %s task %08x Q %08x\n", h->name, task, q);
  } else if (a.size() >= 4 && a[1] == "axes") {
    for (size_t i = 2; i < a.size() && i < 6; ++i) g_vp.axes[i == 2 ? 0 : i == 3 ? 1 : i == 4 ? 4 : 5] = strtof(a[i].c_str(), nullptr);
    o.f("axes move %g %g cam %g %g\n", g_vp.axes[0], g_vp.axes[1], g_vp.axes[4], g_vp.axes[5]);
  } else if (a.size() >= 4 && a[1] == "btn") {
    int i = atoi(a[2].c_str());
    if (i < 0 || i >= 0x17) { o.f("error: offset 0..16 (hex 0..0x16 from Q+20)\n"); return; }
    g_vp.btn[i] = static_cast<uint8_t>(atoi(a[3].c_str()) != 0);
    o.f("btn Q+%x = %u\n", 0x20 + i, g_vp.btn[i]);
  } else if (a.size() >= 2 && a[1] == "off") {
    g_vp.q = 0;
    o.f("vpad off (player values come back at the next frame)\n");
  } else {
    o.f("hook %s task %08x Q %08x uses %u axes %g %g\n", g_vp.hook ? g_vp.hook->name : "-", g_vp.task, g_vp.q,
        g_vp.uses.load(), g_vp.axes[0], g_vp.axes[1]);
  }
}


// ---- bots: up to 7 at once (8-player matches: 7 bots beside one human, or any mix with real players) ----
// Each bot is a NetPlayer that joins the match player list like a peer (name, OnCreated, states 1..6), with a
// locally simulated player body and its own pad. Slots are built one after another (the build patches two code
// sites for its duration); single-bot commands act on the selected slot (bot sel <i>).
constexpr int kMaxBots = 7;

const NavGraph* nav_current();  // null unless `bot routes on` and a navmesh graph exists
const NavGraph* nav_graph_any();  // the built graph, routes on or not (null before nav build)
std::atomic<int> g_nav_busy{0};  // game thread is planning on the current graph
NavAStar g_astar;                 // the game thread's

// ---- bot driver: steer one body toward a point or an entity ----
// The stick is camera-relative (the local camera): world angle = camera angle + stick angle.
// The camera angle starts as the player's facing (player ent row0 = stick +x) and is then
// corrected from the bot's observed motion, or read from the camera state when we have it.
struct BotDrv {
  uint32_t task = 0, ent = 0, player = 0, pad = 0;
  float tx = 0, ty = 0, radius = 0.8f;
  bool go = false, run = false;
  float cam = 0;          // world angle of stick +x (= camera forward yaw - 90 deg = C+90 yaw + 90 deg)
  bool cam_init = false;
  uint32_t camst = 0;     // camera state (arg0 of camera update @1461ab0): +90 look dir xyz, +d4 yaw
  uint32_t follow = 0;    // hunt: entity to chase (target = its position every tick)
  uint32_t atk_off = 0x21;  // pad button pressed when close (default LMB)
  float atk_range = 1.6f;
  uint32_t atk_frame = 0;
  float px = 0, py = 0;   // position 0.25 s ago
  uint32_t pframe = 0, pms = 0;
  float last_stick = 0, speed = 0;
  uint32_t auto_target = 0;  // bot auto: handle of the contract target being hunted
  // unstick (no map knowledge yet): when the body stops making progress, climb (freerun straight at it),
  // then detour along one side, then the other, then back off and start over
  uint32_t slow_since = 0, good_since = 0, mode_until = 0;
  float mode_ang = 0;
  int unstick = 0, side = 1;
  uint32_t unsticks = 0;
  // routes (bot routes on): navmesh waypoints to the goal, re-planned every second or when the goal moves 3 m
  std::vector<float> route;
  std::vector<uint8_t> route_jump;  // per waypoint: 1 = freerun to reach it (climb, jump, drop)
  bool wp_jump = false;             // the current waypoint is a freerun step
  size_t ri = 0;
  uint32_t route_ms = 0;
  float rg[3] = {0, 0, 0};
  int route_state = 0;  // 0 off, 1 following a route, 2 no route (straight at the goal)
  uint32_t plans = 0, plan_fails = 0;
  std::atomic<uint32_t> ticks{0};
};
BotDrv g_bots[kMaxBots];
std::atomic<int> g_sel{0};  // the bot that single-bot commands act on

float wrap_pi(float a) {
  while (a > 3.14159265f) a -= 6.2831853f;
  while (a < -3.14159265f) a += 6.2831853f;
  return a;
}

void bot_pad_write(BotDrv& b, float x, float y, bool run) {
  if (!b.pad) return;
  float* ax = reinterpret_cast<float*>(b.pad + 0x230);
  ax[0] = x;
  ax[1] = y;
  *reinterpret_cast<uint8_t*>(b.pad + 0x2c) = run ? 1 : 0;
}

void bot_halt(BotDrv& b) {
  b.go = false;
  b.follow = 0;
  if (b.pad) *reinterpret_cast<uint8_t*>(b.pad + b.atk_off) = 0;
  bot_pad_write(b, 0, 0, false);
}

// start a new move/hunt: forget the old progress state
void bot_begin(BotDrv& b) {
  b.pframe = 0;
  b.atk_frame = g_frames.load();
  b.slow_since = b.good_since = b.mode_until = 0;
  b.unstick = 0;
  b.route_ms = 0;  // re-plan at the next tick (the route itself is only touched on the game thread)
}

// Picks the world angle to steer at and whether to hold freerun (+2c: sprint, climb walls, run over roofs,
// leap off edges). want = straight at the goal. Speed is measured every 0.25 s in bot_tick_one.
void bot_steer(BotDrv& b, float want, float dz, uint32_t now, float& ang, bool& run) {
  if (!now) now = 1;  // 0 means "not set" below
  ang = want;
  if (dz > 1.5f) run = true;  // goal above us: freerun climbs
  if (b.speed > 1.5f) {
    if (!b.good_since) b.good_since = now;
    else if (now - b.good_since > 1500) b.unstick = 0;  // 1.5 s of good progress: the obstacle is behind us
  } else {
    b.good_since = 0;
  }
  if (b.speed < 0.6f) {
    if (!b.slow_since) b.slow_since = now;
  } else {
    b.slow_since = 0;
  }
  if (b.mode_until && static_cast<int32_t>(now - b.mode_until) < 0) {  // an escape move is running
    ang = b.mode_ang;
    run = true;
    return;
  }
  b.mode_until = 0;
  if (!b.slow_since || now - b.slow_since <= 750) return;
  b.slow_since = now;  // 0.75 s without progress: next escape level
  ++b.unstick;
  ++b.unsticks;
  int lvl = b.unstick;
  if (lvl == 1) {  // climb: freerun straight at it
    b.mode_ang = want;
    b.mode_until = now + 1500;
  } else if (lvl <= 3) {  // detour along one side
    b.mode_ang = want + b.side * (lvl == 2 ? 1.2f : 1.6f);
    b.mode_until = now + 1500 + 500 * lvl;
  } else if (lvl <= 5) {  // then the other side
    b.mode_ang = want - b.side * (lvl == 4 ? 1.2f : 1.9f);
    b.mode_until = now + 1500 + 500 * lvl;
  } else {  // back off and start over, first side swapped
    b.mode_ang = want + 3.14159265f;
    b.mode_until = now + 1000;
    b.unstick = 0;
    b.side = -b.side;
  }
  b.mode_ang = wrap_pi(b.mode_ang);
  ang = b.mode_ang;
  run = true;
}

// The point to steer at for a goal: the next navmesh waypoint when routes are on and one exists, else the goal.
void bot_route_point(BotDrv& b, const float* pos, const float* goal, uint32_t now, float* out) {
  memcpy(out, goal, 12);
  b.wp_jump = false;
  const NavGraph* g = nav_current();
  if (!g) { b.route_state = 0; return; }
  float gx = goal[0] - b.rg[0], gy = goal[1] - b.rg[1], gz = goal[2] - b.rg[2];
  size_t n = b.route.size() / 3;
  if (!b.route_ms || now - b.route_ms > 1000 || gx * gx + gy * gy + gz * gz > 9.0f || (b.route_state == 1 && b.ri >= n)) {
    b.route_ms = now ? now : 1;
    memcpy(b.rg, goal, 12);
    b.ri = 0;
    ++b.plans;
    float p[3] = {pos[0], pos[1], pos[2]};
    g_nav_busy.fetch_add(1);
    bool ok = nav_route(g, g_astar, p, goal, b.route, nullptr, &b.route_jump);
    g_nav_busy.fetch_sub(1);
    if (ok) {
      b.route_state = 1;
    } else {
      b.route_state = 2;
      ++b.plan_fails;
      b.route.clear();
      b.route_jump.clear();
    }
    n = b.route.size() / 3;
  }
  if (b.route_state != 1) return;
  while (b.ri + 1 < n) {  // passed close to this waypoint: take the next
    const float* w = &b.route[b.ri * 3];
    float dx = w[0] - pos[0], dy = w[1] - pos[1];
    float dz = w[2] - pos[2];
    // a freerun step counts as reached only once we're up (or down) there too
    if (dx * dx + dy * dy > 1.44f || (b.ri < b.route_jump.size() && b.route_jump[b.ri] && fabsf(dz) > 1.2f)) break;
    ++b.ri;
  }
  if (b.ri < n) {
    memcpy(out, &b.route[b.ri * 3], 12);
    b.wp_jump = b.ri < b.route_jump.size() && b.route_jump[b.ri];
  }
}

void bot_tick_one(BotDrv& b) {
  if (!b.go || !b.pad || !b.ent) return;
  if (readable_bytes(reinterpret_cast<const void*>(b.ent)) < 0x50) { b.go = false; return; }
  b.ticks++;
  const float* pos = reinterpret_cast<const float*>(b.ent + 0x40);
  float x = pos[0], y = pos[1];
  if (!b.cam_init && b.player && readable_bytes(reinterpret_cast<const void*>(b.player)) >= 0x50) {
    const float* row0 = reinterpret_cast<const float*>(b.player + 0x10);
    b.cam = atan2f(row0[1], row0[0]);
    b.cam_init = true;
  }
  bool cam_live = false;
  if (b.camst && readable(b.camst + 0x90, 8)) {
    const float* look = reinterpret_cast<const float*>(b.camst + 0x90);
    if (look[0] * look[0] + look[1] * look[1] > 0.01f) {
      b.cam = wrap_pi(atan2f(look[1], look[0]) + 1.5707963f);  // C+90 points from the target back to the camera
      cam_live = true;
    }
  }
  uint32_t f = g_frames.load();
  uint32_t now = GetTickCount();  // timers in ms: the frame rate varies
  if (!b.pframe) {
    b.px = x; b.py = y; b.pframe = f; b.pms = now;
  } else if (now - b.pms >= 250) {  // every 0.25 s: speed, and learn the camera angle from the actual motion
    float dx = x - b.px, dy = y - b.py;
    float d = sqrtf(dx * dx + dy * dy);
    b.speed = d / ((now - b.pms) / 1000.0f);
    b.pms = now;
    if (!cam_live && b.speed > 0.8f) {
      float err = wrap_pi(atan2f(dy, dx) - (b.cam + b.last_stick));
      b.cam = wrap_pi(b.cam + 0.3f * err);
    }
    b.px = x; b.py = y; b.pframe = f;
  }
  if (b.follow) {
    if (readable_bytes(reinterpret_cast<const void*>(b.follow)) < 0x50) { bot_halt(b); return; }
    const float* tp = reinterpret_cast<const float*>(b.follow + 0x40);
    b.tx = tp[0];
    b.ty = tp[1];
    float hx = b.tx - x, hy = b.ty - y, dz = tp[2] - pos[2];
    float hd = sqrtf(hx * hx + hy * hy);
    uint8_t* btn = reinterpret_cast<uint8_t*>(b.pad + b.atk_off);
    // in reach: level with it, or above it for an air assassination
    bool reach = (hd < b.atk_range && dz > -1.5f && dz < 1.5f) || (dz <= -1.5f && dz > -7.0f && hd < 2.5f);
    if (reach) {
      // tap the button: 6 frames down, 6 up, while steering into the target
      *btn = ((f - b.atk_frame) % 12) < 6 ? 1 : 0;
      float stick = wrap_pi(atan2f(hy, hx) - b.cam);
      bot_pad_write(b, 0.5f * cosf(stick), 0.5f * sinf(stick), false);
      b.slow_since = b.mode_until = 0;
      return;
    }
    *btn = 0;
    b.atk_frame = f;
    float sp[3], ang;
    bot_route_point(b, pos, tp, now, sp);
    float sx = sp[0] - x, sy = sp[1] - y;
    bool run = (b.run && hd > 4.0f) || b.wp_jump;
    bot_steer(b, atan2f(sy, sx), b.route_state == 1 ? sp[2] - pos[2] : dz, now, ang, run);
    float stick = wrap_pi(ang - b.cam);
    b.last_stick = stick;
    bot_pad_write(b, cosf(stick), sinf(stick), run);
    return;
  }
  float ddx = b.tx - x, ddy = b.ty - y;
  if (ddx * ddx + ddy * ddy < b.radius * b.radius) {
    bot_pad_write(b, 0, 0, false);
    b.go = false;
    return;
  }
  // slow down over the last 2 m so it doesn't overshoot (no unstick there: slow is wanted)
  float dist = sqrtf(ddx * ddx + ddy * ddy);
  float mag = dist < 2.0f ? 0.45f + 0.55f * (dist / 2.0f) : 1.0f;
  bool run = b.run && dist > 2.0f;
  float goal[3] = {b.tx, b.ty, pos[2]}, sp[3];
  bot_route_point(b, pos, goal, now, sp);
  if (b.wp_jump) run = true;
  float ang = atan2f(sp[1] - y, sp[0] - x);
  if (b.route_state == 1 && (sp[0] != b.tx || sp[1] != b.ty)) mag = 1.0f;  // full speed between waypoints
  if (dist > 2.0f) bot_steer(b, ang, 0, now, ang, run);
  float stick = wrap_pi(ang - b.cam);
  b.last_stick = stick;
  bot_pad_write(b, mag * cosf(stick), mag * sinf(stick), run);
}

void bot_tick() {
  for (BotDrv& b : g_bots) bot_tick_one(b);
}

// ---- game helpers ----
uint32_t rel(uint32_t pref) { return game_addr(pref); }
uint32_t rd(uint32_t a) { return readable(a, 4) ? *reinterpret_cast<const uint32_t*>(a) : 0; }
uint8_t rdb(uint32_t a) { return readable(a, 1) ? *reinterpret_cast<const uint8_t*>(a) : 0; }
uint16_t rdw(uint32_t a) { return readable(a, 2) ? *reinterpret_cast<const uint16_t*>(a) : 0; }
void code_write(uint32_t a, const void* b, size_t n) {
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(a), n, PAGE_EXECUTE_READWRITE, &old);
  memcpy(reinterpret_cast<void*>(a), b, n);
  VirtualProtect(reinterpret_cast<void*>(a), n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(a), n);
}
bool gcall(int conv, uint32_t fn_pref, uint32_t ecx, std::initializer_list<uint32_t> args, uint32_t& res) {
  CallReq r;
  r.conv = conv;
  r.fn = rel(fn_pref);
  r.ecx = ecx;
  for (uint32_t v : args) r.args[r.nargs++] = v;
  do_call(r);
  res = r.result;
  return !r.faulted;
}
uint32_t vcall0(uint32_t obj, uint32_t vt_off) {  // thiscall obj->vf[vt_off]() with no args
  if (!readable(obj, 4) || !readable(rd(obj) + vt_off, 4)) return 0;
  CallReq r;
  r.conv = 2;
  r.fn = rd(rd(obj) + vt_off);
  r.ecx = obj;
  if (!game_code_address(r.fn)) return 0;
  do_call(r);
  return r.faulted ? 0 : r.result;
}
uint32_t np_handle(uint32_t np) { return np ? vcall0(np + 0x30, 0x10) : 0; }
uint32_t user_np() {
  uint32_t pe = rd(rel(0x2778d0c));
  uint32_t pdo = pe ? rd(pe + 0xb8) : 0;
  return pdo ? pdo - 0x30 : 0;
}
// Match player list: game mode manager [@26b52a8] +938 = array of 0x558-byte entries {+0 NP, +4 handle, +8 pid},
// count = word +93e & 0x3fff (AddPlayer @e5d690 from NetPlayer.OnCreated, RemovePlayer @e5dc00).
uint32_t gm_get() { return rd(rel(0x26b52a8)); }
uint32_t gm_count(uint32_t gm) { return gm ? (rdw(gm + 0x93e) & 0x3fff) : 0; }
int gm_index(uint32_t gm, uint32_t handle) {
  uint32_t arr = gm ? rd(gm + 0x938) : 0, n = gm_count(gm);
  for (uint32_t i = 0; i < n && i < 32; ++i)
    if (handle && rd(rd(arr + i * 4) + 4) == handle) return static_cast<int>(i);
  return -1;
}

// ---- one bot build (game thread state machine, one slot at a time) ----
// bot add / bot build: creates a bot NetPlayer that joins the match player list (name, OnCreated, states 1..6),
// builds a locally simulated body for it (bc patch held until the body exists, and the "local player entity"
// store @1746500 NOPed so the bot never becomes "you"), places it 3 m from the player (each slot at its own
// angle), finds its character task + the live pad Q and the camera state, then gives it its own pad.
struct BotBuild {
  std::atomic<int> state{0};  // 0 empty, 1 queued, 6 loading look, 2 waiting for body, 3 finding task, 5 ready, -1 failed
  char name[20] = "";
  int skin = -1, skin_used = -1;
  bool picked = false;  // the character pick (team/skin table) went through
  uint32_t np = 0, handle = 0, ent = 0, bhv = 0, pent = 0, ref0 = 0, frame0 = 0, task = 0, q = 0;
  uint8_t hud_before = 0;
  bool patched = false;
  uint8_t save1746500[6] = {};
  char msg[200] = "empty";
  std::atomic<uint32_t> want_task{0}, want_cam{0};
  std::atomic<uint32_t> got_bot_task{0}, got_player_q{0}, got_cam{0};
  std::atomic<uint32_t> contract_req{0};  // 0 none, 0xffffffff = copy the user's targets, else a target handle
  char cmsg[200] = "none";
};
BotBuild g_bbs[kMaxBots];
std::atomic<int> g_building{-1};  // slot being built, -1 none
uint32_t g_build_after = 0;       // frame after which the next queued slot may start
HookSite g_task_site, g_cam_site;
bool g_bb_hooks = false;

bool bot_ready(int i) { return g_bbs[i].state.load() == 5 && g_bots[i].ent; }
bool any_bot_task() {
  for (const BotDrv& b : g_bots)
    if (b.task) return true;
  return false;
}
// " (you)", " (UltAss)", or "" for a handle
void handle_label(char* out, size_t n, uint32_t h, uint32_t uh) {
  out[0] = 0;
  if (!h) return;
  if (h == uh) { snprintf(out, n, " (you)"); return; }
  for (const BotBuild& bb : g_bbs)
    if (bb.handle == h && bb.state.load() != 0) { snprintf(out, n, " (%s)", bb.name); return; }
}

// ---- kill fix: the kill code takes "the local player" (@de5220) as the killer ----
// @f6bbc0 (kill request) and @f6ab30 (kill info) and @793f40 (can-kill check) call @de5220, which returns the
// world's local-player slot, so a kill started by a bot was executed by the user's body. With `bot killfix on`,
// @de5220 is replaced: when called from those kill sites on a thread that is running a bot's character task
// (TLS = bot slot + 1, set at every task-update entry @135a110), it returns that bot's entity instead.
DWORD g_kf_tls = TLS_OUT_OF_INDEXES;
std::atomic<bool> g_kf_on{false};
std::atomic<uint32_t> g_kf_hits{0}, g_kf_seen{0};
uint8_t g_kf_save[5];
const uint32_t kKillSitesPref[] = {0xf6ab58, 0xf6b8d5, 0xf6bbea, 0xf6beac, 0x793f80};
typedef uint32_t(__cdecl* Fn0)();
#ifdef _MSC_VER
typedef uint32_t(__thiscall* FnThis0)(uint32_t);
#define KF_RET_ADDR() _ReturnAddress()
#else
typedef uint32_t(__attribute__((thiscall)) * FnThis0)(uint32_t);
#define KF_RET_ADDR() __builtin_return_address(0)
#endif
extern "C" uint32_t __cdecl kf_de5220() {
  uint32_t ret = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(KF_RET_ADDR()));
  if (g_kf_on.load(std::memory_order_relaxed) && g_kf_tls != TLS_OUT_OF_INDEXES) {
    for (uint32_t site : kKillSitesPref)
      if (ret == rel(site)) {
        g_kf_seen.fetch_add(1);
        uintptr_t v = reinterpret_cast<uintptr_t>(TlsGetValue(g_kf_tls));
        if (v >= 1 && v <= static_cast<uintptr_t>(kMaxBots) && g_bots[v - 1].ent) {
          g_kf_hits.fetch_add(1);
          return g_bots[v - 1].ent;
        }
        break;
      }
  }
  uint32_t w = reinterpret_cast<Fn0>(rel(0x139e430))();
  if (!w) return 0;
  return reinterpret_cast<FnThis0>(rel(0x1740fb0))(w);
}
// other threads call @de5220 all the time: swap its first 5 bytes with one locked 8-byte write (it is 16-aligned)
void kf_write8(uint32_t a, const uint8_t* five) {
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(a), 8, PAGE_EXECUTE_READWRITE, &old);
  volatile LONG64* p = reinterpret_cast<volatile LONG64*>(a);
  LONG64 cur = *p, want;
  do {
    want = cur;
    memcpy(&want, five, 5);
  } while (InterlockedCompareExchange64(p, want, cur) != cur && ((cur = *p), true));
  VirtualProtect(reinterpret_cast<void*>(a), 8, old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(a), 8);
}
bool kf_set(bool on, Out& o) {
  uint32_t a = rel(0xde5220);
  static const uint8_t orig[] = {0xe8};  // call @139e430
  if (on) {
    if (g_kf_on) return true;
    if (!any_bot_task()) { o.f("error: no bot task (bot add first)\n"); return false; }
    if (rdb(a) != orig[0]) { o.f("error: bytes at @de5220 unexpected\n"); return false; }
    if (g_kf_tls == TLS_OUT_OF_INDEXES) g_kf_tls = TlsAlloc();
    memcpy(g_kf_save, reinterpret_cast<const void*>(a), 5);
    uint8_t j[5] = {0xe9};
    int32_t d = static_cast<int32_t>(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&kf_de5220)) - (a + 5));
    memcpy(j + 1, &d, 4);
    g_kf_on = true;
    kf_write8(a, j);
  } else {
    if (!g_kf_on) return true;
    kf_write8(a, g_kf_save);
    g_kf_on = false;
  }
  return true;
}

// ---- per-call bisect: skip one call site for the selected bot only ----
// bot skip <call site> <ecx|arg0> <offset> <bhv|ent> [ret bytes]: the `call rel32` at the site goes through a thunk
// that returns 0 without calling when (ecx or the first stack arg) - offset == the bot's Bhv (or entity);
// everyone else gets the original call. bot skip off <site> | bot skip list.
struct SkipSite {
  uint32_t site = 0, orig_target = 0, thunk = 0;
  int32_t orig_rel = 0;
};
SkipSite g_skips[32];
uint8_t* g_skip_mem = nullptr;
uint32_t g_skip_bhv = 0, g_skip_ent = 0;  // what the thunks compare with (copied from the bot)
void skip_write_rel(uint32_t site, int32_t rel) {
  uint32_t a = site + 1, q = a & ~7u;
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(q), 16, PAGE_EXECUTE_READWRITE, &old);
  if (a + 4 <= q + 8) {  // fits in one aligned qword: one locked write
    volatile LONG64* p = reinterpret_cast<volatile LONG64*>(q);
    LONG64 cur = *p, want;
    do {
      want = cur;
      memcpy(reinterpret_cast<uint8_t*>(&want) + (a - q), &rel, 4);
    } while (InterlockedCompareExchange64(p, want, cur) != cur && ((cur = *p), true));
  } else {
    memcpy(reinterpret_cast<void*>(a), &rel, 4);
  }
  VirtualProtect(reinterpret_cast<void*>(q), 16, old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), 5);
}
void cmd_skip(const std::vector<std::string>& a, Out& o) {
  if (a.size() >= 3 && a[2] == "list") {
    for (const SkipSite& k : g_skips)
      if (k.site) o.f("  @%x -> @%x (thunk %08x)\n", game_unrelocate(k.site), game_unrelocate(k.orig_target), k.thunk);
    o.f("compare bhv %08x ent %08x\n", g_skip_bhv, g_skip_ent);
    return;
  }
  if (a.size() >= 4 && a[2] == "off") {
    uint32_t site;
    if (!eval(a[3], site, o)) return;
    for (SkipSite& k : g_skips)
      if (k.site == site) {
        skip_write_rel(site, k.orig_rel);
        k.site = 0;
        o.f("restored\n");
        return;
      }
    o.f("error: not skipped\n");
    return;
  }
  if (a.size() < 6) { o.f("usage: bot skip <site> <ecx|arg0> <off> <bhv|ent> [ret bytes] | off <site> | list\n"); return; }
  uint32_t site, off, retn = 0;
  if (!eval(a[2], site, o) || !eval(a[4], off, o)) return;
  if (a.size() > 6 && !eval(a[6], retn, o)) return;
  bool use_ecx = a[3] == "ecx", use_ent = a[5] == "ent";
  if (!game_code_address(site) || rdb(site) != 0xe8) { o.f("error: no call rel32 at %08x\n", site); return; }
  const BotBuild& sb = g_bbs[g_sel.load()];
  g_skip_bhv = sb.bhv ? sb.bhv : g_skip_bhv;
  g_skip_ent = sb.ent ? sb.ent : g_skip_ent;
  if (!g_skip_bhv || !g_skip_ent) { o.f("error: no bot (bot add first)\n"); return; }
  if (!g_skip_mem) {
    g_skip_mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_skip_mem) { o.f("error: alloc\n"); return; }
  }
  int slot = -1;
  for (int i = 0; i < 32; ++i) {
    if (g_skips[i].site == site) { o.f("error: already skipped\n"); return; }
    if (!g_skips[i].site && slot < 0) slot = i;
  }
  if (slot < 0) { o.f("error: too many\n"); return; }
  SkipSite& k = g_skips[slot];
  int32_t rel;
  memcpy(&rel, reinterpret_cast<const void*>(site + 1), 4);
  uint32_t target = site + 5 + rel;
  uint8_t* t = g_skip_mem + slot * 0x40;
  uint32_t tb = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(t));
  int n = 0;
  if (use_ecx) {  // lea eax,[ecx-off]
    t[n++] = 0x8d; t[n++] = 0x81;
  } else {        // mov eax,[esp+4]; sub eax,off  -> lea eax,[eax-off]
    t[n++] = 0x8b; t[n++] = 0x44; t[n++] = 0x24; t[n++] = 0x04;
    t[n++] = 0x8d; t[n++] = 0x80;
  }
  int32_t neg = -static_cast<int32_t>(off);
  memcpy(t + n, &neg, 4); n += 4;
  uint32_t cmpaddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(use_ent ? &g_skip_ent : &g_skip_bhv));
  t[n++] = 0x3b; t[n++] = 0x05; memcpy(t + n, &cmpaddr, 4); n += 4;  // cmp eax,[cmpaddr]
  t[n++] = 0x74; t[n++] = 0x05;                                     // je skip
  t[n++] = 0xe9;                                                    // jmp target
  int32_t jr = static_cast<int32_t>(target - (tb + n + 4));
  memcpy(t + n, &jr, 4); n += 4;
  t[n++] = 0x31; t[n++] = 0xc0;                                     // skip: xor eax,eax
  if (retn) { t[n++] = 0xc2; t[n++] = retn & 0xff; t[n++] = retn >> 8; } else t[n++] = 0xc3;
  FlushInstructionCache(GetCurrentProcess(), t, n);
  k.site = site;
  k.orig_rel = rel;
  k.orig_target = target;
  k.thunk = tb;
  skip_write_rel(site, static_cast<int32_t>(tb - (site + 5)));
  o.f("skipping @%x -> @%x for the bot (%s-%x == %s), ret %u\n", game_unrelocate(site), game_unrelocate(target),
      use_ecx ? "ecx" : "arg0", off, use_ent ? "ent" : "bhv", retn);
}

// ---- Wanted targets: the host's target brick (GBrick_LessFrustratingTarget, vt @21d1440) ----
// Its update vfunc @4a8a10 (thiscall, every frame) flushes queued contract removes/adds, then every 2.4 s: if
// byte +90 is set it rebuilds its hunter list from the match player list (@4a2730), and for each hunter with no
// target (entry +4 == 0) whose NetPlayer is in game (NP+b720 == 6) it picks one, on the host only (@de5000):
// @46c590 -> C2S_ChangeSingleTarget -> host handler @9b5d80 -> contract table. Hunter list: +68 entries of 0x60
// bytes {+0 handle, +4 current target, +19 level}, count word +6e & 0x3fff. The game asks for a rebuild only
// after a failed pick or a player-in-game event, so a bot that joins mid-match can miss it: with sync on
// (default) we set +90 when the hunter list is shorter than the match player list (once per player count).
std::atomic<uint32_t> g_brick{0};
std::atomic<bool> g_brick_refresh{false}, g_brick_sync{true}, g_brick_want_hook{false};
std::atomic<uint32_t> g_brick_asks{0};
uint32_t g_brick_last_players = 0;  // player count of the last automatic rebuild request
HookSite g_brick_site;
bool g_brick_hook = false;

void brick_cb(void*, const uint32_t* regs) {
  uint32_t b = regs[7];
  g_brick.store(b, std::memory_order_relaxed);
  if (!readable(b + 0x68, 0x2c)) return;
  uint32_t n = *reinterpret_cast<const uint16_t*>(b + 0x6e) & 0x3fff;
  bool want = g_brick_refresh.exchange(false, std::memory_order_relaxed);
  if (!want && g_brick_sync.load(std::memory_order_relaxed)) {
    // ask once per change of the player count, so a list that stays shorter for its own reasons isn't rebuilt
    // every 2.4 s (a rebuild also resets the brick's leader/loser tracking at +70..+78)
    uint32_t players = gm_count(gm_get());
    if (players > n && players != g_brick_last_players) {
      want = true;
      g_brick_last_players = players;
    }
  }
  if (want && !*reinterpret_cast<const uint8_t*>(b + 0x90)) {
    *reinterpret_cast<uint8_t*>(b + 0x90) = 1;
    g_brick_asks.fetch_add(1);
  }
}
bool brick_hook_install() {  // game thread
  if (g_brick_hook) return true;
  g_brick_site.name = "bb_brick";
  g_brick_site.addr = 0x4a8a10;
  g_brick_site.steal = 6;
  static const unsigned char orig[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c};
  if (memcmp(reinterpret_cast<const void*>(rel(0x4a8a10)), orig, 6) != 0) return false;
  memcpy(g_brick_site.orig, orig, 6);
  g_brick_site.reloc = -1;
  if (!hook_add(g_brick_site, &brick_cb, nullptr)) return false;
  g_brick_hook = true;
  return true;
}

void bb_task_cb(void*, const uint32_t* regs) {
  uint32_t t = regs[7];
  if (g_kf_on.load(std::memory_order_relaxed)) {
    uintptr_t v = 0;
    if (t)
      for (int i = 0; i < kMaxBots; ++i)
        if (g_bots[i].task == t) { v = static_cast<uintptr_t>(i) + 1; break; }
    TlsSetValue(g_kf_tls, reinterpret_cast<void*>(v));
  }
  int bi = g_building.load(std::memory_order_relaxed);
  if (bi < 0) return;
  BotBuild& bb = g_bbs[bi];
  if (!bb.want_task.load(std::memory_order_relaxed)) return;
  if (!readable(t + 0xc, 4) || !readable(t + 0xd0, 4)) return;
  uint32_t e = *reinterpret_cast<const uint32_t*>(t + 0xc);
  if (e == bb.ent) bb.got_bot_task.store(t);
  else if (e == bb.pent) bb.got_player_q.store(*reinterpret_cast<const uint32_t*>(t + 0xd0));
}
void bb_cam_cb(void*, const uint32_t* regs) {
  int bi = g_building.load(std::memory_order_relaxed);
  if (bi < 0 || !g_bbs[bi].want_cam.load(std::memory_order_relaxed)) return;
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  g_bbs[bi].got_cam.store(sp[1]);
}
bool bb_install_hooks() {
  if (g_bb_hooks) return true;
  g_task_site.name = "bb_task";
  g_task_site.addr = 0x135a110;
  g_task_site.steal = 6;
  memcpy(g_task_site.orig, reinterpret_cast<const void*>(rel(0x135a110)), 6);
  g_task_site.reloc = -1;
  g_cam_site.name = "bb_cam";
  g_cam_site.addr = 0x1461ab0;
  g_cam_site.steal = 6;
  static const unsigned char cam_orig[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x38};
  if (memcmp(reinterpret_cast<const void*>(rel(0x1461ab0)), cam_orig, 6) != 0) return false;
  memcpy(g_cam_site.orig, cam_orig, 6);
  g_cam_site.reloc = -1;
  if (!hook_add(g_task_site, &bb_task_cb, nullptr)) return false;
  if (!hook_add(g_cam_site, &bb_cam_cb, nullptr)) return false;
  g_bb_hooks = true;
  if (!brick_hook_install()) CLOG_W("bots: target brick hook not installed (bytes at @4a8a10 differ)");
  return true;
}

void bb_done(int i) {
  if (g_building.load() == i) g_building = -1;
  g_build_after = g_frames.load() + 30;  // let the game settle ~0.5 s before the next slot
}

void bb_fail(int i, const char* why) {
  BotBuild& bb = g_bbs[i];
  if (bb.patched) {
    uint8_t one = 1;
    code_write(rel(0xaacf4e), &one, 1);
    code_write(rel(0x1746500), bb.save1746500, 6);
    bb.patched = false;
  }
  bb.want_task = 0;
  bb.want_cam = 0;
  snprintf(bb.msg, sizeof bb.msg, "FAILED: %s", why);
  bb.state = -1;
  CLOG_W("bots: #%d %s build failed: %s", i, bb.name, why);
  bb_done(i);
}

// The characters you could pick yourself: thiscall @7dc5b0(skin manager [@26a4988], array*) fills an array of
// 3-byte entries {skin id, 1, 0} (the character-select list). A bot takes one nobody in the match wears.
int bot_pick_skin(int slot, uint32_t pnp) {
  uint32_t sm = rd(rel(0x26a4988)), res;
  if (!sm) return -1;
  static uint32_t arr[4];
  arr[0] = arr[1] = 0;
  if (!gcall(2, 0x7dc5b0, sm, {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arr))}, res)) return -1;
  uint32_t n = (arr[1] >> 16) & 0x3fff;
  if (!n || n > 200 || !readable(arr[0], n * 3)) return -1;
  bool used[256] = {};
  uint32_t gm = gm_get();
  for (uint32_t k = 0; k < gm_count(gm); ++k) {
    uint32_t e = rd(rd(gm + 0x938) + k * 4), np = e ? rd(e) : 0;
    if (np && readable(np + 0xb8b8, 1)) used[rdb(np + 0xb8b8)] = true;
  }
  if (pnp) used[rdb(pnp + 0xb8b8)] = true;
  for (int j = 0; j < kMaxBots; ++j)
    if (j != slot && g_bbs[j].skin_used >= 0 && g_bbs[j].state.load() != 0) used[g_bbs[j].skin_used & 0xff] = true;
  for (uint32_t k = 0; k < n; ++k) {
    uint8_t sk = rdb(arr[0] + ((k + slot * 3) % n) * 3);
    if (!used[sk]) return sk;
  }
  return -1;
}

// The character pick a joining player's C2S_Skin_WantToSelectSkin runs on the host: thiscall @6d96a0(team/skin
// manager *(gm+924), handle, skin, abilities qBuffer by value (7 dwords, the callee frees it), byte), ret 0x28.
// It puts the handle in the match's skin table (gm team info +58), which the HUD uses to show who wears what.
bool bot_skin_pick(uint32_t handle, int skin) {
  uint32_t gm = gm_get(), res;
  uint32_t ti = gm ? rd(gm + 0x924) : 0;
  if (!ti) return false;
  static uint32_t qb[7];
  memset(qb, 0, sizeof qb);
  uint32_t q = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(qb));
  static const uint8_t none = 0;  // ability count 0
  if (!gcall(2, 0x19a5ca0, q, {0x400, 0}, res) || !gcall(2, 0x1971b90, q, {}, res) ||
      !gcall(2, 0x199c5b0, q, {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&none)), 1}, res))
    return false;
  return gcall(2, 0x6d96a0, ti, {handle, static_cast<uint32_t>(skin), qb[0], qb[1], qb[2], qb[3], qb[4], qb[5], qb[6], 0}, res);
}

void bb_build_body(int i);

void bb_start(int i) {
  BotBuild& bb = g_bbs[i];
  uint32_t res;
  uint32_t dom = rd(rel(0x26a7f98));
  uint32_t pent = rd(rel(0x2778d0c));
  if (!dom || !pent) return bb_fail(i, "not in a match (no DOM or player entity)");
  bb.pent = pent;
  uint32_t pdo = rd(pent + 0xb8);
  uint32_t pnp = pdo ? pdo - 0x30 : 0;
  // sanity: the two code sites we patch
  static const unsigned char bc_ok[] = {0xc6, 0x81, 0xbc, 0x00, 0x00, 0x00, 0x01};
  if (!readable(rel(0xaacf48), 7) || memcmp(reinterpret_cast<const void*>(rel(0xaacf48)), bc_ok, 7) != 0)
    return bb_fail(i, "bytes at @aacf48 unexpected");
  const unsigned char* st = reinterpret_cast<const unsigned char*>(rel(0x1746500));
  if (st[0] != 0x89 || st[1] != 0x35 || *reinterpret_cast<const uint32_t*>(st + 2) != rel(0x2778d0c))
    return bb_fail(i, "bytes at @1746500 unexpected");
  // 1. NetPlayer
  static uint32_t holder[4];
  holder[0] = 0;
  if (!gcall(0, 0xd61090, 0, {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(holder))}, res) || !holder[0])
    return bb_fail(i, "NetPlayer factory");
  uint32_t np = holder[0], dobj = np + 0x30;
  bb.np = np;
  if (!gcall(2, 0x8c0580, dom, {dobj}, res) || res != dobj) return bb_fail(i, "publish");
  if (!gcall(2, 0x836d40, dom, {dobj}, res)) return bb_fail(i, "activate");
  bb.handle = np_handle(np);
  int skin = bb.skin >= 0 ? bb.skin : bot_pick_skin(i, pnp);
  if (skin < 0) skin = pnp ? rdb(pnp + 0xb8b8) : 0x48;
  bb.skin_used = skin;
  *reinterpret_cast<uint8_t*>(np + 0xb8b8) = static_cast<uint8_t>(skin);
  *reinterpret_cast<uint8_t*>(np + 0xb3a2) = 1;
  // 2. join like a peer: name, OnCreated (adds it to the match player list), states 1..6, with the character
  //    pick (C2S_Skin_WantToSelectSkin's host handler) at the character-select step
  if (!gcall(2, 0xd03200, np, {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(bb.name))}, res)) return bb_fail(i, "SetName");
  if (!gcall(2, 0xd14450, dobj, {}, res)) return bb_fail(i, "OnCreated");
  for (uint32_t s = 1; s <= 6; ++s) {
    if (!gcall(2, 0xd5a7b0, np, {s}, res)) return bb_fail(i, "state setter");
    if (s == 2) bb.picked = bot_skin_pick(bb.handle, skin);
  }
  // 3. the look's assets: the body build (@592f60) only starts once they're loaded, so load them first
  uint32_t sm = rd(rel(0x26a4988));
  if (sm && gcall(2, 0x7bb6a0, sm, {static_cast<uint32_t>(skin)}, res) && !(res & 0xff)) {
    gcall(2, 0x7d08f0, sm, {static_cast<uint32_t>(skin), 1, 0}, res);
    bb.frame0 = g_frames.load();
    snprintf(bb.msg, sizeof bb.msg, "np %08x handle %08x joined, loading look %02x", np, bb.handle, skin);
    bb.state = 6;
    return;
  }
  bb_build_body(i);
}

// 4. body: patch the remote flag to 0 and keep the "local player entity" store from firing
void bb_build_body(int i) {
  BotBuild& bb = g_bbs[i];
  uint32_t res, np = bb.np;
  const unsigned char* st = reinterpret_cast<const unsigned char*>(rel(0x1746500));
  uint32_t hud = rd(rd(rel(0x26a78d8)) + 0xc);
  bb.hud_before = hud ? rdb(hud + 0x99) : 0;
  memcpy(bb.save1746500, st, 6);
  uint8_t zero = 0;
  static const uint8_t nops[6] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
  code_write(rel(0xaacf4e), &zero, 1);
  code_write(rel(0x1746500), nops, 6);
  bb.patched = true;
  bb.ref0 = rd(np + 0x44);
  if (!gcall(2, 0xd66c70, np, {}, res)) return bb_fail(i, "body build @d66c70 faulted");
  bb.frame0 = g_frames.load();
  snprintf(bb.msg, sizeof bb.msg, "np %08x handle %08x joined, waiting for the body", np, bb.handle);
  bb.state = 2;
}

void bb_body_ready(int i) {
  BotBuild& bb = g_bbs[i];
  uint32_t res;
  uint8_t one = 1;
  code_write(rel(0xaacf4e), &one, 1);
  code_write(rel(0x1746500), bb.save1746500, 6);
  bb.patched = false;
  uint32_t ref = rd(bb.np + 0x44);
  uint32_t e = rd(ref);
  if (!e || rd(e) != rel(0x2290b00)) return bb_fail(i, "no body entity after the build");
  bb.ent = e;
  if (rd(rel(0x2778d0c)) != bb.pent) {  // shouldn't happen with the NOP, but keep the player "local"
    uint32_t pe = bb.pent;
    code_write(rel(0x2778d0c), &pe, 4);
  }
  bb.bhv = rd(rd(e + 0x74) + 0x58);
  // place it 3 m from the player; slot i at angle i * 360/7 from the player's x row, so bots don't stack
  float m[16];
  memcpy(m, reinterpret_cast<const void*>(bb.pent + 0x10), 64);
  float ang = 6.2831853f * static_cast<float>(i) / kMaxBots;
  float ca = cosf(ang), sa = sinf(ang);
  m[12] += 3 * (ca * m[0] + sa * m[4]);
  m[13] += 3 * (ca * m[1] + sa * m[5]);
  m[14] += 0.05f;
  // with a route graph (nav build / bot routes on): move the spot onto the main walkable part, so a bot doesn't
  // start inside a wall or on a roof nothing connects to
  if (const NavGraph* g = nav_graph_any()) {
    g_nav_busy.fetch_add(1);
    int t = g->main_comp >= 0 ? nav_nearest_in(g, g->main_comp, m[12], m[13], m[14], 30.0f) : -1;
    if (t >= 0) {
      m[12] = g->c[t * 3];
      m[13] = g->c[t * 3 + 1];
      m[14] = g->c[t * 3 + 2] + 0.1f;
    }
    g_nav_busy.fetch_sub(1);
  }
  alignas(16) static float mat[16];
  memcpy(mat, m, 64);
  gcall(2, 0x1762d70, e, {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mat)), 1}, res);
  // fallback: if the build still hid the compass/lock HUD, show it again
  uint32_t hud = rd(rd(rel(0x26a78d8)) + 0xc);
  if (hud && !bb.hud_before && rdb(hud + 0x99) == 1) {
    gcall(2, 0xfee700, hud, {0}, res);
    uint32_t gm = gm_get();
    if (gm) *reinterpret_cast<uint8_t*>(gm + 0x2ac) = 1;
  }
  if (!bb_install_hooks()) return bb_fail(i, "task/camera hooks");
  bb.got_bot_task = 0;
  bb.got_player_q = 0;
  bb.got_cam = 0;
  bb.want_task = 1;
  bb.want_cam = 1;
  bb.frame0 = g_frames.load();
  snprintf(bb.msg, sizeof bb.msg, "body %08x (bc %u, Bhv %08x), finding task", e, rdb(e + 0xbc), bb.bhv);
  bb.state = 3;
}

void bb_finish(int i) {
  BotBuild& bb = g_bbs[i];
  BotDrv& b = g_bots[i];
  uint32_t T = bb.got_bot_task.load(), Q = bb.got_player_q.load(), C = bb.got_cam.load();
  bb.want_task = 0;
  bb.want_cam = 0;
  if (!T || !Q || !readable(Q, 0x700)) return bb_fail(i, "bot task or pad not found");
  void* k = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!k) return bb_fail(i, "alloc");
  uint32_t K = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(k));
  memcpy(k, reinterpret_cast<void*>(Q), 0x700);
  memset(reinterpret_cast<void*>(K + 0x20), 0, 0x17);
  memset(reinterpret_cast<void*>(K + 0x230), 0, 0x20);
  *reinterpret_cast<uint32_t*>(T + 0xd0) = K;
  b.go = false;
  b.follow = 0;
  b.auto_target = 0;
  b.task = T;
  b.pad = K;
  b.ent = bb.ent;
  b.player = bb.pent;
  b.cam_init = false;
  b.camst = C && readable(C + 0x90, 0x48) ? C : 0;
  bb.task = T;
  bb.q = Q;
  snprintf(bb.msg, sizeof bb.msg, "READY np %08x handle %08x ent %08x task %08x pad %08x cam %08x", bb.np, bb.handle,
           bb.ent, T, K, b.camst);
  bb.state = 5;
  CLOG_I("bots: #%d %s %s", i, bb.name, bb.msg);
  g_brick_refresh = true;  // let the target brick pick it up
  bb_done(i);
}

// ---- contracts: who may kill whom ----
// Global table [@26af3d0] (array object: +0 records, word +6 & 0x3fff = count), 0x30-byte records
// {+0 hunter handle, +4 target handle, +8 kind (0 normal), +c state (0 active, 1 pending), +28 flag}.
// The kill search (@e725a0) only offers targets of records whose hunter is the character's player
// handle (via @5259f0 -> @c25740), so a bot without a record never starts a kill.
// AddContract = stdcall @653b60(hunter, target, float delay 0, char flag 0) (what Training uses, @b7f019).
// In Wanted the host's target brick (above) assigns them through @653bf0.
uint32_t contract_target(uint32_t hunter) {  // first active target of a hunter, 0 = none
  uint32_t arr = rd(rel(0x26af3d0));
  uint32_t recs = arr ? rd(arr) : 0, cnt = arr ? (rdw(arr + 6) & 0x3fff) : 0;
  for (uint32_t i = 0; hunter && i < cnt && i < 64 && readable(recs + i * 0x30, 0x30); ++i) {
    const uint32_t* r = reinterpret_cast<const uint32_t*>(recs + i * 0x30);
    if (r[0] == hunter && r[3] == 0) return r[1];
  }
  return 0;
}

// The body entity of a player handle: match list entry -> NetPlayer -> NP+44 entity ref -> entity.
uint32_t entity_of_handle(uint32_t h) {
  if (!h) return 0;
  uint32_t gm = gm_get();
  int idx = gm_index(gm, h);
  if (idx >= 0) {
    uint32_t np = rd(rd(rd(gm + 0x938) + idx * 4));
    uint32_t e = np ? rd(rd(np + 0x44)) : 0;
    if (e && rd(e) == rel(0x2290b00)) return e;
  }
  if (h == np_handle(user_np())) return rd(rel(0x2778d0c));
  return 0;
}

void bb_contract_tick(int i) {
  BotBuild& bb = g_bbs[i];
  uint32_t req = bb.contract_req.exchange(0);
  if (!req) return;
  uint32_t res;
  uint32_t bh = bb.handle, uh = np_handle(user_np());
  if (!bh) { snprintf(bb.cmsg, sizeof bb.cmsg, "FAILED: no bot (run bot add first)"); return; }
  uint32_t targets[8], n = 0;
  if (req != 0xffffffff) {
    targets[n++] = req;
  } else {
    uint32_t arr = rd(rel(0x26af3d0));
    uint32_t recs = arr ? rd(arr) : 0, cnt = arr ? (rdw(arr + 6) & 0x3fff) : 0;
    for (uint32_t k = 0; k < cnt && n < 8 && readable(recs + k * 0x30, 0x30); ++k) {
      const uint32_t* r = reinterpret_cast<const uint32_t*>(recs + k * 0x30);
      if (r[0] == uh && r[3] == 0) targets[n++] = r[1];
    }
    if (!n) { snprintf(bb.cmsg, sizeof bb.cmsg, "FAILED: you (%08x) have no active contract to copy", uh); return; }
  }
  int ok = 0;
  for (uint32_t k = 0; k < n; ++k)
    if (gcall(1, 0x653b60, 0, {bh, targets[k], 0, 0}, res)) ++ok;
  snprintf(bb.cmsg, sizeof bb.cmsg, "bot %08x: %d of %u contract(s) added (first target %08x); see: contracts", bh, ok, n,
           targets[0]);
}

void cmd_contracts(Out& o) {
  uint32_t arr = rd(rel(0x26af3d0));
  if (!arr || !readable(arr, 8)) { o.f("no contract table\n"); return; }
  uint32_t recs = rd(arr), cnt = *reinterpret_cast<const uint16_t*>(arr + 6) & 0x3fff;
  uint32_t uh = np_handle(user_np());
  o.f("%u contract(s); you %08x\n", cnt, uh);
  for (uint32_t i = 0; i < cnt && i < 64; ++i) {
    if (!readable(recs + i * 0x30, 0x30)) break;
    const uint32_t* r = reinterpret_cast<const uint32_t*>(recs + i * 0x30);
    char l0[32], l1[32];
    handle_label(l0, sizeof l0, r[0], uh);
    handle_label(l1, sizeof l1, r[1], uh);
    o.f("  hunter %08x%s target %08x%s kind %u state %u flag %u\n", r[0], l0, r[1], l1, r[2], r[3],
        rdb(recs + i * 0x30 + 0x28));
  }
}

// ---- bot auto: every ready bot hunts its own active contract target (game thread, every ~0.25 s) ----
std::atomic<bool> g_auto{false};
uint32_t g_auto_frame = 0;
void auto_tick() {
  if (!g_auto.load(std::memory_order_relaxed)) return;
  uint32_t f = g_frames.load();
  if (f - g_auto_frame < 15) return;
  g_auto_frame = f;
  for (int i = 0; i < kMaxBots; ++i) {
    BotDrv& b = g_bots[i];
    if (!bot_ready(i) || !b.pad) continue;
    uint32_t t = contract_target(g_bbs[i].handle);
    uint32_t e = entity_of_handle(t);
    if (e && e != b.ent) {
      if (b.follow != e || !b.go) {
        bot_begin(b);
        b.follow = e;
        b.run = true;
        b.go = true;
      }
      b.auto_target = t;
    } else if (b.auto_target) {
      b.auto_target = 0;
      bot_halt(b);
    }
  }
}

// ---- Training: a bot kill of your target counts as "your target is gone" (bot vipfix on|off|share) ----
// Training's target brick (GBrick_TrainingTargets, vt @2238790, update @c6f700 -> @c384f0) asks for a new VIP
// (C2S_FindOrSpawnVipInLimits, requester = you via @e23890) only from its script handler "TestVipKilledByMe"
// @c2db30, and only when the kill's attacker handle (esi, from @de50d0(event+24)) == your handle ([ebp+8]),
// check at @c2dbf4. Training is a solo mode: it has no "someone else killed your target" path, so after a bot
// kill nobody asks for a new VIP. With vipfix on, the ref-release call at @c2dbef (just before that check)
// goes through a stub that also turns esi into your handle when the attacker is the selected bot. The handler
// then frees the VIP's skin (A2S_UpdateVIPSkinList) and re-arms the request (state +74 = 1, timer +90 =
// RetryRequestTime +88), so you get a new target. `share` also copies your active targets to the bot.
uint32_t g_vf_bot = 0xffffffff, g_vf_seen = 0, g_vf_hits = 0, g_vf_att = 0, g_vf_vic = 0;
uint8_t* g_vf_stub = nullptr;
uint8_t g_vf_save[5];
bool g_vf_on = false, g_vf_share = false;
uint32_t g_vf_frame = 0;

uint32_t vf_bot_handle() {
  uint32_t bh = g_bbs[g_sel.load()].handle;
  return bh ? bh : 0xffffffff;
}

bool vf_set(bool on, Out& o) {
  uint32_t site = rel(0xc2dbef);
  if (!on) {
    if (g_vf_on) code_write(site, g_vf_save, 5);
    g_vf_on = false;
    return true;
  }
  if (g_vf_on) return true;
  if (rdb(site) != 0xe8 || site + 5 + rd(site + 1) != rel(0x4c2cf0)) {
    o.f("error: bytes at @c2dbef unexpected\n");
    return false;
  }
  if (!g_vf_stub)
    g_vf_stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x100, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  if (!g_vf_stub) { o.f("error: alloc\n"); return false; }
  auto A = [](const void* x) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(x)); };
  uint8_t* p = g_vf_stub;
  auto b1 = [&](uint8_t v) { *p++ = v; };
  auto b4 = [&](uint32_t v) { memcpy(p, &v, 4); p += 4; };
  uint32_t S = A(g_vf_stub);
  b1(0xe8); b4(rel(0x4c2cf0) - (S + 5));     // call @4c2cf0 (the original call, ecx = ref holder)
  b1(0xff); b1(0x05); b4(A(&g_vf_seen));     // inc [seen]
  b1(0x89); b1(0x35); b4(A(&g_vf_att));      // mov [att], esi   attacker handle
  b1(0x89); b1(0x1d); b4(A(&g_vf_vic));      // mov [vic], ebx   victim handle
  b1(0x3b); b1(0x35); b4(A(&g_vf_bot));      // cmp esi, [bot]
  b1(0x75); b1(0x09);                        // jne ret
  b1(0xff); b1(0x05); b4(A(&g_vf_hits));     // inc [hits]
  b1(0x8b); b1(0x75); b1(0x08);              // mov esi, [ebp+8]  (your handle)
  b1(0xc3);                                  // ret
  FlushInstructionCache(GetCurrentProcess(), g_vf_stub, static_cast<SIZE_T>(p - g_vf_stub));
  g_vf_bot = vf_bot_handle();
  memcpy(g_vf_save, reinterpret_cast<const void*>(site), 5);
  uint8_t j[5] = {0xe8};
  uint32_t d = S - (site + 5);
  memcpy(j + 1, &d, 4);
  code_write(site, j, 5);
  g_vf_on = true;
  return true;
}

// game thread, every second: keep the bot handle fresh; with share, give the bot your targets when it has none
void vf_tick() {
  if (!g_vf_on) return;
  uint32_t f = g_frames.load();
  if (f - g_vf_frame < 60) return;
  g_vf_frame = f;
  g_vf_bot = vf_bot_handle();
  BotBuild& sb = g_bbs[g_sel.load()];
  if (!g_vf_share || g_vf_bot == 0xffffffff || sb.contract_req.load()) return;
  uint32_t uh = np_handle(user_np());
  if (contract_target(uh) && !contract_target(g_vf_bot)) sb.contract_req = 0xffffffff;
}

void bb_tick() {
  vf_tick();
  for (int i = 0; i < kMaxBots; ++i) bb_contract_tick(i);
  if (g_brick_want_hook.exchange(false)) brick_hook_install();
  int bi = g_building.load();
  if (bi < 0) {
    if (static_cast<int32_t>(g_frames.load() - g_build_after) >= 0)
      for (int i = 0; i < kMaxBots; ++i)
        if (g_bbs[i].state.load() == 1) {
          g_building = i;
          bb_start(i);
          break;
        }
  } else {
    BotBuild& bb = g_bbs[bi];
    switch (bb.state.load()) {
      case 2: {
        uint32_t ref = rd(bb.np + 0x44);
        if (ref != bb.ref0 && ref && rd(ref)) {
          bb_body_ready(bi);
        } else if (!rdb(bb.np + 0xb3a1) && (g_frames.load() - bb.frame0) % 15 == 14) {
          uint32_t res;  // the build didn't start (look still loading, or the spawner was busy): try again
          gcall(2, 0xd66c70, bb.np, {}, res);
        }
        else if (g_frames.load() - bb.frame0 > 300) bb_fail(bi, "body did not appear within ~5 s");
        break;
      }
      case 6: {  // waiting for the look's assets
        uint32_t sm = rd(rel(0x26a4988)), res = 0;
        if ((g_frames.load() - bb.frame0) % 15 == 0 && sm &&
            gcall(2, 0x7bb6a0, sm, {static_cast<uint32_t>(bb.skin_used)}, res) && (res & 0xff))
          bb_build_body(bi);
        else if (g_frames.load() - bb.frame0 > 1200) bb_fail(bi, "look didn't load within ~20 s");
        break;
      }
      case 3: case 4:
        if (bb.got_bot_task.load() && bb.got_player_q.load() && bb.got_cam.load()) bb_finish(bi);
        else if (g_frames.load() - bb.frame0 > 180) bb_finish(bi);
        break;
      default: bb_done(bi); break;
    }
  }
  auto_tick();
}

// ---- navmesh (research, for bot routes): the game's NavMeshManager objects ----
// NavMeshManager (vt @2272ce8, 0xb0 bytes, load @14410d0, clone @145f8b0); one per loaded map part:
//   +20 NavMesh array (0xc0 each), count word +26 & 0x3fff; +28 MetaLink array (0x24 each), count +2e;
//   +30 array of u16 pairs (count +36); +10 / +18 u16 arrays (counts +16 / +1e); +70 u16 id; +80 / +90 vec4.
// NavMesh (load @17e7870): +0 vertices (vec4), +4 count; +c triangles (0x14 each), +10 count; +18 u16 vertex
//   indices (3 per triangle), +1c count; +24 u8 array, +28 count; +30 vec4; +40 bounds {min xyz, max xyz, f};
//   +64 / +68 refs; +6c flags.
// Triangle (load @1634050 + @162b810): +4 u16, +6 3 x s16 neighbour in the same mesh across edge q = vertex q ->
//   q+1 (negative -28..-30 = open edge), +c u16* refs, +10..+13 u8 counts (their sum = number of refs).
// MetaLink (load @163dd70): +0 ref, +4 / +6 packed element refs {2, 8, 6 bits}, +8 6-byte elements
//   {u16 triangle, u16 mesh, u16 manager id (+70)} (count +c, +e = count | 0x4000); they join ground to ledges,
//   so they are climbs / jumps / drops (first live dump: 1565 links join 186 walkable parts into 55),
//   +10 12-byte elements (count +16), +18 u16 type bits {7, 5, 4}, +20 flags.
// `nav` lists them, `nav at` finds the triangle under a point, `nav dump <file>` writes everything as text so
// routes can be worked out offline before the bot code uses them.
int nav_find(uint32_t* out, int max) {
  uint32_t vt = rel(0x2272ce8);
  int found = 0;
  MEMORY_BASIC_INFORMATION mbi;
  for (uint64_t p = 0x10000; p < 0xffff0000ull && found < max;) {
    if (!VirtualQuery(reinterpret_cast<void*>(static_cast<uintptr_t>(p)), &mbi, sizeof mbi)) break;
    uint64_t next = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mbi.BaseAddress)) + mbi.RegionSize;
    if (next <= p) break;
    if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && (mbi.Protect & PAGE_READWRITE) && !(mbi.Protect & PAGE_GUARD)) {
      const uint32_t* w = static_cast<const uint32_t*>(mbi.BaseAddress);
      size_t n = mbi.RegionSize / 4;
      for (size_t i = 0; i + 0x2c < n && found < max; ++i) {
        if (w[i] != vt) continue;
        uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&w[i]));
        uint32_t meshes = rdw(a + 0x26) & 0x3fff, arr = rd(a + 0x20);
        if (meshes == 0 || meshes > 4096 || !readable(arr, meshes * 0xc0)) continue;
        out[found++] = a;
      }
    }
    p = next;
  }
  return found;
}

struct NavTri {
  uint32_t mgr, mesh, tri;
  float z;
};
// The triangle under (x, y) closest to z, using the vertex positions as stored (world coordinates if they are).
bool nav_at(const uint32_t* mgrs, int nm, float x, float y, float z, NavTri& best) {
  bool any = false;
  float bestdz = 1e9f;
  for (int m = 0; m < nm; ++m) {
    uint32_t arr = rd(mgrs[m] + 0x20), meshes = rdw(mgrs[m] + 0x26) & 0x3fff;
    for (uint32_t k = 0; k < meshes; ++k) {
      uint32_t nm_ = arr + k * 0xc0;
      const float* bb = reinterpret_cast<const float*>(nm_ + 0x40);
      if (!readable(nm_, 0xc0) || x < bb[0] - 0.5f || x > bb[3] + 0.5f || y < bb[1] - 0.5f || y > bb[4] + 0.5f) continue;
      uint32_t verts = rd(nm_), nv = rd(nm_ + 4), nt = rd(nm_ + 0x10), idx = rd(nm_ + 0x18);
      if (!readable(verts, nv * 16) || !readable(idx, nt * 6) || nt > 200000) continue;
      const uint16_t* ix = reinterpret_cast<const uint16_t*>(idx);
      for (uint32_t t = 0; t < nt; ++t) {
        uint16_t i0 = ix[t * 3], i1 = ix[t * 3 + 1], i2 = ix[t * 3 + 2];
        if (i0 >= nv || i1 >= nv || i2 >= nv) continue;
        const float* a = reinterpret_cast<const float*>(verts + i0 * 16);
        const float* b = reinterpret_cast<const float*>(verts + i1 * 16);
        const float* c = reinterpret_cast<const float*>(verts + i2 * 16);
        float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
        if (fabsf(d) < 1e-6f) continue;
        float l0 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
        float l1 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
        float l2 = 1 - l0 - l1;
        if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f) continue;
        float tz = l0 * a[2] + l1 * b[2] + l2 * c[2];
        if (fabsf(tz - z) < bestdz) {
          bestdz = fabsf(tz - z);
          best = {mgrs[m], k, t, tz};
          any = true;
        }
      }
    }
  }
  return any;
}

// ---- routes: A* over the navmesh triangles (graph code in navgraph.h) ----
// The graph is built from the navmesh managers on the console thread (`nav build`, or `bot routes on`) and
// published with one pointer swap; bots plan on the game thread.
std::atomic<NavGraph*> g_nav{nullptr};
NavGraph* g_nav_old = nullptr;  // freed at the next build (a bot may still be using it this frame)
std::atomic<bool> g_routes{false};

NavGraph* nav_build(Out& o) {
  uint32_t t0 = GetTickCount();
  uint32_t mgrs[64];
  int nm = nav_find(mgrs, 64);
  NavInput in;
  // graph triangle index of (manager id, mesh, triangle), for the meta link elements
  std::unordered_map<uint64_t, int> tri_of;
  auto tkey = [](uint32_t id, uint32_t mesh, uint32_t t) {
    return (static_cast<uint64_t>(id & 0xffff) << 32) | (static_cast<uint64_t>(mesh & 0xffff) << 16) | (t & 0xffff);
  };
  for (int m = 0; m < nm; ++m) {
    uint32_t arr = rd(mgrs[m] + 0x20), meshes = rdw(mgrs[m] + 0x26) & 0x3fff, id = rdw(mgrs[m] + 0x70);
    for (uint32_t k = 0; k < meshes; ++k) {
      uint32_t ms = arr + k * 0xc0;
      uint32_t verts = rd(ms), nv = rd(ms + 4), nt = rd(ms + 0x10), idx = rd(ms + 0x18);
      if (nv > 200000 || nt > 200000 || !readable(verts, nv * 16) || !readable(idx, nt * 6)) continue;
      const uint16_t* ix = reinterpret_cast<const uint16_t*>(idx);
      for (uint32_t t = 0; t < nt; ++t) {
        uint16_t i[3] = {ix[t * 3], ix[t * 3 + 1], ix[t * 3 + 2]};
        if (i[0] >= nv || i[1] >= nv || i[2] >= nv) continue;
        tri_of[tkey(id, k, t)] = static_cast<int>(in.tv.size() / 9);
        for (int j = 0; j < 3; ++j) {
          const float* v = reinterpret_cast<const float*>(verts + i[j] * 16);
          in.tv.push_back(v[0]);
          in.tv.push_back(v[1]);
          in.tv.push_back(v[2]);
        }
      }
    }
  }
  // meta links (climbs, jumps, drops): +8 elements of 6 bytes {u16 triangle, u16 mesh, u16 manager id}, count +c
  for (int m = 0; m < nm; ++m) {
    uint32_t arr = rd(mgrs[m] + 0x28), nl = rdw(mgrs[m] + 0x2e) & 0x3fff;
    if (nl > 20000 || !readable(arr, nl * 0x24)) continue;
    for (uint32_t l = 0; l < nl; ++l) {
      uint32_t lk = arr + l * 0x24, el = rd(lk + 8), ne = rdw(lk + 0xc);
      if (!ne || ne > 1000 || !readable(el, ne * 6)) continue;
      std::vector<int> v;
      for (uint32_t e = 0; e < ne; ++e) {
        auto it = tri_of.find(tkey(rdw(el + e * 6 + 4), rdw(el + e * 6 + 2), rdw(el + e * 6)));
        if (it != tri_of.end()) v.push_back(it->second);
      }
      if (v.size() >= 2) in.links.push_back(std::move(v));
    }
  }
  NavGraph* g = nav_build_graph(in);
  g->managers = nm;
  g->build_ms = GetTickCount() - t0;
  o.f("navmesh graph: %d managers, %d triangles, %d walk links, %d seams, %d jumps (from %d meta links), %d parts "
      "(%d on foot), grid %dx%d of %.0f m, %u ms\n",
      nm, g->tris, g->links, g->seams, g->jumps, g->metalinks, g->comps, g->walk_comps, g->gw, g->gh, g->cell,
      g->build_ms);
  return g;
}

void nav_publish(NavGraph* g) {
  NavGraph* old = g_nav.exchange(g);
  for (int i = 0; i < 50 && g_nav_busy.load(); ++i) Sleep(2);  // let a plan on the old graph finish
  delete g_nav_old;  // the one before: nobody can still hold it
  g_nav_old = old;
}

const NavGraph* nav_graph_any() { return g_nav.load(); }
const NavGraph* nav_current() { return g_routes.load(std::memory_order_relaxed) ? g_nav.load() : nullptr; }

void nav_hex(Out& o, uint32_t a, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) o.f("%02x", rdb(a + i));
}

// `skins [file]`: the game's character (skin) table, for naming bot characters. Master list =
// [@26b64fc]: +14 array of refs, +1a u16 count; ref {+0 data, +8 sign bit = loaded}; data +c = skin id
// (the id C2S_Skin_WantToSelectSkin and NetPlayer SkinData carry). Prints each id with the
// readable strings its first 0x100 bytes point to (names / paths) and the raw head.
void cmd_skins(const std::vector<std::string>& a, Out& o) {
  uint32_t list = rd(rel(0x26b64fc));
  if (!list || !readable(list, 0x1c)) { o.f("no skin table yet (be in the menus or a match)\n"); return; }
  uint32_t arr = rd(list + 0x14), n = rdw(list + 0x1a) & 0x3fff;
  Out b;
  b.f("# acr skin table: %u entries\n", n);
  for (uint32_t i = 0; i < n && readable(arr + i * 4, 4); ++i) {
    uint32_t ref = rd(arr + i * 4);
    if (!readable(ref, 12)) continue;
    uint32_t data = (rd(ref + 8) & 0x80000000u) ? rd(ref) : 0;
    if (!data || !readable(data, 0x100)) { b.f("[%u] not loaded\n", i); continue; }
    b.f("[%u] id %u (0x%02x) at %08x:", i, rd(data + 0xc), rd(data + 0xc), data);
    for (uint32_t off = 0; off < 0x100; off += 4) {
      uint32_t p = rd(data + off);
      if (!readable(p, 4)) continue;
      const char* c = reinterpret_cast<const char*>(p);
      int len = 0;
      while (len < 64 && readable(p + len, 1) && c[len] >= 0x20 && c[len] < 0x7f) ++len;
      if (len >= 4 && readable(p + len, 1) && c[len] == 0) b.f(" +%x \"%.*s\"", off, len, c);
    }
    b.f("\n   ");
    nav_hex(b, data, 0xd0);
    b.f("\n   ids:");
    // Object ids (e.g. the character's weapon, 0f1d89 for the Count) sit behind the record's
    // pointers: list every value of that size up to 3 pointers deep with its path.
    struct Node { uint32_t at; int depth; std::string path; };
    std::vector<Node> todo = {{data, 0, ""}};
    std::vector<uint32_t> seen = {data};
    for (size_t k = 0; k < todo.size() && k < 400; ++k) {
      Node nd = todo[k];
      uint32_t size = nd.depth ? 0x40 : 0xd0;
      for (uint32_t off = 0; off < size && readable(nd.at + off, 4); off += 4) {
        uint32_t v = rd(nd.at + off);
        char step[16];
        snprintf(step, sizeof step, "+%x", off);
        if (v >= 0x40000 && v < 0x200000) b.f(" %s%s=%06x", nd.path.c_str(), step, v);
        else if (nd.depth < 3 && v >= 0x1000000 && !(v & 3) && readable(v, 0x10) &&
                 std::find(seen.begin(), seen.end(), v) == seen.end()) {
          seen.push_back(v);
          todo.push_back({v, nd.depth + 1, nd.path + step + ">"});
        }
      }
    }
    b.f("\n");
  }
  if (a.size() >= 2) {
    FILE* f = fopen(a[1].c_str(), "wb");
    if (!f) { o.f("error: can't write %s\n", a[1].c_str()); return; }
    fwrite(b.s.data(), 1, b.s.size(), f);
    fclose(f);
    o.f("%u skins written to %s\n", n, a[1].c_str());
  } else {
    o.s += b.s;
  }
}

void cmd_nav(const std::vector<std::string>& a, Out& o) {
  uint32_t mgrs[64];
  int nm = nav_find(mgrs, 64);
  uint32_t pe = rd(rel(0x2778d0c));
  float px = 0, py = 0, pz = 0;
  if (pe && readable(pe + 0x40, 12)) {
    const float* p = reinterpret_cast<const float*>(pe + 0x40);
    px = p[0]; py = p[1]; pz = p[2];
  }
  if (a.size() >= 2 && a[1] == "build") {
    NavGraph* g = nav_build(o);
    nav_publish(g);
    o.f("graph in use%s\n", g_routes ? " by the bots" : " (bots use it after: bot routes on)");
    return;
  }
  if (a.size() >= 5 && a[1] == "route") {
    const NavGraph* g = g_nav.load();
    if (!g) { o.f("no graph (nav build)\n"); return; }
    float s[3] = {px, py, pz}, e[3] = {strtof(a[2].c_str(), nullptr), strtof(a[3].c_str(), nullptr), strtof(a[4].c_str(), nullptr)};
    int sa = nav_locate(g, s[0], s[1], s[2], 2.5f, true), ea = nav_locate(g, e[0], e[1], e[2], 2.5f, true);
    NavAStar w;
    std::vector<float> r;
    std::vector<uint8_t> jf;
    int exp = 0;
    uint32_t t0 = GetTickCount();
    bool ok = nav_route(g, w, s, e, r, &exp, &jf);
    o.f("from triangle %d (part %d) to %d (part %d): %s, %d expanded, %u ms\n", sa, sa >= 0 ? g->comp[sa] : -1, ea,
        ea >= 0 ? g->comp[ea] : -1, ok ? "route" : "NO ROUTE", exp, GetTickCount() - t0);
    float len = 0, prev[3] = {s[0], s[1], s[2]};
    for (size_t i = 0; i + 2 < r.size(); i += 3) {
      float dx = r[i] - prev[0], dy = r[i + 1] - prev[1], dz = r[i + 2] - prev[2];
      len += sqrtf(dx * dx + dy * dy + dz * dz);
      if (i / 3 < 40) o.f("  %.1f %.1f %.1f%s\n", r[i], r[i + 1], r[i + 2], i / 3 < jf.size() && jf[i / 3] ? "  freerun" : "");
      memcpy(prev, &r[i], 12);
    }
    if (ok) o.f("%zu waypoints, %.0f m\n", r.size() / 3, len);
    return;
  }
  if (a.size() >= 2 && a[1] == "at") {
    float x = px, y = py, z = pz;
    if (a.size() >= 5) { x = strtof(a[2].c_str(), nullptr); y = strtof(a[3].c_str(), nullptr); z = strtof(a[4].c_str(), nullptr); }
    NavTri t = {0, 0, 0, 0};
    if (!nav_at(mgrs, nm, x, y, z, t)) { o.f("no triangle under %.2f %.2f (%d managers)\n", x, y, nm); return; }
    uint32_t mesh = rd(t.mgr + 0x20) + t.mesh * 0xc0, tri = rd(mesh + 0xc) + t.tri * 0x14;
    o.f("%.2f %.2f %.2f: manager %08x mesh %u triangle %u z %.2f (dz %.2f) raw ", x, y, z, t.mgr, t.mesh, t.tri, t.z, z - t.z);
    nav_hex(o, tri, 0x14);
    o.f("\n");
    return;
  }
  if (a.size() >= 3 && a[1] == "dump") {
    FILE* f = fopen(a[2].c_str(), "wb");
    if (!f) { o.f("error: can't write %s\n", a[2].c_str()); return; }
    uint64_t lines = 0;
    fprintf(f, "# acr navmesh dump v1 (exe base %08x) player %.3f %.3f %.3f\n", game_delta() + 0x400000, px, py, pz);
    for (int m = 0; m < nm; ++m) {
      Out b;  // one manager at a time
      uint32_t g = mgrs[m];
      uint32_t meshes = rdw(g + 0x26) & 0x3fff, arr = rd(g + 0x20);
      uint32_t links = rdw(g + 0x2e) & 0x3fff, larr = rd(g + 0x28);
      const float* v80 = reinterpret_cast<const float*>(g + 0x80);
      b.f("mgr %08x id %u meshes %u links %u pairs %u a10 %u a18 %u b80 %g %g %g %g b90 %g %g %g %g\n", g, rdw(g + 0x70),
          meshes, links, rdw(g + 0x36) & 0x3fff, rdw(g + 0x16) & 0x3fff, rdw(g + 0x1e) & 0x3fff, v80[0], v80[1], v80[2],
          v80[3], v80[4], v80[5], v80[6], v80[7]);
      for (uint32_t k = 0; k < meshes; ++k) {
        uint32_t ms = arr + k * 0xc0;
        uint32_t verts = rd(ms), nv = rd(ms + 4), tris = rd(ms + 0xc), nt = rd(ms + 0x10), idx = rd(ms + 0x18),
                 ni = rd(ms + 0x1c), u8a = rd(ms + 0x24), nu = rd(ms + 0x28);
        const float* p30 = reinterpret_cast<const float*>(ms + 0x30);
        const float* bb = reinterpret_cast<const float*>(ms + 0x40);
        b.f("mesh %u verts %u tris %u idx %u u8 %u p30 %g %g %g %g bounds %g %g %g %g %g %g %g refs %08x %08x flags %02x %02x\n",
            k, nv, nt, ni, nu, p30[0], p30[1], p30[2], p30[3], bb[0], bb[1], bb[2], bb[3], bb[4], bb[5], bb[6],
            rd(ms + 0x64), rd(ms + 0x68), rdb(ms + 0x6c), rdb(ms + 0x6d));
        if (nv > 200000 || nt > 200000 || !readable(verts, nv * 16) || !readable(tris, nt * 0x14)) {
          b.f("# mesh %u unreadable\n", k);
          continue;
        }
        for (uint32_t i = 0; i < nv; ++i) {
          const float* v = reinterpret_cast<const float*>(verts + i * 16);
          b.f("v %.3f %.3f %.3f %g\n", v[0], v[1], v[2], v[3]);
        }
        for (uint32_t i = 0; i < nt; ++i) {
          uint32_t t = tris + i * 0x14;
          uint32_t refs = rd(t + 0xc), nr = rdb(t + 0x10) + rdb(t + 0x11) + rdb(t + 0x12) + rdb(t + 0x13);
          b.f("t ");
          nav_hex(b, t, 0x14);
          if (nr && readable(refs, nr * 2)) {
            b.f(" r");
            for (uint32_t r = 0; r < nr; ++r) b.f(" %u", reinterpret_cast<const uint16_t*>(refs)[r]);
          }
          b.f("\n");
        }
        if (readable(idx, ni * 2))
          for (uint32_t i = 0; i < ni; i += 24) {
            b.f("i");
            for (uint32_t j = i; j < ni && j < i + 24; ++j) b.f(" %u", reinterpret_cast<const uint16_t*>(idx)[j]);
            b.f("\n");
          }
        if (nu && readable(u8a, nu)) {
          b.f("u ");
          nav_hex(b, u8a, nu > 4096 ? 4096 : nu);
          b.f("\n");
        }
      }
      for (uint32_t l = 0; l < links && readable(larr + l * 0x24, 0x24); ++l) {
        uint32_t L = larr + l * 0x24;
        b.f("link %u ", l);
        nav_hex(b, L, 0x24);
        uint32_t e8 = rd(L + 8), n8 = rdw(L + 0xe) & 0x3fff, e10 = rd(L + 0x10), n10 = rdw(L + 0x16) & 0x3fff;
        if (n8 && n8 < 256 && readable(e8, n8 * 6)) { b.f(" e8 "); nav_hex(b, e8, n8 * 6); }
        if (n10 && n10 < 256 && readable(e10, n10 * 12)) {
          b.f(" e10 ");
          nav_hex(b, e10, n10 * 12);
          for (uint32_t j = 0; j < n10; ++j) {  // each 12-byte element: +0 u16* list, +8 u8 count
            uint32_t lp = rd(e10 + j * 12), ln = rdb(e10 + j * 12 + 8);
            if (ln && readable(lp, ln * 4)) { b.f(" s%u ", j); nav_hex(b, lp, ln * 4); }
          }
        }
        b.f("\n");
      }
      for (size_t i = 0; i < b.s.size(); ++i) if (b.s[i] == '\n') ++lines;
      fwrite(b.s.data(), 1, b.s.size(), f);
    }
    fclose(f);
    o.f("%d manager(s) written to %s (%llu lines)\n", nm, a[2].c_str(), static_cast<unsigned long long>(lines));
    return;
  }
  o.f("%d navmesh manager(s); you at %.2f %.2f %.2f\n", nm, px, py, pz);
  if (const NavGraph* g = g_nav.load()) {
    int t = nav_locate(g, px, py, pz, 2.5f, false);
    o.f("graph: %d triangles, %d links, %d parts; you are on triangle %d (part %d); bot routes %s\n", g->tris,
        g->links, g->comps, t, t >= 0 ? g->comp[t] : -1, g_routes ? "on" : "off");
  }
  for (int m = 0; m < nm; ++m) {
    uint32_t g = mgrs[m], meshes = rdw(g + 0x26) & 0x3fff, arr = rd(g + 0x20);
    uint32_t tris = 0, verts = 0;
    float mn[3] = {1e9f, 1e9f, 1e9f}, mx[3] = {-1e9f, -1e9f, -1e9f};
    for (uint32_t k = 0; k < meshes; ++k) {
      uint32_t ms = arr + k * 0xc0;
      verts += rd(ms + 4);
      tris += rd(ms + 0x10);
      const float* bb = reinterpret_cast<const float*>(ms + 0x40);
      for (int c = 0; c < 3; ++c) { mn[c] = fminf(mn[c], bb[c]); mx[c] = fmaxf(mx[c], bb[3 + c]); }
    }
    bool in = px >= mn[0] && px <= mx[0] && py >= mn[1] && py <= mx[1];
    o.f("  %08x id %u: %u meshes, %u verts, %u tris, %u links, bounds %.0f %.0f %.0f .. %.0f %.0f %.0f%s\n", g,
        rdw(g + 0x70), meshes, verts, tris, rdw(g + 0x2e) & 0x3fff, mn[0], mn[1], mn[2], mx[0], mx[1], mx[2],
        in ? "  <- you" : "");
  }
}

// ---- bot names: acr-bots.txt in the game folder (one name per line, # comments; the server's bots.txt
// format works too: the first word of each line is the name), else the built-in roster ----
std::vector<std::string> bot_roster() {
  std::vector<std::string> names;
  FILE* f = _wfopen((g_game_dir + L"acr-bots.txt").c_str(), L"r");
  char line[256];
  while (f && fgets(line, sizeof line, f)) {
    std::string l = line;
    size_t s = l.find_first_not_of(" \t\r\n");
    if (s == std::string::npos || l[s] == '#') continue;
    size_t e = l.find_first_of(" \t\r\n", s);
    std::string n = l.substr(s, e == std::string::npos ? std::string::npos : e - s);
    if (n.back() == ':') continue;  // "looks:" line of the server roster
    names.push_back(n.substr(0, 19));
  }
  if (f) fclose(f);
  if (names.empty()) names = {"UltAss", "FNSlut", "DixieNormous", "BenDover", "EzioAuditore", "MajorNelson", "BendGen"};
  return names;
}

bool name_in_use(const std::string& n) {
  for (const BotBuild& bb : g_bbs) {
    int s = bb.state.load();
    if (s != 0 && s != -1 && n == bb.name) return true;
  }
  return false;
}

// Queues one build in a free slot; returns the slot or -1.
int bot_queue(const char* name, int skin) {
  for (int i = 0; i < kMaxBots; ++i) {
    BotBuild& bb = g_bbs[i];
    int s = bb.state.load();
    if (s != 0 && s != -1) continue;
    BotDrv& b = g_bots[i];
    b.go = false;
    b.follow = 0;
    b.auto_target = 0;
    b.task = b.ent = b.pad = 0;
    snprintf(bb.name, sizeof bb.name, "%s", name);
    bb.skin = skin;
    bb.np = bb.handle = bb.ent = bb.bhv = bb.task = bb.q = 0;
    bb.patched = false;
    bb.contract_req = 0;
    snprintf(bb.cmsg, sizeof bb.cmsg, "none");
    snprintf(bb.msg, sizeof bb.msg, "queued");
    bb.state = 1;
    return i;
  }
  return -1;
}

void cmd_bots(Out& o) {
  uint32_t gm = gm_get();
  uint32_t uh = np_handle(user_np());
  o.f("match players %u (you %08x, list #%d); building #%d; auto %s; killfix %s (kills as a bot %u)\n", gm_count(gm), uh,
      gm_index(gm, uh), g_building.load(), g_auto ? "on" : "off", g_kf_on ? "on" : "off", g_kf_hits.load());
  int shown = 0;
  for (int i = 0; i < kMaxBots; ++i) {
    const BotBuild& bb = g_bbs[i];
    const BotDrv& b = g_bots[i];
    if (bb.state.load() == 0) continue;
    ++shown;
    o.f("%c#%d %-13s %s", i == g_sel.load() ? '*' : ' ', i, bb.name, bb.msg);
    if (bb.skin_used >= 0) o.f("  look %02x%s", bb.skin_used, bb.picked ? "" : " (pick failed)");
    o.f("\n");
    if (!bb.np) continue;
    float x = 0, y = 0, z = 0;
    if (b.ent && readable(b.ent + 0x40, 12)) {
      const float* p = reinterpret_cast<const float*>(b.ent + 0x40);
      x = p[0]; y = p[1]; z = p[2];
    }
    uint32_t t = contract_target(bb.handle);
    char lt[32];
    handle_label(lt, sizeof lt, t, uh);
    o.f("     handle %08x list #%d state %u pos %.1f %.1f %.1f speed %.1f target %08x%s %s%s unstick %d (%u)\n",
        bb.handle, gm_index(gm, bb.handle), rdb(bb.np + 0xb720), x, y, z, b.speed, t, lt,
        b.go ? (b.follow ? "hunting" : "moving") : "idle", b.auto_target ? " (auto)" : "", b.unstick, b.unsticks);
    if (b.route_state)
      o.f("     route %s, waypoint %zu, plans %u (no route %u)\n", b.route_state == 1 ? "on the navmesh" : "none (straight)",
          b.ri, b.plans, b.plan_fails);
  }
  if (!shown) o.f("no bots (bot add [n])\n");
}

void cmd_targets(const std::vector<std::string>& a, size_t i0, Out& o) {
  if (a.size() > i0 && a[i0] == "refresh") g_brick_refresh = true;
  if (a.size() > i0 + 1 && a[i0] == "sync") g_brick_sync = a[i0 + 1] == "on";
  if (!g_brick_hook) g_brick_want_hook = true;
  uint32_t b = g_brick.load();
  if (!b) {
    o.f("target brick not seen yet (%s; it runs in modes with player targets, on the host)\n",
        g_brick_hook ? "hooked" : "hooking at the next frame");
    return;
  }
  if (rd(b) != rel(0x21d1440)) { o.f("target brick %08x is gone (match over?)\n", b); return; }
  uint32_t ents = rd(b + 0x68), n = rdw(b + 0x6e) & 0x3fff, uh = np_handle(user_np());
  o.f("target brick %08x: %u hunter(s), match players %u, rebuild flag %u, rebuilds asked %u, sync %s%s\n", b, n,
      gm_count(gm_get()), rdb(b + 0x90), g_brick_asks.load(), g_brick_sync ? "on" : "off",
      g_brick_refresh ? ", refresh queued" : "");
  for (uint32_t k = 0; k < n && k < 16; ++k) {
    uint32_t e = ents + k * 0x60;
    uint32_t h = rd(e), t = rd(e + 4);
    char lh[32], lt[32];
    handle_label(lh, sizeof lh, h, uh);
    handle_label(lt, sizeof lt, t, uh);
    o.f("  %08x%-15s -> %08x%-15s level %u\n", h, lh, t, lt, rdb(e + 0x19));
  }
}

// bot add [n] [skin...]     queue n bots (names from acr-bots.txt or the roster), built one after another
// bot build [name] [skin]  queue one bot with that name
// bots                      list every bot: handle, match list index, state, position, contract target
// bot sel <i>              select the bot that the commands below act on
// bot auto on|off          every bot hunts its own contract target (turns killfix on)
// bot targets [refresh|sync on|off]  the host's target brick (Wanted etc.): who hunts whom
// bot clear                forget all bot slots (after a match ended; nothing in the game is touched)
// bot pad <task> <Q>        give the task its own pad (copy of the live pad Q, inputs zeroed)
// bot ent <bot ent> <player ent>
// bot cam <C>              camera state (arg0 of @1461ab0): read the real camera yaw from C+90
// bot hunt <ent> [btn 20..3f] [range]  chase an entity, tap the button (default +21 LMB) when close
// bot goto <x> <y> [run]    steer to a point (stops within 0.8 m)
// bot contract [target]     give the bot a contract (default: copy your active targets)
// bot skip <site> <ecx|arg0> <off> <bhv|ent> [ret]  skip one call for the bot only (bisect) | off <site> | list
// bot killfix on|off       bot kills use the bot as killer (not the user's body)
// bot vipfix on|share|off  Training: a bot kill of your target gets you a new one (share: bot copies your targets)
// bot who                  show the "local player" slots (global + world table) vs user/bot
// bot stop [all] | bot      status of the selected bot
void cmd_bot(const std::vector<std::string>& a, Out& o) {
  int si = g_sel.load();
  BotDrv& g_bot = g_bots[si];
  BotBuild& g_bb = g_bbs[si];
  if (a.size() >= 2 && a[1] == "add") {
    int n = a.size() > 2 ? atoi(a[2].c_str()) : 1;
    if (n < 1 || n > kMaxBots) { o.f("error: 1..%d bots\n", kMaxBots); return; }
    std::vector<std::string> roster = bot_roster();
    int queued = 0;
    for (int k = 0; k < n; ++k) {
      int skin = -1;
      if (a.size() > 3 + static_cast<size_t>(k)) {
        uint32_t sk;
        if (!eval(a[3 + k], sk, o)) return;
        skin = static_cast<int>(sk & 0xff);
      }
      std::string name;
      for (const std::string& r : roster)
        if (!name_in_use(r)) { name = r; break; }
      if (name.empty()) {
        char nb[20];
        for (int j = 1; j < 100; ++j) {
          snprintf(nb, sizeof nb, "Bot%d", j);
          if (!name_in_use(nb)) break;
        }
        name = nb;
      }
      int slot = bot_queue(name.c_str(), skin);
      if (slot < 0) { o.f("no free slot (max %d bots)\n", kMaxBots); break; }
      o.f("#%d %s queued%s\n", slot, name.c_str(), skin >= 0 ? "" : " (your outfit)");
      ++queued;
    }
    if (queued) o.f("%d bot(s) queued, built one after another (~3 s each); check with: bots\n", queued);
  } else if (a.size() >= 2 && a[1] == "build") {
    int skin = -1;
    if (a.size() > 3) { uint32_t sk; if (!eval(a[3], sk, o)) return; skin = static_cast<int>(sk & 0xff); }
    std::string name = a.size() > 2 ? a[2] : "UltAss";
    int slot = bot_queue(name.c_str(), skin);
    if (slot < 0) { o.f("no free slot (max %d bots)\n", kMaxBots); return; }
    g_sel = slot;
    o.f("#%d '%s' queued and selected (check progress with: bot)\n", slot, name.c_str());
  } else if (a.size() >= 3 && a[1] == "sel") {
    int i = atoi(a[2].c_str());
    if (i < 0 || i >= kMaxBots) { o.f("error: 0..%d\n", kMaxBots - 1); return; }
    g_sel = i;
    o.f("selected #%d %s (%s)\n", i, g_bbs[i].name, g_bbs[i].msg);
  } else if (a.size() >= 3 && a[1] == "auto") {
    bool on = a[2] == "on";
    if (on && !kf_set(true, o)) return;
    g_auto = on;
    if (!on)
      for (BotDrv& b : g_bots)
        if (b.auto_target) { b.auto_target = 0; bot_halt(b); }
    o.f("auto %s%s\n", on ? "on: every bot hunts its own contract target" : "off", on ? " (killfix on)" : "");
  } else if (a.size() >= 3 && a[1] == "routes") {
    bool on = a[2] == "on";
    if (on && !g_nav.load()) nav_publish(nav_build(o));
    g_routes = on;
    o.f("routes %s\n", on ? "on: bots follow navmesh routes where the mesh connects (rebuild: nav build)" : "off (straight + unstick)");
  } else if (a.size() >= 2 && a[1] == "targets") {
    cmd_targets(a, 2, o);
  } else if (a.size() >= 2 && a[1] == "clear") {
    if (g_building.load() >= 0) { o.f("a build is running; try again in a few seconds\n"); return; }
    g_auto = false;
    for (int i = 0; i < kMaxBots; ++i) {
      bot_halt(g_bots[i]);
      g_bots[i].task = g_bots[i].ent = g_bots[i].pad = 0;
      g_bbs[i].state = 0;
      g_bbs[i].handle = g_bbs[i].np = g_bbs[i].ent = 0;
      snprintf(g_bbs[i].msg, sizeof g_bbs[i].msg, "empty");
    }
    g_sel = 0;
    o.f("all bot slots cleared\n");
  } else if (a.size() >= 4 && a[1] == "pad") {
    uint32_t task, q;
    if (!eval(a[2], task, o) || !eval(a[3], q, o)) return;
    if (!readable(q, 0x700) || !readable(task + 0xd0, 4)) { o.f("error: task or Q not readable\n"); return; }
    void* k = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!k) { o.f("error: alloc\n"); return; }
    uint32_t K = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(k));
    memcpy(k, reinterpret_cast<void*>(q), 0x700);
    memset(reinterpret_cast<void*>(K + 0x20), 0, 0x17);
    memset(reinterpret_cast<void*>(K + 0x230), 0, 0x20);
    uint32_t old = *reinterpret_cast<uint32_t*>(task + 0xd0);
    g_bot.task = task;
    g_bot.pad = K;
    *reinterpret_cast<uint32_t*>(task + 0xd0) = K;
    o.f("pad %08x (task+d0 was %08x, +640 %08x)\n", K, old, *reinterpret_cast<uint32_t*>(K + 0x640));
  } else if (a.size() >= 4 && a[1] == "ent") {
    if (!eval(a[2], g_bot.ent, o) || !eval(a[3], g_bot.player, o)) return;
    g_bot.cam_init = false;
    o.f("bot ent %08x player ent %08x\n", g_bot.ent, g_bot.player);
  } else if (a.size() >= 3 && a[1] == "cam") {
    if (!eval(a[2], g_bot.camst, o)) return;
    if (g_bot.camst && !readable(g_bot.camst + 0x90, 0x48)) { o.f("error: not readable\n"); g_bot.camst = 0; return; }
    if (g_bot.camst) {
      const float* c = reinterpret_cast<const float*>(g_bot.camst + 0x90);
      o.f("camera state %08x look %.3f %.3f %.3f yaw %.1f deg\n", g_bot.camst, c[0], c[1], c[2],
          atan2f(c[1], c[0]) * 57.2958f);
    } else {
      o.f("camera state off (learning from motion)\n");
    }
  } else if (a.size() >= 3 && a[1] == "hunt") {
    uint32_t e;
    if (!eval(a[2], e, o)) return;
    if (!readable(e + 0x40, 12)) { o.f("error: target not readable\n"); return; }
    g_bot.auto_target = 0;
    g_bot.follow = e;
    g_bot.run = true;
    if (a.size() >= 4) { uint32_t b; if (eval(a[3], b, o) && b >= 0x20 && b < 0x40) g_bot.atk_off = b; }
    if (a.size() >= 5) g_bot.atk_range = strtof(a[4].c_str(), nullptr);
    bot_begin(g_bot);
    g_bot.go = true;
    o.f("#%d hunt %08x (button +%x within %.1f m)\n", si, e, g_bot.atk_off, g_bot.atk_range);
  } else if (a.size() >= 4 && a[1] == "goto") {
    g_bot.auto_target = 0;
    g_bot.follow = 0;
    g_bot.tx = strtof(a[2].c_str(), nullptr);
    g_bot.ty = strtof(a[3].c_str(), nullptr);
    g_bot.run = a.size() > 4 && a[4] == "run";
    bot_begin(g_bot);
    g_bot.go = true;
    o.f("#%d goto %.2f %.2f%s\n", si, g_bot.tx, g_bot.ty, g_bot.run ? " run" : "");
  } else if (a.size() >= 2 && a[1] == "contract") {
    uint32_t t = 0xffffffff;
    if (a.size() >= 3 && !eval(a[2], t, o)) return;
    snprintf(g_bb.cmsg, sizeof g_bb.cmsg, "queued");
    g_bb.contract_req = t;
    o.f("#%d contract request queued (%s); check with: bot\n", si, t == 0xffffffff ? "copy your targets" : "given target");
  } else if (a.size() >= 3 && a[1] == "skip") {
    cmd_skip(a, o);
  } else if (a.size() >= 3 && a[1] == "killfix") {
    if (kf_set(a[2] == "on", o))
      o.f("killfix %s (kill-site calls seen %u, returned a bot %u)\n", g_kf_on ? "on" : "off", g_kf_seen.load(),
          g_kf_hits.load());
  } else if (a.size() >= 2 && a[1] == "vipfix") {
    if (a.size() >= 3) {
      bool share = a[2] == "share";
      if (!vf_set(a[2] == "on" || share, o)) return;
      g_vf_share = share;
    }
    o.f("vipfix %s%s (Training kill events seen %u, bot kills counted as yours %u, last attacker %08x victim %08x, "
        "bot %08x)\n",
        g_vf_on ? "on" : "off", g_vf_on && g_vf_share ? " + share" : "", g_vf_seen, g_vf_hits, g_vf_att, g_vf_vic,
        g_vf_bot);
  } else if (a.size() >= 2 && a[1] == "who") {
    // "local player" slots: the global @2778d0c and the world's per-pad table [[W+5bc]+4][pad index]
    // (read by @de5220/@1740fb0, used by the kill action @f6bbc0 and local-only Bhv updates).
    uint32_t w = 0;
    gcall(0, 0x139e430, 0, {}, w);
    uint32_t idx = rd(rd(rel(0x2795cb8)) + 0x24);
    uint32_t tbl = w ? rd(rd(w + 0x5bc) + 4) : 0;
    o.f("@2778d0c %08x  world %08x pad index %u  table %08x:", rd(rel(0x2778d0c)), w, idx, tbl);
    for (uint32_t i = 0; i < 4 && tbl; ++i) o.f(" %08x", rd(tbl + i * 4));
    o.f("\nuser ent %08x  bots:", g_bb.pent);
    for (const BotDrv& b : g_bots)
      if (b.ent) o.f(" %08x", b.ent);
    o.f("\n");
  } else if (a.size() >= 2 && a[1] == "stop") {
    bool all = a.size() > 2 && a[2] == "all";
    if (all) g_auto = false;
    for (int i = 0; i < kMaxBots; ++i)
      if (all || i == si) {
        g_bots[i].auto_target = 0;
        bot_halt(g_bots[i]);
      }
    o.f("stopped %s\n", all ? "all bots (auto off)" : "the selected bot");
  } else {
    float x = 0, y = 0;
    if (g_bot.ent && readable(g_bot.ent + 0x40, 8)) {
      x = reinterpret_cast<const float*>(g_bot.ent + 0x40)[0];
      y = reinterpret_cast<const float*>(g_bot.ent + 0x40)[1];
    }
    o.f("#%d %s: %s\ncontract: %s\n", si, g_bb.name, g_bb.msg, g_bb.cmsg);
    o.f("pad %08x ent %08x pos %.2f %.2f target %.2f %.2f go %d cam %.0f deg (%s) speed %.2f ticks %u\n", g_bot.pad,
        g_bot.ent, x, y, g_bot.tx, g_bot.ty, g_bot.go ? 1 : 0, g_bot.cam * 57.2958f, g_bot.camst ? "live" : "learned",
        g_bot.speed, g_bot.ticks.load());
    o.f("(all bots: bots)\n");
  }
}

const char kHelp[] =
    "addresses: hex (running), @hex (exe preferred base), $ (last result), [x] (dword at x), a+b, a-b\n"
    "base                      module base and ASLR delta\n"
    "r <a> [n]                 hex dump (default 64 bytes)\n"
    "d <a> [n]                 dwords with code/data notes (default 16)\n"
    "f <a> [n]                 floats\n"
    "s <a>                     C string\n"
    "w <a> <hex bytes>         write bytes      wd <a> <dword>      wf <a> <float>...\n"
    "call [now] cdecl|std|this <fn> [ecx] args...   runs on the game thread during a match ('now' = console thread); f:1.5 = float arg\n"
    "alloc [n]                 zeroed scratch memory\n"
    "scan <dword> [max]        find a value (e.g. a vtable) in heap memory\n"
    "hook <fn> <steal> [name]  log every call (args, ecx, callers)   hooks   hlog [n] [name]   hon|hoff <i|name|all>\n"
    "watch <slot0-3> <a> <1|2|4> <w|rw>   hardware watchpoint (who writes/reads a field)   watch <slot> off   wlog   wclear\n"
    "vpad bind <hook> <task> <Q> | vpad axes <x> <y> [camx camy] | vpad btn <i> <0|1> | vpad off   virtual pad for one character\n"
    "bot add [n] [skin...]     add up to 7 bots (names from acr-bots.txt), built one after another   bots   list them\n"
    "bot sel <i> | bot auto on|off | bot targets [refresh|sync on|off] | bot clear   select / hunt own targets / Wanted target list / forget\n"
    "bot build [name] [skin] | bot pad <task> <Q> | bot ent <ent> <player ent> | bot cam <C> | bot hunt <ent> [btn] [range] | bot goto <x> <y> [run] | bot stop [all] | bot   (selected bot)\n"
    "hdump <i|name> <arg|ecx|off> [bytes] [deref off]   keep payload bytes   hcap <file>|off   stream records to a file\n"
    "netlog <file> [skip,names|none] | netlog off | netlog   log every game message sent and delivered (names + payload)\n"
    "animlog <file> | animlog off | animlog   log the animations and movement of every player's body\n"
    "peerlog <file> | peerlog off | peerlog   log every UDP datagram (peer address) and the plaintext PRUDP payloads\n"
    "msgs                      message names registered so far\n"
    "doclasses [methods]       Net-Z object classes (id = handle >> 22), data sets, method names\n"
    "contracts                 the contract table   targets [refresh]   bot contract [target]   bot who   bot killfix on|off   bot vipfix on|share|off   bot skip ...\n"
    "nav | nav at [x y z] | nav dump <file>   the game's navmesh: managers, triangle under a point, text dump of it all\n"
    "tp <x> <y> [z]            put your own character there (without z: on the ground), on your own server only\n"
    "skins [file]                  the game's character table (ids + names) for bot characters\n"
    "profile | profile level 50 | prestige 3 | xp <n> | credits <n>   show or change your own profile on the server you are on\n"
    "nav build | nav route <x> <y> <z> | bot routes on|off   route graph from the navmesh, test a route from you, bots follow routes\n"
    "frames                    game frames seen (GameMode.Update)\n"
    "quit\n";

// tp <x> <y> [z]: puts your own character there, facing the same way. Entity::SetTransform (@1762d70) is what
// moves the visible body; writing the position alone does not.
void cmd_tp(const std::vector<std::string>& a, Out& o) {
  uint32_t me = rd(rel(0x2778d0c));
  if (a.size() < 3) { o.f("usage: tp <x> <y> [z]   (without z: the navmesh's ground there)\n"); return; }
  int mine[3];
  if (!profile_now(mine)) { o.f("error: tp only works while you are signed in on your own server\n"); return; }
  if (!me || !readable(me + 0x10, 64)) { o.f("error: you have no character right now\n"); return; }
  alignas(16) static float m[16];
  memcpy(m, reinterpret_cast<const void*>(me + 0x10), 64);
  float x = strtof(a[1].c_str(), nullptr), y = strtof(a[2].c_str(), nullptr), z = m[14];
  if (a.size() > 3) {
    z = strtof(a[3].c_str(), nullptr);
  } else {
    if (!g_nav.load()) nav_publish(nav_build(o));
    const NavGraph* g = g_nav.load();
    int t = g ? nav_locate(g, x, y, z, 50.0f, false) : -1;
    if (t < 0) { o.f("error: no ground at %.1f, %.1f; give z too\n", x, y); return; }
    z = nav_height_in(g, t, x, y) + 0.1f;
  }
  o.f("from %.2f %.2f %.2f to %.2f %.2f %.2f\n", m[12], m[13], m[14], x, y, z);
  m[12] = x, m[13] = y, m[14] = z;
  char ent[16], mat[16];
  snprintf(ent, sizeof ent, "%08x", me);
  snprintf(mat, sizeof mat, "%08x", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(m)));
  cmd_call({"call", "this", "@1762d70", ent, mat, "1"}, o);
}

std::string run(const std::string& line) {
  Out o;
  std::vector<std::string> a = split(line);
  if (a.empty()) return "";
  const std::string& c = a[0];
  if (c == "help") o.s = kHelp;
  else if (c == "base") o.f("base=%08x delta=%08x\n", game_delta() + 0x400000, game_delta());
  else if (c == "r") cmd_dump(a, o, false);
  else if (c == "d") cmd_dump(a, o, true);
  else if (c == "f") cmd_floats(a, o);
  else if (c == "s") cmd_str(a, o);
  else if (c == "w") cmd_write(a, o);
  else if (c == "wd") cmd_wd(a, o);
  else if (c == "wf") cmd_wf(a, o);
  else if (c == "call") cmd_call(a, o);
  else if (c == "alloc") cmd_alloc(a, o);
  else if (c == "scan") cmd_scan(a, o);
  else if (c == "hook") cmd_hook(a, o);
  else if (c == "hooks") cmd_hooks(o);
  else if (c == "hlog") cmd_hlog(a, o);
  else if (c == "hdump") cmd_hdump(a, o);
  else if (c == "hcap") cmd_hcap(a, o);
  else if (c == "hon") cmd_hset(a, o, true);
  else if (c == "hoff") cmd_hset(a, o, false);
  else if (c == "watch") cmd_watch(a, o);
  else if (c == "vpad") cmd_vpad(a, o);
  else if (c == "bot") cmd_bot(a, o);
  else if (c == "contracts") cmd_contracts(o);
  else if (c == "bots") cmd_bots(o);
  else if (c == "tp") cmd_tp(a, o);
  else if (c == "targets") cmd_targets(a, 1, o);
  else if (c == "nav") cmd_nav(a, o);
  else if (c == "skins") cmd_skins(a, o);
  else if (c == "profile") o.s = profile_command(a);
  else if (c == "netlog") cmd_netlog(a, o);
  else if (c == "animlog") o.s += a.size() < 2 ? animlog_status() : a[1] == "off" ? animlog_stop() : animlog_start(a[1].c_str());
  else if (c == "peerlog") o.s += a.size() < 2 ? peerlog_status() : a[1] == "off" ? peerlog_stop() : peerlog_start(a[1].c_str());
  else if (c == "msgs") cmd_msgs(o);
  else if (c == "doclasses") cmd_doclasses(a, o);
  else if (c == "wlog") cmd_wlog(o);
  else if (c == "wclear") cmd_wclear(o);
  else if (c == "frames") o.f("%u\n", g_frames.load());
  else o.f("error: unknown command '%s' (try help)\n", c.c_str());
  return o.s;
}

// Runs a command with a fault guard (reads of bad pointers inside [x] etc).
std::string run_guarded(const std::string& line) {
  jmp_buf jb;
  std::string out;
  if (setjmp(jb) == 0) {
    t_guard = &jb;
    out = run(line);
    t_guard = nullptr;
  } else {
    char b[96];
    snprintf(b, sizeof b, "fault at %08x touching %08x\n", t_fault_eip, t_fault_addr);
    out = b;
  }
  return out;
}

DWORD WINAPI server_thread(void*) {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in sa = {};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(static_cast<u_short>(g_cfg.console_port));
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(ls, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0 || listen(ls, 1) != 0) {
    CLOG_E("console: can't listen on 127.0.0.1:%u", g_cfg.console_port);
    return 0;
  }
  CLOG_I("console: listening on 127.0.0.1:%u", g_cfg.console_port);
  for (;;) {
    SOCKET s = accept(ls, nullptr, nullptr);
    if (s == INVALID_SOCKET) continue;
    CLOG_I("console: client connected");
    std::string buf;
    char tmp[512];
    bool open = true;
    const char hello[] = "acr console - type help\n.\n";
    send(s, hello, sizeof hello - 1, 0);
    while (open) {
      int n = recv(s, tmp, sizeof tmp, 0);
      if (n <= 0) break;
      buf.append(tmp, n);
      size_t nl;
      while ((nl = buf.find('\n')) != std::string::npos) {
        std::string line = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "quit") { open = false; break; }
        CLOG_I("console> %s", line.c_str());
        std::string out = run_guarded(line) + ".\n";
        send(s, out.data(), static_cast<int>(out.size()), 0);
      }
    }
    closesocket(s);
    CLOG_I("console: client left");
  }
}

// [Debug] Autorun: console commands run once at start (one per line, # comments), output to acr-client.log.
// [Debug] NetLog: start the message log (netlog) at start, so a PC without a console session still captures.
// [Debug] PeerLog, AnimLog: the same for the peer packet log (peerlog) and the animation log (animlog).
void autorun() {
  if (!g_cfg.autorun.empty()) {
    std::wstring p = g_cfg.autorun;
    if (p.size() < 2 || p[1] != L':') p = g_game_dir + p;
    FILE* f = _wfopen(p.c_str(), L"r");
    if (!f) CLOG_W("console: autorun file not found");
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
      std::string l = line;
      while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
      if (l.empty() || l[0] == '#') continue;
      std::string out = run_guarded(l);
      CLOG_I("autorun> %s\n%s", l.c_str(), out.c_str());
    }
    if (f) fclose(f);
  }
  if (!g_cfg.net_log.empty()) {
    std::string path = g_cfg.net_log;
    if (path.size() < 2 || path[1] != ':') path = narrow(g_game_dir) + path;  // relative = in the game folder
    std::string cmd = "netlog \"" + path + "\"" + (g_cfg.net_log_skip.empty() ? "" : " " + g_cfg.net_log_skip);
    std::string out = run_guarded(cmd);
    CLOG_I("%s\n%s", cmd.c_str(), out.c_str());
  }
  if (!g_cfg.peer_log.empty()) {
    std::string path = g_cfg.peer_log;
    if (path.size() < 2 || path[1] != ':') path = narrow(g_game_dir) + path;
    CLOG_I("peerlog: %s", peerlog_start(path.c_str()).c_str());
  }
  if (!g_cfg.anim_log.empty()) {
    std::string path = g_cfg.anim_log;
    if (path.size() < 2 || path[1] != ':') path = narrow(g_game_dir) + path;
    CLOG_I("animlog: %s", animlog_start(path.c_str()).c_str());
  }
}

}  // namespace

void console_install() {
  InitializeCriticalSection(&g_qlock);
  g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  AddVectoredExceptionHandler(1, &guard_handler);
  InitializeCriticalSection(&g_wlock);
  AddVectoredExceptionHandler(1, &watch_handler);
  if (!hook_add(site::kGameModeUpdate, &on_frame, nullptr)) CLOG_W("console: no frame hook; only 'call now' works");
  static const HookSite kMsgReg = {"msgreg", 0x14b5ed0, 6, {0x55, 0x8b, 0xec, 0x8b, 0x4d, 0x08}, -1};
  if (!hook_add(kMsgReg, &on_msgreg, nullptr)) CLOG_W("console: no message-name hook");
  autorun();
  if (g_cfg.console) CreateThread(nullptr, 0, &server_thread, nullptr, 0, nullptr);
}

}  // namespace acrc
