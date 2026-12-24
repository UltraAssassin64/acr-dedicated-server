#include "animlog.h"
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
#include "hook.h"

namespace acrc {
namespace {

// thiscall(ActionComponent; Action*, flags, .., node, .., bool): a body starts an action.
const HookSite kPlayAction = {
    "Action.Play", 0x017537d0, 10, {0x55, 0x8b, 0xec, 0x0f, 0xb7, 0x15, 0x44, 0x65, 0x27, 0x02}, 6};
const HookSite kEveryFrame = {"Shop.Update", 0x00ba2380, 6, {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c}, -1};
const uint32_t kActionComponentVt = 0x02291618, kActionVt = 0x02272e1c, kAnimationVt = 0x022905e0;
const uint32_t kIdOf = 0x01df37a0;         // u32 thiscall(object): its id in the game's data files
const uint32_t kLocalEntity = 0x02778d0c;  // this PC's own body
const uint32_t kProfiles = 0x026ae03c;     // {context, table}[]; table + 4 + slot * 4 = state, +8 = high profile
const DWORD kOwnMs = 15, kOthersMs = 50, kFlushMs = 100;
const size_t kMaxQueue = 8u << 20;

struct Body {
  uint32_t component, entity;
  DWORD sampled;
};

CRITICAL_SECTION g_lock;
std::map<uint32_t, Body> g_bodies;       // by player handle; guarded by g_lock, as the next three
std::map<uint32_t, uint32_t> g_actions;  // object address -> id
std::map<uint32_t, int> g_listed;        // action id -> how often its line was written (-1 = complete)
std::string g_queue;
std::string g_profile;  // game thread only
std::atomic<bool> g_on{false};
std::atomic<uint32_t> g_plays{0}, g_samples{0}, g_dropped{0};
bool g_ready = false;
char g_path[MAX_PATH] = {};
HANDLE g_thread = nullptr;

// A body can be deleted, or changed by one of the game's worker threads, while we look at it. This fails instead
// of faulting then.
bool copy(uint32_t from, void* to, size_t n) {
  SIZE_T got = 0;
  return from >= 0x10000 &&
         ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(from), to, n, &got) && got == n;
}
uint32_t rd(uint32_t a) {
  uint32_t v = 0;
  return copy(a, &v, 4) ? v : 0;
}
template <class T>
T at(const unsigned char* p, unsigned off) {
  T v;
  memcpy(&v, p + off, sizeof v);
  return v;
}

void add(std::string& s, const char* fmt, ...) {
  char b[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  s += b;
}

void put(const std::string& line) {
  EnterCriticalSection(&g_lock);
  if (g_queue.size() < kMaxQueue) {
    g_queue += line;
    g_queue += '\n';
  } else {
    ++g_dropped;
  }
  LeaveCriticalSection(&g_lock);
}

// Only for objects that are certainly alive. Takes a lock of the game, so never call it while holding g_lock.
uint32_t id_of(uint32_t object) {
  using Fn = uint32_t(__thiscall*)(void*);
  return object ? reinterpret_cast<Fn>(game_addr(kIdOf))(reinterpret_cast<void*>(object)) : 0;
}

// The player a body belongs to, 0 for the crowd.
uint32_t player_of(uint32_t entity) {
  uint32_t object = rd(entity + 0xb8);
  uint32_t fn = object ? rd(rd(object) + 0x10) : 0;
  if (!fn || !game_code_address(fn)) return 0;
  using Fn = uint32_t(__thiscall*)(void*);
  uint32_t handle = reinterpret_cast<Fn>(fn)(reinterpret_cast<void*>(object));
  return handle >> 22 == 0x17 ? handle : 0;
}

// The action's groups of animations. False while some of them are not loaded.
bool describe(uint32_t action, uint32_t id, std::string& s) {
  unsigned char a[0x28];
  if (!copy(action, a, sizeof a)) return false;
  bool complete = true;
  add(s, "A %x f%x", id, at<uint32_t>(a, 0x20));
  unsigned groups = at<uint16_t>(a, 0x1a) & 0x3fff;
  for (unsigned g = 0; g < groups && g < 16; ++g) {
    uint32_t group = rd(at<uint32_t>(a, 0x14) + g * 4);
    unsigned char b[0x0c];
    if (!copy(group, b, sizeof b)) continue;
    add(s, " g%u:", g);
    unsigned n = at<uint16_t>(b, 0x0a) & 0x3fff;
    for (unsigned i = 0; i < n && i < 32; ++i) {
      uint32_t anim = rd(rd(at<uint32_t>(b, 4) + i * 4));
      bool loaded = anim && rd(anim) == game_addr(kAnimationVt);
      float len = 0;
      if (loaded) copy(anim + 0x0c, &len, 4);
      add(s, "%s%x=%.3f", i ? "," : "", loaded ? id_of(anim) : 0, len);
      complete = complete && loaded;
    }
  }
  return complete;
}

void on_play(void*, const uint32_t* regs) {
  if (!g_on) return;
  uint32_t component = regs[7];
  const uint32_t* args = reinterpret_cast<const uint32_t*>(regs[4]) + 1;
  uint32_t action = args[0], entity = rd(component + 8);
  if (!entity || rd(component) != game_addr(kActionComponentVt)) return;
  uint32_t player = player_of(entity);
  if (!player) return;
  uint32_t id = action && rd(action) == game_addr(kActionVt) ? id_of(action) : 0;
  EnterCriticalSection(&g_lock);
  Body& b = g_bodies[player];
  if (b.component != component) b = Body{component, entity, 0};
  bool list = false;
  if (id) {
    g_actions[action] = id;
    int& listed = g_listed[id];
    list = listed >= 0 && listed < 5;
    if (list) ++listed;
  }
  LeaveCriticalSection(&g_lock);
  if (list) {
    std::string s;
    bool complete = describe(action, id, s);
    if (complete) {
      EnterCriticalSection(&g_lock);
      g_listed[id] = -1;
      LeaveCriticalSection(&g_lock);
    }
    put(s);
  }
  std::string s;
  add(s, "P %lu %x %x f%x n%x", GetTickCount(), player, id, args[1], args[3]);
  put(s);
  ++g_plays;
}

void sample(uint32_t player, const Body& body, bool own, DWORD now, const std::map<uint32_t, uint32_t>& actions) {
  unsigned char e[0x50], c[0x4c];
  if (!copy(body.entity, e, sizeof e) || !copy(body.component, c, sizeof c)) return;
  std::string s;
  add(s, "S %lu %x%s %.3f %.3f %.3f %.3f %.3f %.3f %.3f |", now, player, own ? "*" : "", at<float>(e, 0x40),
      at<float>(e, 0x44), at<float>(e, 0x48), at<float>(e, 0x10), at<float>(e, 0x14), at<float>(e, 0x20),
      at<float>(e, 0x24));
  unsigned layers = at<uint16_t>(c, 0x4a) & 0x3fff;
  for (unsigned l = 0; l < layers && l < 8; ++l) {
    unsigned char layer[8];
    if (!copy(at<uint32_t>(c, 0x44) + l * 8, layer, sizeof layer)) break;
    unsigned parts = at<uint16_t>(layer, 6) & 0x3fff;
    for (unsigned p = 0; p < parts && p < 8; ++p) {
      unsigned char part[0x74];
      if (!copy(at<uint32_t>(layer, 0) + p * sizeof part, part, sizeof part)) break;
      unsigned n = at<uint16_t>(part, 0x42) & 0x3fff;
      for (unsigned i = 0; i < n && i < 8; ++i) {
        unsigned char v[0x2c4];
        uint32_t playing = rd(at<uint32_t>(part, 0x3c) + i * 4);
        if (!copy(playing, v, 0x240)) continue;
        add(s, " %u.%u.%u", l, p, i);
        if (!copy(playing + 0x240, v + 0x240, sizeof v - 0x240)) {  // the shorter kind, between two actions
          add(s, " - k%x", v[0xd4]);
          continue;
        }
        auto a = actions.find(at<uint32_t>(v, 0x2a8));
        if (a == actions.end()) {
          add(s, " ? k%x", v[0xd4]);
          continue;
        }
        add(s, " %x k%x t%.3f/%.3f T%.3f/%.3f i%u", a->second, v[0xd4], at<float>(v, 0x250), at<float>(v, 0x234),
            at<float>(v, 0x254), at<float>(v, 0x238), at<uint32_t>(v, 0x24c));
        unsigned weights = at<uint16_t>(v, 0x2c2) & 0x3fff;
        for (unsigned w = 0; w < weights && w < 12; ++w) {
          float f = 0;
          copy(at<uint32_t>(v, 0x2bc) + w * 4, &f, 4);
          add(s, "%s%.2f", w ? "," : " w", f);
        }
      }
    }
  }
  put(s);
  ++g_samples;
}

void profiles(DWORD now) {
  uint32_t list[2];
  if (!copy(game_addr(kProfiles), list, sizeof list)) return;
  std::string s;
  for (unsigned c = 0; c < ((list[1] >> 16) & 0x3fff) && c < 4; ++c) {
    uint32_t table = rd(list[0] + c * 8 + 4);
    for (unsigned slot = 0; table && slot < 4; ++slot) {
      uint32_t state = rd(table + 4 + slot * 4);
      unsigned char b[4];
      if (state && copy(state + 8, b, sizeof b)) add(s, " %u.%u=%02x%02x%02x%02x", c, slot, b[0], b[1], b[2], b[3]);
    }
  }
  if (s == g_profile) return;
  g_profile = s;
  std::string line;
  add(line, "H %lu", now);
  put(line + s);
}

void on_frame(void*, const uint32_t*) {
  if (!g_on) return;
  DWORD now = GetTickCount();
  profiles(now);
  uint32_t mine = rd(game_addr(kLocalEntity));
  std::vector<std::pair<uint32_t, Body>> due;
  std::map<uint32_t, uint32_t> actions;
  EnterCriticalSection(&g_lock);
  for (auto it = g_bodies.begin(); it != g_bodies.end();) {
    Body& b = it->second;
    if (rd(b.component) != game_addr(kActionComponentVt) || rd(b.component + 8) != b.entity) {
      it = g_bodies.erase(it);  // the body is gone
      continue;
    }
    if (now - b.sampled >= (b.entity == mine ? kOwnMs : kOthersMs)) {
      b.sampled = now;
      due.push_back(*it);
    }
    ++it;
  }
  if (!due.empty()) actions = g_actions;
  LeaveCriticalSection(&g_lock);
  for (const auto& d : due) sample(d.first, d.second, d.second.entity == mine, now, actions);
}

DWORD WINAPI writer(void*) {
  FILE* f = fopen(g_path, "ab");
  if (!f) {
    g_on = false;
    return 0;
  }
  SYSTEMTIME t;
  GetLocalTime(&t);
  fprintf(f, "# animlog start, tick %lu, clock %02d:%02d:%02d.%03d\n", GetTickCount(), t.wHour, t.wMinute, t.wSecond,
          t.wMilliseconds);
  for (;;) {
    bool on = g_on;
    std::string batch;
    EnterCriticalSection(&g_lock);
    batch.swap(g_queue);
    LeaveCriticalSection(&g_lock);
    fwrite(batch.data(), 1, batch.size(), f);
    fflush(f);
    if (!on) break;
    Sleep(kFlushMs);
  }
  fprintf(f, "# animlog stop, tick %lu, dropped %u\n", GetTickCount(), g_dropped.load());
  fclose(f);
  return 0;
}

}  // namespace

std::string animlog_status() {
  char b[400];
  snprintf(b, sizeof b, "animlog %s%s: %u actions started, %u samples, %u lines dropped\n", g_on ? "on, file " : "off",
           g_on ? g_path : "", g_plays.load(), g_samples.load(), g_dropped.load());
  return b;
}

std::string animlog_start(const char* path) {
  if (g_on) return std::string("error: already logging to ") + g_path + "\n";
  if (!g_ready) {
    InitializeCriticalSection(&g_lock);
    if (!hook_add(kPlayAction, &on_play, nullptr) || !hook_add(kEveryFrame, &on_frame, nullptr))
      return "error: unknown game version\n";
    g_ready = true;
  }
  if (g_thread) {  // the previous writer may still be finishing
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
  }
  EnterCriticalSection(&g_lock);
  g_bodies.clear();
  g_listed.clear();  // every file lists its own actions
  LeaveCriticalSection(&g_lock);
  snprintf(g_path, sizeof g_path, "%s", path);
  g_on = true;
  g_thread = CreateThread(nullptr, 0, &writer, nullptr, 0, nullptr);
  return animlog_status();
}

std::string animlog_stop() {
  g_on = false;
  return animlog_status();
}

}  // namespace acrc
