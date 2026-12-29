#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <iostream>
#include <thread>
#include "app.h"
#include "core/log.h"
#ifdef _WIN32
#include <windows.h>
#endif

static std::atomic<bool> g_stop{false};
static std::atomic<bool> g_done{false};
static std::atomic<acr::App*> g_app{nullptr};
static void on_signal(int) { g_stop = true; }

#ifdef _WIN32
// Closing the console window, logging off or shutting down would otherwise kill the server
// without cleanup (router port mappings left behind). Windows waits for this handler to return
// (up to ~5 s for a close), so ask the main loop to stop and wait for it to finish.
static BOOL WINAPI on_console_event(DWORD ev) {
  if (ev == CTRL_C_EVENT) return FALSE;  // handled by on_signal
  g_stop = true;
  for (int i = 0; i < 45 && !g_done; i++) Sleep(100);
  return TRUE;
}
#endif

static void usage() {
  std::printf(
      "acr-dedicated - community server for Assassin's Creed Revelations multiplayer\n\n"
      "usage: acr-dedicated [-c config.ini] [--public-ip IP] [-v] [--upnp-clear]\n"
      "  -c FILE         config file (default: acr-server.ini if present)\n"
      "  --public-ip IP  address given to players (overrides config)\n"
      "  -v              verbose packet log\n"
      "  --upnp-clear    remove this server's port mappings from the router and exit\n"
      "                  (only needed after a crash or a forced stop; a normal stop removes them)\n");
}

int main(int argc, char** argv) {
  std::string cfg_path = "acr-server.ini";
  std::string public_ip;
  bool verbose = false, upnp_clear = false;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "-c") && i + 1 < argc) cfg_path = argv[++i];
    else if (!std::strcmp(argv[i], "--public-ip") && i + 1 < argc) public_ip = argv[++i];
    else if (!std::strcmp(argv[i], "-v")) verbose = true;
    else if (!std::strcmp(argv[i], "--upnp-clear")) upnp_clear = true;
    else { usage(); return argv[i][1] == 'h' ? 0 : 2; }
  }
  acr::Config cfg;
  cfg.load(cfg_path);
  if (!public_ip.empty()) cfg.public_ip = public_ip;
  if (verbose) cfg.verbose = true;
  if (!cfg.log_file.empty()) acr::set_log_file(cfg.log_file);
  acr::log_in_background(true);
  acr::set_log_level(cfg.verbose ? acr::LogLevel::Debug : acr::LogLevel::Info);

  if (upnp_clear) {
    int n = acr::App::clear_router_ports(cfg);
    if (n < 0) LOGE("[upnp] no router answered (UPnP off on the router?)");
    return n < 0 ? 1 : 0;
  }

  auto app = std::make_unique<acr::App>(cfg);
  if (!app->start()) {
    LOGE("startup failed");
    return 1;
  }
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
#ifdef _WIN32
  SetConsoleCtrlHandler(on_console_event, TRUE);
#endif
  LOGI("acr-dedicated running; Ctrl+C to stop. Type help for commands (bots: bot join)");
  g_app = app.get();
  // Commands typed in the server window.
  std::thread([] {
    std::string line;
    while (std::getline(std::cin, line)) {
      acr::App* a = g_app;
      if (!a) break;
      a->command(line);
    }
  }).detach();
  app->run(g_stop);
  g_app = nullptr;
  LOGI("shutting down");
  app.reset();  // removes the router port mappings
  g_done = true;
  // Not a plain return: the command thread may still wait for a line, holding stdin's lock, and a
  // normal exit would wait for that lock.
  acr::log_in_background(false);
  std::fflush(stdout);
  std::fflush(stderr);
  std::_Exit(0);
}
