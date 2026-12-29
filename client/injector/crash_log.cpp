#include "crash_log.h"

#include <windows.h>

#include <atomic>
#include <cstdio>

#include "../common/log.h"
#include "hook.h"

namespace acrc {
namespace {

std::atomic<int> g_count{0};

LONG CALLBACK on_exception(EXCEPTION_POINTERS* ep) {
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
      code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW)
    return EXCEPTION_CONTINUE_SEARCH;
  if (g_count.fetch_add(1) >= 20) return EXCEPTION_CONTINUE_SEARCH;
  const CONTEXT* c = ep->ContextRecord;
  uint32_t eip = static_cast<uint32_t>(c->Eip);
  ULONG_PTR info0 = ep->ExceptionRecord->NumberParameters > 1 ? ep->ExceptionRecord->ExceptionInformation[0] : 0;
  ULONG_PTR info1 = ep->ExceptionRecord->NumberParameters > 1 ? ep->ExceptionRecord->ExceptionInformation[1] : 0;
  char buf[640];
  int n = snprintf(buf, sizeof buf,
                   "fault %08lx at %08x%s (%s %08lx) tid=%lu eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx ebp=%08lx esp=%08lx stack=",
                   code, game_unrelocate(eip), game_code_address(eip) ? "" : " (outside game code)",
                   info0 ? "write" : "read", static_cast<unsigned long>(info1), GetCurrentThreadId(),
                   c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
  const uint32_t* sp = reinterpret_cast<const uint32_t*>(c->Esp);
  uint32_t avail = readable_bytes(sp) / 4;
  const int kWords = avail < 512 ? static_cast<int>(avail) : 512;
  int found = 0;
  if (kWords > 0)
    for (int i = 0; i < kWords && found < 16 && n < (int)sizeof buf - 12; ++i)
      if (looks_like_return(sp[i])) {
        n += snprintf(buf + n, sizeof buf - n, "%08x ", game_unrelocate(sp[i]));
        ++found;
      }
  CLOG_E("%s", buf);
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void crash_log_install() {
  AddVectoredExceptionHandler(1, &on_exception);
  CLOG_I("crash log: on");
}

}  // namespace acrc
