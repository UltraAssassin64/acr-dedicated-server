#pragma once
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

namespace acr {
// Writes to a file from a thread of its own, so a busy disk can't hold up whoever writes: a copy of large files on the
// same drive once stopped the server for 3 s, and every bot with it.
class Writer {
 public:
  explicit Writer(FILE* f, bool close = true);  // takes the file; closes it at the end if `close`
  ~Writer();                                    // everything is written by then
  void write(const std::string& text);
  void flush();  // waits until everything so far is written

 private:
  void run();
  static constexpr size_t kMost = 64u << 20;  // waiting for the disk; more than that is left out, and said so
  FILE* f_;
  bool close_, busy_ = false, stop_ = false;
  size_t lost_ = 0;
  std::string next_;
  std::mutex mu_;
  std::condition_variable wake_, idle_;
  std::thread thread_;
};
}  // namespace acr
