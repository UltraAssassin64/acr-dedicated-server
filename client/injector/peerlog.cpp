// Peer packet log, see peerlog.h. File format, one record per line:
//   <ms> <tid> S|R <ip:port> sock <s> ret @<site> len <n> <hex>      datagram sent / received (on the wire)
//   <ms> <tid> E|D rc4 <obj> ret @<site> len <n> <hex>               PRUDP payload plaintext: before RC4 encrypt /
//                                                                   after RC4 decrypt (compression byte first)
//   <ms> <tid> K rc4 <obj> len <n> <hex>                             key of that RC4 object (first use or change)
// Records longer than kMaxBytes are cut; the line then says "cut <n>".
// Hooks: the game's import slots for sendto (WS2_32 #20), recvfrom (#17), WSASendTo, WSARecvFrom and
// WSAGetOverlappedResult (Quazal's sockets are overlapped: @19821cb / @1982335 / @19823a9), and slots 1 / 3 (encrypt / decrypt a
// buffer in place) of Quazal::RC4Encryption's vtable @23777b8. The hooks stay in place after `peerlog off`; they
// only log while on.
#include "peerlog.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "hook.h"
#include "iat.h"

namespace acrc {
namespace {

constexpr uint32_t kRc4Vtable = 0x23777b8;  // Quazal::RC4Encryption::vftable (preferred base)
constexpr size_t kMaxBytes = 2048;
constexpr size_t kMaxQueued = 50000;

typedef int(WSAAPI* FnSendTo)(SOCKET, const char*, int, int, const sockaddr*, int);
typedef int(WSAAPI* FnRecvFrom)(SOCKET, char*, int, int, sockaddr*, int*);
typedef uint32_t(__fastcall* FnTC1)(uint32_t, uint32_t, uint32_t);
typedef int(WSAAPI* FnWSASendTo)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED,
                                 LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int(WSAAPI* FnWSARecvFrom)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, sockaddr*, LPINT, LPWSAOVERLAPPED,
                                   LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef BOOL(WSAAPI* FnWSAGetOverlappedResult)(SOCKET, LPWSAOVERLAPPED, LPDWORD, BOOL, LPDWORD);

FnSendTo g_sendto = nullptr;
FnRecvFrom g_recvfrom = nullptr;
FnWSASendTo g_wsasendto = nullptr;
FnWSARecvFrom g_wsarecvfrom = nullptr;
FnWSAGetOverlappedResult g_wsagor = nullptr;
uint32_t g_enc_orig = 0, g_dec_orig = 0;
bool g_installed = false;
int g_iat_hits = 0;

std::atomic<bool> g_on{false};
std::atomic<uint32_t> g_counts[6];  // S R E D K dropped
CRITICAL_SECTION g_lock;
bool g_lock_init = false;
std::vector<std::string> g_queue;
char g_path[260];
HANDLE g_thread = nullptr;

#ifdef _MSC_VER
#define PL_RET_ADDR() reinterpret_cast<uintptr_t>(_ReturnAddress())
#else
#define PL_RET_ADDR() reinterpret_cast<uintptr_t>(__builtin_return_address(0))
#endif

void push_line(std::string&& line, int kind) {
  EnterCriticalSection(&g_lock);
  if (g_queue.size() < kMaxQueued) {
    g_queue.push_back(std::move(line));
    g_counts[kind].fetch_add(1);
  } else {
    g_counts[5].fetch_add(1);
  }
  LeaveCriticalSection(&g_lock);
}

void append_hex(std::string& s, const uint8_t* p, size_t n) {
  static const char hx[] = "0123456789abcdef";
  size_t k = s.size();
  s.resize(k + 2 * n);
  for (size_t i = 0; i < n; ++i) {
    s[k + 2 * i] = hx[p[i] >> 4];
    s[k + 2 * i + 1] = hx[p[i] & 15];
  }
}

// Header "<ms> <tid> <kind> " + what, then "len n [cut m] hex".
void record(char kind, int idx, const char* what, const uint8_t* p, size_t n) {
  char head[200];
  size_t take = n > kMaxBytes ? kMaxBytes : n;
  if (p && readable_bytes(p) < take) take = readable_bytes(p);
  int hl = snprintf(head, sizeof head, "%lu %lu %c %s len %u ", GetTickCount(), GetCurrentThreadId(), kind, what,
                    static_cast<unsigned>(n));
  std::string s(head, hl > 0 ? static_cast<size_t>(hl) : 0);
  if (take < n) {
    char cut[32];
    snprintf(cut, sizeof cut, "cut %u ", static_cast<unsigned>(take));
    s += cut;
  }
  if (p && take) append_hex(s, p, take);
  push_line(std::move(s), idx);
}

void addr_text(const sockaddr* a, char* out, size_t n) {
  if (a && a->sa_family == AF_INET) {
    const auto* in = reinterpret_cast<const sockaddr_in*>(a);
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&in->sin_addr);
    snprintf(out, n, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], ntohs(in->sin_port));
  } else {
    snprintf(out, n, "-");
  }
}

