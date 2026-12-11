// See probe.h. Logs each call with ecx, the first stack arguments and likely callers.
#include "probe.h"

#include <windows.h>

#include <atomic>
#include <cstdio>

#include "../common/log.h"
#include "game_sites.h"

namespace acrc {
namespace {

struct ProbeTarget {
  const HookSite* site;
  unsigned args;
};
const ProbeTarget kTargets[] = {
    {&site::kLocalPlayerCreateEvent, 1}, {&site::kNetPlayerFactory, 1},  {&site::kOnlinePlayerFactory, 1},
    {&site::kNetGenericNPCFactory, 1},   {&site::kNetPlayerOnCreated, 0}, {&site::kGameModeAddPlayer, 1},
    {&site::kTeamWantToSelect, 3},       {&site::kSkinWantToSelect, 2},
};

std::atomic<int> g_lines{0};
const int kMaxLines = 3000;

// True if the bytes before `ret` look like a call instruction that returns to it.
bool after_call(uint32_t ret) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(ret);
  if (p[-5] == 0xe8) return true;                                 // call rel32
  if (p[-2] == 0xff && ((p[-1] >> 3) & 7) == 2) return true;      // call reg / [reg]
  if (p[-3] == 0xff && ((p[-2] >> 3) & 7) == 2) return true;      // call [reg+d8]
  if (p[-6] == 0xff && ((p[-5] >> 3) & 7) == 2) return true;      // call [reg+d32] / [abs]
  if (p[-7] == 0xff && ((p[-6] >> 3) & 7) == 2) return true;      // call [sib+d32]
  return false;
}

void log_call(void* ctx, const uint32_t* regs) {
  if (g_lines.fetch_add(1) >= kMaxLines) return;
  const ProbeTarget& t = *static_cast<const ProbeTarget*>(ctx);
  const int kWords = 256;
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  if (IsBadReadPtr(sp, kWords * 4)) return;
  char buf[512];
  int n = snprintf(buf, sizeof buf, "probe %s tid=%lu ecx=%08x ret=%08x args=", t.site->name,
                   GetCurrentThreadId(), regs[7], game_unrelocate(sp[0]));
  for (unsigned i = 0; i < t.args && n < (int)sizeof buf - 12; ++i) n += snprintf(buf + n, sizeof buf - n, "%08x ", sp[1 + i]);
  n += snprintf(buf + n, sizeof buf - n, "stack=");
  int found = 0;
  for (int i = 1; i < kWords && found < 10 && n < (int)sizeof buf - 12; ++i) {
    uint32_t v = sp[i];
    if (game_code_address(v) && after_call(v)) {
      n += snprintf(buf + n, sizeof buf - n, "%08x ", game_unrelocate(v));
      ++found;
    }
  }
  CLOG_I("%s", buf);
}

}  // namespace

void probe_install() {
  CLOG_I("probe: game loaded at %08x", 0x00400000 + game_delta());
  int ok = 0;
  for (const ProbeTarget& t : kTargets) ok += hook_add(*t.site, &log_call, const_cast<ProbeTarget*>(&t)) ? 1 : 0;
  CLOG_I("probe: %d hooks installed (research logging, [Debug] Probe=1)", ok);
}

}  // namespace acrc
