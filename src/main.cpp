#include <atomic>
#include <csignal>
#include <cstring>
#include <string>
#include "app.h"
#include "core/log.h"

static std::atomic<bool> g_stop{false};
static void on_signal(int) { g_stop = true; }

static void usage() {
  std::printf(
      "acr-dedicated - community server for Assassin's Creed Revelations multiplayer\n\n"
      "usage: acr-dedicated [-c config.ini] [--public-ip IP] [-v]\n"
      "  -c FILE         config file (default: acr-server.ini if present)\n"
      "  --public-ip IP  address given to players (overrides config)\n"
      "  -v              verbose packet log\n");
}

int main(int argc, char** argv) {
  std::string cfg_path = "acr-server.ini";
  std::string public_ip;
  bool verbose = false;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "-c") && i + 1 < argc) cfg_path = argv[++i];
    else if (!std::strcmp(argv[i], "--public-ip") && i + 1 < argc) public_ip = argv[++i];
    else if (!std::strcmp(argv[i], "-v")) verbose = true;
    else { usage(); return argv[i][1] == 'h' ? 0 : 2; }
  }
  acr::Config cfg;
  cfg.load(cfg_path);
  if (!public_ip.empty()) cfg.public_ip = public_ip;
  if (verbose) cfg.verbose = true;
  if (!cfg.log_file.empty()) acr::set_log_file(cfg.log_file);
  acr::set_log_level(cfg.verbose ? acr::LogLevel::Debug : acr::LogLevel::Info);

  acr::App app(cfg);
  if (!app.start()) {
    LOGE("startup failed");
    return 1;
  }
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  LOGI("acr-dedicated running; Ctrl+C to stop");
  app.run(g_stop);
  LOGI("shutting down");
  return 0;
}
