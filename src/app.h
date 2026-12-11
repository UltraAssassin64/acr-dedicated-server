#pragma once
#include <atomic>
#include <memory>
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
 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

}  // namespace acr
