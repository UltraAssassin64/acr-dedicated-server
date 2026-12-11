#include "log.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>

namespace acrc {
namespace {
CRITICAL_SECTION g_lock;
bool g_init = false;
HANDLE g_file = INVALID_HANDLE_VALUE;
}  // namespace

void log_open(const std::wstring& path, const char* banner) {
  if (!g_init) { InitializeCriticalSection(&g_lock); g_init = true; }
  g_file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (banner) logf("info", "%s", banner);
}

void log_close() {
  if (!g_init) return;
  EnterCriticalSection(&g_lock);
  if (g_file != INVALID_HANDLE_VALUE) CloseHandle(g_file);
  g_file = INVALID_HANDLE_VALUE;
  LeaveCriticalSection(&g_lock);
}

void logf(const char* level, const char* fmt, ...) {
  if (!g_init || g_file == INVALID_HANDLE_VALUE) return;
  char msg[2048];
  va_list ap;
  va_start(ap, fmt);
  _vsnprintf(msg, sizeof msg - 1, fmt, ap);
  va_end(ap);
  msg[sizeof msg - 1] = 0;
  SYSTEMTIME t;
  GetLocalTime(&t);
  char line[2200];
  int n = _snprintf(line, sizeof line - 1, "[%04u-%02u-%02u %02u:%02u:%02u.%03u] [%s] %s\r\n", t.wYear, t.wMonth, t.wDay,
                    t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, level, msg);
  if (n < 0) n = sizeof line - 1;
  EnterCriticalSection(&g_lock);
  DWORD w;
  WriteFile(g_file, line, (DWORD)n, &w, nullptr);
  LeaveCriticalSection(&g_lock);
}
}  // namespace acrc
