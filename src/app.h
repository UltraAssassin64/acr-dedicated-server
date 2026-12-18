#pragma once
#include <atomic>
#include <memory>
#include <string>
#include "core/config.h"

namespace acr {

// The whole server in one object, so an emulator can embed it:
//   acr::App app(cfg); if (app.start()) app.run(stop_flag);   // or call app.poll(ms) from its own loop
class App {
 public:
  explicit App(const Config& cfg);
  ~App();
  bool start();
  void poll(int timeout_ms);                    // one iteration of the event loop
  void run(const std::atomic<bool>& stop);      // loop until stop becomes true
  // A line typed in the server window (thread-safe; runs on the next poll). See `help`.
  void command(const std::string& line);
  // Removes this server's port mappings from the router (for after a crash or a forced stop,
  // which leave them behind). Returns how many the router removed, or -1 if no router answered.
  static int clear_router_ports(const Config& cfg);
 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

}  // namespace acr