int WSAAPI hk_sendto(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) {
  if (g_on.load(std::memory_order_relaxed) && buf && len > 0) {
    char a[48], what[120];
    addr_text(to, a, sizeof a);
    snprintf(what, sizeof what, "%s sock %x ret @%x", a, static_cast<unsigned>(s),
             game_unrelocate(static_cast<uint32_t>(PL_RET_ADDR())));
    record('S', 0, what, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(len));
  }
  return g_sendto(s, buf, len, flags, to, tolen);
}

int WSAAPI hk_recvfrom(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
  int r = g_recvfrom(s, buf, len, flags, from, fromlen);
  if (r > 0 && g_on.load(std::memory_order_relaxed)) {
    char a[48], what[120];
    addr_text(from, a, sizeof a);
    snprintf(what, sizeof what, "%s sock %x ret @%x", a, static_cast<unsigned>(s),
             game_unrelocate(static_cast<uint32_t>(PL_RET_ADDR())));
    record('R', 1, what, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(r));
  }
  return r;
}

// The game's Quazal sockets use overlapped WSASendTo / WSARecvFrom (@19821cb / @1982335) and collect received
// datagrams with WSAGetOverlappedResult (@19823a9). A pending receive remembers its buffer and source address
// until it completes.
struct PendingRecv {
  LPWSAOVERLAPPED ovl;
  SOCKET s;
  const uint8_t* buf;
  uint32_t cap;
  const sockaddr* from;
  uint32_t ret;
};
PendingRecv g_pend[64];

