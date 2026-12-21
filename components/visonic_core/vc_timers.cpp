#include "vc_timers.h"

namespace vcore {

Timer::~Timer() {
  if (owner_ != nullptr)
    owner_->disarm(*this);
}

void Timers::arm_at(Timer &timer, ms_t deadline, Timer::Fn fn, void *ctx) {
  disarm(timer);
  timer.deadline_ = deadline;
  timer.fn_ = fn;
  timer.ctx_ = ctx;
  timer.owner_ = this;
  // Keep the list sorted. Walking past equal deadlines keeps arming order among them.
  Timer **at = &head_;
  while (*at != nullptr && (*at)->deadline_ <= deadline)
    at = &(*at)->next_;
  timer.next_ = *at;
  *at = &timer;
}

void Timers::disarm(Timer &timer) {
  if (timer.owner_ != this)
    return;
  for (Timer **at = &head_; *at != nullptr; at = &(*at)->next_) {
    if (*at == &timer) {
      *at = timer.next_;
      break;
    }
  }
  timer.next_ = nullptr;
  timer.owner_ = nullptr;
}

unsigned Timers::run_due(unsigned limit) {
  unsigned ran = 0;
  while (ran < limit) {
    Timer *timer = head_;
    if (timer == nullptr || timer->deadline_ > now_)
      break;
    head_ = timer->next_;
    timer->next_ = nullptr;
    timer->owner_ = nullptr;
    ran++;
    timer->fn_(timer->ctx_);  // the timer may be gone, or armed again, after this line
  }
  return ran;
}

bool Timers::next_deadline(ms_t *out) const {
  if (head_ == nullptr)
    return false;
  *out = head_->deadline_;
  return true;
}

size_t Timers::armed_count() const {
  size_t count = 0;
  for (const Timer *timer = head_; timer != nullptr; timer = timer->next_)
    count++;
  return count;
}

}  // namespace vcore
