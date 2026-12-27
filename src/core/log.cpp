#include "core/log.h"
#include <cstdarg>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <mutex>
#include "core/writer.h"

namespace acr {
static LogLevel g_level = LogLevel::Info;
static FILE* g_file = nullptr;
static std::mutex g_mu;
static std::unique_ptr<Writer> g_err_writer, g_file_writer;

void set_log_level(LogLevel l) { g_level = l; }
void set_log_file(const std::string& path) {
  std::lock_guard<std::mutex> lk(g_mu);
  g_file_writer.reset();
  if (g_file) fclose(g_file);
  g_file = path.empty() ? nullptr : fopen(path.c_str(), "a");
  if (g_file && g_err_writer) g_file_writer = std::make_unique<Writer>(g_file, false);
}

void log_in_background(bool on) {
  static bool at_exit = false;
  std::lock_guard<std::mutex> lk(g_mu);
  if (on == bool(g_err_writer)) return;
  g_err_writer.reset(), g_file_writer.reset();
  if (!on) return;
  g_err_writer = std::make_unique<Writer>(stderr, false);
  if (g_file) g_file_writer = std::make_unique<Writer>(g_file, false);
  if (!at_exit) std::atexit([] { log_in_background(false); });
  at_exit = true;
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
  if (g_err_writer) {
    std::string line = "[" + std::string(ts) + "] " + names[(int)l] + " " + msg + "\n";
    g_err_writer->write(line);
    if (g_file_writer) g_file_writer->write(line);
    if (l == LogLevel::Error) g_err_writer->flush();  // it may be the last thing it says
    return;
  }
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