void log_wsabufs(char kind, int idx, SOCKET s, LPWSABUF b, DWORD n, size_t total, const sockaddr* a, uint32_t ret) {
  std::string data;
  for (DWORD i = 0; i < n && data.size() < total; ++i) {
    size_t take = b[i].len;
    if (data.size() + take > total) take = total - data.size();
    if (b[i].buf && take) data.append(b[i].buf, take);
  }
  char at[48], what[120];
  addr_text(a, at, sizeof at);
  snprintf(what, sizeof what, "%s sock %x ret @%x", at, static_cast<unsigned>(s), game_unrelocate(ret));
  record(kind, idx, what, reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

int WSAAPI hk_wsasendto(SOCKET s, LPWSABUF b, DWORD n, LPDWORD sent, DWORD flags, const sockaddr* to, int tolen,
                        LPWSAOVERLAPPED ovl, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
  if (g_on.load(std::memory_order_relaxed) && b) {
    size_t total = 0;
    for (DWORD i = 0; i < n; ++i) total += b[i].len;
    log_wsabufs('S', 0, s, b, n, total, to, static_cast<uint32_t>(PL_RET_ADDR()));
  }
  return g_wsasendto(s, b, n, sent, flags, to, tolen, ovl, cr);
}

int WSAAPI hk_wsarecvfrom(SOCKET s, LPWSABUF b, DWORD n, LPDWORD got, LPDWORD flags, sockaddr* from, LPINT fromlen,
                          LPWSAOVERLAPPED ovl, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
  uint32_t ret = static_cast<uint32_t>(PL_RET_ADDR());
  int r = g_wsarecvfrom(s, b, n, got, flags, from, fromlen, ovl, cr);
  if (!g_on.load(std::memory_order_relaxed) || !b || n < 1) return r;
  if (ovl) {  // completes now or later; logged when the game asks for the result
    EnterCriticalSection(&g_lock);
    int k = -1;
    for (int i = 0; i < 64; ++i)
      if (g_pend[i].ovl == ovl || (k < 0 && !g_pend[i].ovl)) {
        k = i;
        if (g_pend[i].ovl == ovl) break;
      }
    if (k >= 0) g_pend[k] = {ovl, s, reinterpret_cast<const uint8_t*>(b[0].buf), b[0].len, from, ret};
    LeaveCriticalSection(&g_lock);
  } else if (r == 0 && got && *got) {
    log_wsabufs('R', 1, s, b, n, *got, from, ret);
  }
  return r;
}

BOOL WSAAPI hk_wsagor(SOCKET s, LPWSAOVERLAPPED ovl, LPDWORD bytes, BOOL wait, LPDWORD flags) {
  BOOL r = g_wsagor(s, ovl, bytes, wait, flags);
  if (r && bytes && *bytes && g_on.load(std::memory_order_relaxed)) {
    PendingRecv p{};
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < 64; ++i)
      if (g_pend[i].ovl == ovl) {
        p = g_pend[i];
        g_pend[i].ovl = nullptr;
        break;
      }
    LeaveCriticalSection(&g_lock);
    if (p.ovl && p.buf) {
      char at[48], what[120];
      addr_text(p.from, at, sizeof at);
      snprintf(what, sizeof what, "%s sock %x ret @%x", at, static_cast<unsigned>(s), game_unrelocate(p.ret));
      size_t len = *bytes < p.cap ? *bytes : p.cap;
      record('R', 1, what, p.buf, len);
    }
  }
  return r;
}

// Keys seen per RC4 object (object, FNV hash of the key), so each key is logged once.
struct KeySeen {
  uint32_t obj, hash;
};
KeySeen g_keys[64];
int g_nkeys = 0;

void check_key(uint32_t self) {
  if (readable_bytes(reinterpret_cast<const void*>(self)) < 0x20) return;
  uint32_t b = *reinterpret_cast<const uint32_t*>(self + 0x18), e = *reinterpret_cast<const uint32_t*>(self + 0x1c);
  if (!b || e < b || e - b > 256) return;
  uint32_t n = e - b, h = 2166136261u;
  if (readable_bytes(reinterpret_cast<const void*>(b)) < n) return;
  for (uint32_t i = 0; i < n; ++i) h = (h ^ reinterpret_cast<const uint8_t*>(b)[i]) * 16777619u;
  EnterCriticalSection(&g_lock);
  int slot = -1;
  bool same = false;
  for (int i = 0; i < g_nkeys; ++i)
    if (g_keys[i].obj == self) {
      slot = i;
      same = g_keys[i].hash == h;
      break;
    }
  if (slot < 0) slot = g_nkeys < 64 ? g_nkeys++ : static_cast<int>(self % 64);
  g_keys[slot] = {self, h};
  LeaveCriticalSection(&g_lock);
  if (same) return;
  char what[64];
  snprintf(what, sizeof what, "rc4 %x", self);
  record('K', 4, what, reinterpret_cast<const uint8_t*>(b), n);
}

// Buffer: +8 data, +c size, +10 capacity (the game clamps size to capacity before the cipher).
bool buf_view(uint32_t buf, const uint8_t** p, size_t* n) {
  if (!buf || readable_bytes(reinterpret_cast<const void*>(buf)) < 0x14) return false;
  uint32_t d = *reinterpret_cast<const uint32_t*>(buf + 8), sz = *reinterpret_cast<const uint32_t*>(buf + 0xc),
           cap = *reinterpret_cast<const uint32_t*>(buf + 0x10);
  if (sz > cap) sz = cap;
  if (!d) return false;
  *p = reinterpret_cast<const uint8_t*>(d);
  *n = sz;
  return true;
}

void log_buf(char kind, int idx, uint32_t self, uint32_t buf, uint32_t ret) {
  const uint8_t* p;
  size_t n;
  if (!buf_view(buf, &p, &n)) return;
  char what[64];
  snprintf(what, sizeof what, "rc4 %x ret @%x", self, game_unrelocate(ret));
  record(kind, idx, what, p, n);
}

// thiscall(this, Buffer*) ret 4 == fastcall(ecx, edx, one stack argument).
uint32_t __fastcall hk_encrypt(uint32_t self, uint32_t, uint32_t buf) {
  if (g_on.load(std::memory_order_relaxed)) {
    check_key(self);
    log_buf('E', 2, self, buf, static_cast<uint32_t>(PL_RET_ADDR()));
  }
  return reinterpret_cast<FnTC1>(g_enc_orig)(self, 0, buf);
}

uint32_t __fastcall hk_decrypt(uint32_t self, uint32_t, uint32_t buf) {
  uint32_t r = reinterpret_cast<FnTC1>(g_dec_orig)(self, 0, buf);
  if (g_on.load(std::memory_order_relaxed)) {
    check_key(self);
    log_buf('D', 3, self, buf, static_cast<uint32_t>(PL_RET_ADDR()));
  }
  return r;
}

void put_slot(uint32_t a, uint32_t v) {
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(a), 4, PAGE_READWRITE, &old);
  InterlockedExchange(reinterpret_cast<volatile LONG*>(a), static_cast<LONG>(v));
  VirtualProtect(reinterpret_cast<void*>(a), 4, old, &old);
}

