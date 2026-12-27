// PunkBuster and bots.
//
// The host's PunkBuster module kicks a station it gets no answers from: @173f390(station index, reason) ->
// thiscall @e25e80(station, reason) sends O2O_SendMarkAsPbCheater and O2O_SendPunkBusterKick. Bots run by
// our server (src/bots/peer.cpp) are real Net-Z stations but cannot answer PunkBuster, so they were kicked
// about a minute after joining. The call at @173f45e goes through a stub that asks pb_should_skip(station)
// first: the kick is skipped (returns 1, as a sent kick does) when that station's player is a bot from the
// roster (acr-bots.txt, else the built-in names), or when the station has no player in the match yet.
#include "pb_bots.h"
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "config.h"
#include "hook.h"
#include "log.h"

namespace acrc {
namespace {

std::vector<std::string> g_names;
uint8_t* g_stub = nullptr;

uint32_t rd(uint32_t a) { return readable_bytes(reinterpret_cast<const void*>(a)) >= 4 ? *reinterpret_cast<const uint32_t*>(a) : 0; }
uint16_t rdw(uint32_t a) { return readable_bytes(reinterpret_cast<const void*>(a)) >= 2 ? *reinterpret_cast<const uint16_t*>(a) : 0; }

void load_names() {
  FILE* f = _wfopen((g_game_dir + L"acr-bots.txt").c_str(), L"r");
  char line[256];
  while (f && fgets(line, sizeof line, f)) {
    std::string l = line;
    size_t s = l.find_first_not_of(" \t\r\n");
    if (s == std::string::npos || l[s] == '#') continue;
    size_t e = l.find_first_of(" \t\r\n", s);
    std::string n = l.substr(s, e == std::string::npos ? std::string::npos : e - s);
    if (!n.empty() && n.back() != ':') g_names.push_back(n.substr(0, 19));
  }
  if (f) fclose(f);
  if (g_names.empty()) g_names = {"UltAss", "FNSlut", "DixieNormous", "BenDover", "EzioAuditore", "MajorNelson", "BendGen"};
}

bool is_bot(const char* name) {
  for (auto& n : g_names)
    if (_stricmp(n.c_str(), name) == 0) return true;
  return false;
}

extern "C" int __cdecl pb_should_skip(uint32_t station) {
  // Match player list: game mode manager [@26b52a8] +938 = entries {+0 NP, +4 handle, +8 pid}, count +93e.
  // A station's player handle is NetPlayer class (23 << 22) | one of its ids: ..01 in its first match, ..0a, ..0b in the
  // next ones. Stations get ids 0x100 apart.
  uint32_t gm = rd(game_addr(0x26b52a8));
  uint32_t arr = gm ? rd(gm + 0x938) : 0, n = gm ? (rdw(gm + 0x93e) & 0x3fff) : 0;
  uint32_t want = 0x05c00000u | (((station - 1) & 0x3fffu) << 8);
  for (uint32_t i = 0; i < n && i < 32; ++i) {
    uint32_t e = rd(arr + i * 4);
    if (!e || (rd(e + 4) & ~0xffu) != want) continue;
    uint32_t np = rd(e);
    char name[20] = {};
    if (np && readable_bytes(reinterpret_cast<const void*>(np + 0xb77a)) >= 20) memcpy(name, reinterpret_cast<const void*>(np + 0xb77a), 19);
    if (is_bot(name)) {
      CLOG_I("punkbuster: kick of bot %s (station %u) skipped", name, station);
      return 1;
    }
    CLOG_I("punkbuster: kicking %s (station %u)", name, station);
    return 0;
  }
  CLOG_I("punkbuster: kick of station %u skipped (no player of it in the match; a bot that has not spawned)", station);
  return 1;
}

}  // namespace

bool pb_bots_install() {
  load_names();
  uint32_t site = game_addr(0x173f45e), target = game_addr(0xe25e80);
  if (readable_bytes(reinterpret_cast<const void*>(site)) < 5 || *reinterpret_cast<const uint8_t*>(site) != 0xe8 ||
      site + 5 + *reinterpret_cast<const uint32_t*>(site + 1) != target) {
    CLOG_W("punkbuster: call site @173f45e not as expected; bots will be kicked");
    return false;
  }
  g_stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  if (!g_stub) return false;
  auto A = [](const void* x) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(x)); };
  uint8_t* p = g_stub;
  auto b1 = [&](uint8_t v) { *p++ = v; };
  auto b4 = [&](uint32_t v) { memcpy(p, &v, 4); p += 4; };
  // thiscall @e25e80(station, reason): [esp+4] station, [esp+8] reason, ecx this
  b1(0x51);                                          // push ecx
  b1(0xff); b1(0x74); b1(0x24); b1(0x08);            // push [esp+8]  (station)
  b1(0xe8); b4(A(reinterpret_cast<void*>(&pb_should_skip)) - (A(p) + 4));  // call pb_should_skip
  b1(0x83); b1(0xc4); b1(0x04);                      // add esp, 4
  b1(0x59);                                          // pop ecx
  b1(0x85); b1(0xc0);                                // test eax, eax
  b1(0x74); b1(0x08);                                // jz orig
  b1(0xb8); b4(1);                                   // mov eax, 1
  b1(0xc2); b1(0x08); b1(0x00);                      // ret 8
  b1(0xe9); b4(target - (A(p) + 4));                 // orig: jmp @e25e80
  FlushInstructionCache(GetCurrentProcess(), g_stub, static_cast<SIZE_T>(p - g_stub));
  uint8_t j[5] = {0xe8};
  uint32_t d = A(g_stub) - (site + 5);
  memcpy(j + 1, &d, 4);
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(site), 5, PAGE_EXECUTE_READWRITE, &old);
  memcpy(reinterpret_cast<void*>(site), j, 5);
  VirtualProtect(reinterpret_cast<void*>(site), 5, old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), 5);
  CLOG_I("punkbuster: bots (%u names) are never kicked when this PC hosts", static_cast<unsigned>(g_names.size()));
  return true;
}

}  // namespace acrc
