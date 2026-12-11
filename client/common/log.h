#pragma once
// Small thread-safe file logger shared by the injector and the launcher.
#include <string>

namespace acrc {
void log_open(const std::wstring& path, const char* banner);
void log_close();
void logf(const char* level, const char* fmt, ...);
}  // namespace acrc

#define CLOG_I(...) ::acrc::logf("info", __VA_ARGS__)
#define CLOG_W(...) ::acrc::logf("warn", __VA_ARGS__)
#define CLOG_E(...) ::acrc::logf("error", __VA_ARGS__)
