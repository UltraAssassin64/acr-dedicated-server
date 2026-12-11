#include "core/log.h"
#include <cstdarg>
#include <ctime>
#include <mutex>

namespace acr {
static LogLevel g_level = LogLevel::Info;
static FILE* g_file = nullptr;
static std::mutex g_mu;

void set_log_level(LogLevel l) { g_level = l; }
void set_log_file(const std::string& path) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (g_file) fclose(g_file);
  g_file = path.empty() ? nullptr : fopen(path.c_str(), "a");
}

void logf(LogLevel l, const char* fmt, ...) {
  if (l < g_level) return;
  static const char* names[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
  char ts[32];
  time_t now = time(nullptr);
  strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&now));
  char msg[4096];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  std::lock_guard<std::mutex> lk(g_mu);
  fprintf(stderr, "[%s] %s %s\n", ts, names[(int)l], msg);
  if (g_file) {
    fprintf(g_file, "[%s] %s %s\n", ts, names[(int)l], msg);
    fflush(g_file);
  }
}

std::string hex(const uint8_t* p, size_t n, size_t max) {
  static const char* d = "0123456789abcdef";
  size_t m = (max && n > max) ? max : n;
  std::string s;
  s.reserve(m * 2 + 8);
  for (size_t i = 0; i < m; i++) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  if (m < n) s += "...";
  return s;
}
}  // namespace acr
