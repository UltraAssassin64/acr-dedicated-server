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
  int string_arg = -1;  // index of an argument that is a char* to print
};
const ProbeTarget kTargets[] = {
    {&site::kLocalPlayerCreateEvent, 1}, {&site::kNetPlayerFactory, 1},  {&site::kOnlinePlayerFactory, 1},
    {&site::kNetGenericNPCFactory, 1},   {&site::kNetPlayerOnCreated, 0}, {&site::kGameModeAddPlayer, 1},
    {&site::kTeamWantToSelect, 3},       {&site::kSkinWantToSelect, 2},
    {&site::kHudAddPlayer, 3, 1},
};

std::atomic<int> g_lines{0};
const int kMaxLines = 3000;

void log_call(void* ctx, const uint32_t* regs) {
  if (g_lines.fetch_add(1) >= kMaxLines) return;
  const ProbeTarget& t = *static_cast<const ProbeTarget*>(ctx);
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(regs[4]);
  uint32_t avail = readable_bytes(sp) / 4;
  if (avail < 1 + t.args) return;
  const int kWords = avail < 256 ? static_cast<int>(avail) : 256;
  char buf[512];
  int n = snprintf(buf, sizeof buf, "probe %s tid=%lu ecx=%08x ret=%08x args=", t.site->name,
                   GetCurrentThreadId(), regs[7], game_unrelocate(sp[0]));
  for (unsigned i = 0; i < t.args && n < (int)sizeof buf - 12; ++i) n += snprintf(buf + n, sizeof buf - n, "%08x ", sp[1 + i]);
  if (t.string_arg >= 0 && static_cast<unsigned>(t.string_arg) < t.args) {
    const char* str = reinterpret_cast<const char*>(sp[1 + t.string_arg]);
    char text[24] = "";
    uint32_t len = readable_bytes(str);
    for (uint32_t i = 0; i < len && i < sizeof text - 1 && str[i]; ++i) text[i] = (str[i] >= 32 && str[i] < 127) ? str[i] : '?';
    n += snprintf(buf + n, sizeof buf - n, "\"%s\" ", text);
  }
  n += snprintf(buf + n, sizeof buf - n, "stack=");
  int found = 0;
  for (int i = 1; i < kWords && found < 10 && n < (int)sizeof buf - 12; ++i) {
    uint32_t v = sp[i];
    if (game_code_address(v) && looks_like_return(v)) {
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