std::string install() {
  if (g_installed) return "";
  if (!g_lock_init) {
    InitializeCriticalSection(&g_lock);
    g_lock_init = true;
  }
  HMODULE game = GetModuleHandleA(nullptr);
  std::string err;
  void* o = nullptr;
  if (patch_import(game, "WS2_32.dll", "#20", reinterpret_cast<void*>(&hk_sendto), &o) ||
      patch_import(game, "WS2_32.dll", "sendto", reinterpret_cast<void*>(&hk_sendto), &o)) {
    g_sendto = reinterpret_cast<FnSendTo>(o);
    ++g_iat_hits;
  }
  o = nullptr;
  if (patch_import(game, "WS2_32.dll", "#17", reinterpret_cast<void*>(&hk_recvfrom), &o) ||
      patch_import(game, "WS2_32.dll", "recvfrom", reinterpret_cast<void*>(&hk_recvfrom), &o)) {
    g_recvfrom = reinterpret_cast<FnRecvFrom>(o);
    ++g_iat_hits;
  }
  o = nullptr;
  if (patch_import(game, "WS2_32.dll", "WSASendTo", reinterpret_cast<void*>(&hk_wsasendto), &o))
    g_wsasendto = reinterpret_cast<FnWSASendTo>(o);
  o = nullptr;
  if (patch_import(game, "WS2_32.dll", "WSARecvFrom", reinterpret_cast<void*>(&hk_wsarecvfrom), &o))
    g_wsarecvfrom = reinterpret_cast<FnWSARecvFrom>(o);
  o = nullptr;
  if (patch_import(game, "WS2_32.dll", "WSAGetOverlappedResult", reinterpret_cast<void*>(&hk_wsagor), &o))
    g_wsagor = reinterpret_cast<FnWSAGetOverlappedResult>(o);
  if (!g_wsasendto || !g_wsarecvfrom || !g_wsagor) err += " (WSASendTo/WSARecvFrom/WSAGetOverlappedResult import not found)";
  // The vtable's slots 1 and 3 must still be the game's in-place encrypt / decrypt (@1992160 / @1992190).
  uint32_t vt = game_addr(kRc4Vtable);
  if (readable_bytes(reinterpret_cast<const void*>(vt)) >= 0x10 &&
      *reinterpret_cast<const uint32_t*>(vt + 4) == game_addr(0x1992160) &&
      *reinterpret_cast<const uint32_t*>(vt + 0xc) == game_addr(0x1992190)) {
    g_enc_orig = *reinterpret_cast<const uint32_t*>(vt + 4);
    g_dec_orig = *reinterpret_cast<const uint32_t*>(vt + 0xc);
    put_slot(vt + 4, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&hk_encrypt)));
    put_slot(vt + 0xc, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&hk_decrypt)));
  } else {
    err = " (RC4 vtable not as expected: no plaintext records)";
  }
  if (!g_sendto || !g_recvfrom) err += " (sendto/recvfrom import not found)";
  g_installed = true;
  return err;
}

DWORD WINAPI writer(void*) {
  FILE* f = fopen(g_path, "ab");
  if (!f) {
    g_on = false;
    return 0;
  }
  fprintf(f, "# peerlog start, tick %lu, exe delta %x\n", GetTickCount(), game_delta());
  std::vector<std::string> batch;
  for (;;) {
    bool on = g_on.load();
    EnterCriticalSection(&g_lock);
    batch.swap(g_queue);
    LeaveCriticalSection(&g_lock);
    for (const std::string& l : batch) {
      fwrite(l.data(), 1, l.size(), f);
      fputc('\n', f);
    }
    batch.clear();
    fflush(f);
    if (!on) break;
    Sleep(50);
  }
  fprintf(f, "# peerlog stop, tick %lu, dropped %u\n", GetTickCount(), g_counts[5].load());
  fclose(f);
  return 0;
}

}  // namespace

std::string peerlog_status() {
  char b[300];
  snprintf(b, sizeof b, "peerlog %s%s%s: sent %u, received %u, encrypt %u, decrypt %u, keys %u, dropped %u\n",
           g_on ? "on, " : "off", g_on ? "file " : "", g_on ? g_path : "", g_counts[0].load(), g_counts[1].load(),
           g_counts[2].load(), g_counts[3].load(), g_counts[4].load(), g_counts[5].load());
  return b;
}

std::string peerlog_start(const char* path) {
  if (g_on) return std::string("error: already logging to ") + g_path + "\n";
  if (g_thread) {  // previous writer still finishing
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
    g_thread = nullptr;
  }
  std::string err = install();
  snprintf(g_path, sizeof g_path, "%s", path);
  EnterCriticalSection(&g_lock);
  g_nkeys = 0;  // log each key again in the new file
  LeaveCriticalSection(&g_lock);
  g_on = true;
  g_thread = CreateThread(nullptr, 0, &writer, nullptr, 0, nullptr);
  return "peerlog to " + std::string(g_path) + err + "\n";
}

std::string peerlog_stop() {
  if (!g_on) return "peerlog already off\n";
  g_on = false;
  if (g_thread) {
    WaitForSingleObject(g_thread, 3000);
    CloseHandle(g_thread);
    g_thread = nullptr;
  }
  return "peerlog off\n" + peerlog_status();
}

}  // namespace acrc
