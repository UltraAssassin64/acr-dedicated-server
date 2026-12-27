#include "core/writer.h"

namespace acr {
Writer::Writer(FILE* f, bool close) : f_(f), close_(close), thread_([this] { run(); }) {}

Writer::~Writer() {
  {
    std::lock_guard<std::mutex> lk(mu_);
    stop_ = true;
  }
  wake_.notify_one();
  thread_.join();
  if (close_) std::fclose(f_);
}

void Writer::write(const std::string& text) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (next_.size() + text.size() > kMost) {
      lost_++;
      return;
    }
    next_ += text;
  }
  wake_.notify_one();
}

void Writer::flush() {
  std::unique_lock<std::mutex> lk(mu_);
  idle_.wait(lk, [this] { return next_.empty() && !busy_; });
}

void Writer::run() {
  std::string now;
  std::unique_lock<std::mutex> lk(mu_);
  for (;;) {
    wake_.wait(lk, [this] { return stop_ || !next_.empty(); });
    if (next_.empty()) return;
    now.clear();
    now.swap(next_);
    if (lost_) now += "# " + std::to_string(lost_) + " lines left out here, the disk was too slow\n", lost_ = 0;
    busy_ = true;
    lk.unlock();
    std::fwrite(now.data(), 1, now.size(), f_);
    std::fflush(f_);
    lk.lock();
    busy_ = false;
    idle_.notify_all();
  }
}
}  // namespace acr
