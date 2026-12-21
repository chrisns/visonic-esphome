#pragma once
// Intrusive timers and the core's own notion of "now".
//
// Time is pushed in (Timers::advance) by the entry point that is running. A Timer is a
// member of whatever owns the wait, so arming allocates nothing and there is no limit on
// how many exist. Contract: docs/design/core-contracts.md, "Execution model" and "Clocks".

#include <cstddef>
#include <cstdint>

#include "vc_time.h"

namespace vcore {

class Timers;

// One pending deadline. A Timer that is destroyed while armed takes itself off the list.
class Timer {
 public:
  using Fn = void (*)(void *ctx);

  Timer() = default;
  ~Timer();
  Timer(const Timer &) = delete;
  Timer &operator=(const Timer &) = delete;

  bool armed() const { return owner_ != nullptr; }
  ms_t deadline() const { return deadline_; }

 private:
  friend class Timers;
  Timers *owner_ = nullptr;
  Timer *next_ = nullptr;
  ms_t deadline_ = 0;
  Fn fn_ = nullptr;
  void *ctx_ = nullptr;
};

class Timers {
 public:
  Timers() = default;
  Timers(const Timers &) = delete;
  Timers &operator=(const Timers &) = delete;

  ms_t now() const { return now_; }
  // Move time forward. A value in the past is ignored: time never runs backwards.
  void advance(ms_t now) {
    if (now > now_)
      now_ = now;
  }

  // Arm (or re-arm) a timer. Timers with the same deadline run in the order they were armed.
  void arm_at(Timer &timer, ms_t deadline, Timer::Fn fn, void *ctx);
  void arm_in(Timer &timer, uint32_t delay_ms, Timer::Fn fn, void *ctx) {
    arm_at(timer, now_ + delay_ms, fn, ctx);
  }
  void disarm(Timer &timer);

  // Run timers that are due, oldest deadline first, at most `limit` of them. A timer is
  // off the list before its function runs, so the function may arm it again or arm and
  // disarm others. Returns how many ran.
  unsigned run_due(unsigned limit);

  bool next_deadline(ms_t *out) const;
  bool any_due() const { return head_ != nullptr && head_->deadline_ <= now_; }
  size_t armed_count() const;

 private:
  ms_t now_ = 0;
  Timer *head_ = nullptr;  // sorted by deadline
};

}  // namespace vcore
