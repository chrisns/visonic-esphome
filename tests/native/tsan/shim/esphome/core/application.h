#pragma once
// Stand-in for ESPHome's Application, for the ThreadSanitizer build of the HTTPS worker.
// The worker calls App.wake_loop_threadsafe() from its own thread when a job is done. Here
// that wakes the test driver's loop, through a mutex and a condition variable, so the
// sanitizer sees this crossing between the threads too.

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace esphome {

class Application {
 public:
  // Any thread.
  void wake_loop_threadsafe() {
    {
      std::lock_guard<std::mutex> lock(this->mutex_);
      this->woken_ = true;
      this->wakes_++;
    }
    this->wake_.notify_one();
  }
  // The loop thread: wait until woken, at most `us` microseconds.
  void wait_for_wake(unsigned us) {
    std::unique_lock<std::mutex> lock(this->mutex_);
    this->wake_.wait_for(lock, std::chrono::microseconds(us), [this]() { return this->woken_; });
    this->woken_ = false;
  }
  unsigned wakes() {
    std::lock_guard<std::mutex> lock(this->mutex_);
    return this->wakes_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  bool woken_{false};
  unsigned wakes_{0};
};

extern Application App;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace esphome
