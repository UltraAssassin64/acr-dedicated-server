#pragma once
#include <string>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace acr {
enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };
void set_log_level(LogLevel l);
void set_log_file(const std::string& path);
// The server's: log from a thread of its own, so a busy disk can't stop it. Off again writes what is left.
void log_in_background(bool on);
void logf(LogLevel l, const char* fmt, ...)
#if defined(__MINGW32__)
    __attribute__((format(gnu_printf, 2, 3)))  // built with __USE_MINGW_ANSI_STDIO (C99 %zu)
#elif defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
std::string hex(const uint8_t* p, size_t n, size_t max = 0);
inline std::string hex(const std::vector<uint8_t>& v, size_t max = 0) { return hex(v.data(), v.size(), max); }
}  // namespace acr

#define LOGD(...) ::acr::logf(::acr::LogLevel::Debug, __VA_ARGS__)
#define LOGI(...) ::acr::logf(::acr::LogLevel::Info, __VA_ARGS__)
#define LOGW(...) ::acr::logf(::acr::LogLevel::Warn, __VA_ARGS__)
#define LOGE(...) ::acr::logf(::acr::LogLevel::Error, __VA_ARGS__)
