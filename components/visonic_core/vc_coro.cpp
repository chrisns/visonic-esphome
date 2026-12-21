#include "vc_coro.h"

namespace vcore {

// ---------------------------------------------------------------------------- FramePool

namespace {

// All zero at start, so it sits in .bss and costs no flash.
struct Pool {
  alignas(std::max_align_t) uint8_t blocks[FramePool::kBlocks][FramePool::kBlockBytes];
  bool used[FramePool::kBlocks];
  uint16_t withheld;  // blocks a test has taken out of play
  FramePool::Stats stats;
};

static_assert(FramePool::kBlockBytes % alignof(std::max_align_t) == 0, "blocks must keep the strictest alignment");
static_assert(FramePool::kBlocks >= 1 && FramePool::kBlocks <= 255, "the pool is a small fixed table");

Pool g_pool;

}  // namespace

void *FramePool::allocate(size_t bytes) noexcept {
  if (bytes > g_pool.stats.largest_request)
    g_pool.stats.largest_request = static_cast<uint32_t>(bytes);
  if (bytes <= kBlockBytes && static_cast<size_t>(g_pool.stats.in_use) + g_pool.withheld < kBlocks) {
    for (size_t i = 0; i < kBlocks; i++) {
      if (!g_pool.used[i]) {
        g_pool.used[i] = true;
        g_pool.stats.in_use++;
        if (g_pool.stats.in_use > g_pool.stats.high_water)
          g_pool.stats.high_water = g_pool.stats.in_use;
        return g_pool.blocks[i];
      }
    }
  }
  g_pool.stats.refused++;
  return nullptr;
}

void FramePool::release(void *block) noexcept {
  for (size_t i = 0; i < kBlocks; i++) {
    if (block == g_pool.blocks[i]) {
      if (!g_pool.used[i]) {
        g_pool.stats.bad_release++;  // released twice: counted, and the pool stays whole
        return;
      }
      g_pool.used[i] = false;
      g_pool.stats.in_use--;
      return;
    }
  }
}

const FramePool::Stats &FramePool::stats() noexcept { return g_pool.stats; }

void FramePool::reset_stats() noexcept {
  g_pool.stats.high_water = g_pool.stats.in_use;
  g_pool.stats.largest_request = 0;
  g_pool.stats.refused = 0;
  g_pool.stats.bad_release = 0;
}

void FramePool::set_limit(size_t blocks) noexcept {
  g_pool.withheld = static_cast<uint16_t>(blocks < kBlocks ? kBlocks - blocks : 0);
}

// ---------------------------------------------------------------------------- Executor

Ready::~Ready() {
  if (exec_ != nullptr)
    exec_->unpost(*this);
}

void Executor::post(Ready &ready, std::coroutine_handle<> handle) {
  unpost(ready);
  ready.handle_ = handle;
  ready.exec_ = this;
  ready.prev_ = tail_;
  ready.next_ = nullptr;
  if (tail_ != nullptr)
    tail_->next_ = &ready;
  else
    head_ = &ready;
  tail_ = &ready;
}

void Executor::unpost(Ready &ready) {
  if (ready.exec_ != this)
    return;
  if (ready.prev_ != nullptr)
    ready.prev_->next_ = ready.next_;
  else
    head_ = ready.next_;
  if (ready.next_ != nullptr)
    ready.next_->prev_ = ready.prev_;
  else
    tail_ = ready.prev_;
  ready.prev_ = nullptr;
  ready.next_ = nullptr;
  ready.exec_ = nullptr;
}

void Executor::drain() {
  if (draining_)
    return;
  draining_ = true;
  while (head_ != nullptr && steps_left_ > 0) {
    std::coroutine_handle<> handle = head_->handle_;
    unpost(*head_);
    if (steps_left_ != ~0u)
      steps_left_--;
    steps_used_++;
    in_step_ = true;
    handle.resume();
    in_step_ = false;
    if (between_ != nullptr)
      between_(between_ctx_);
  }
  draining_ = false;
}

// ---------------------------------------------------------------------------- SleepUntil

void SleepUntil::wait(Chain *chain, std::coroutine_handle<> handle) noexcept {
  chain_ = chain;
  handle_ = handle;
  if (deadline_ <= chain->exec->now()) {
    // Already due. The coroutine still goes back to the executor: it is queued, not
    // carried on with, so this await costs a step like any other.
    chain->resume_soon(handle);
    return;
  }
  chain->exec->timers().arm_at(chain->timer, deadline_, &SleepUntil::fired, this);
}

void SleepUntil::fired(void *self) {
  auto *sleep = static_cast<SleepUntil *>(self);
  sleep->chain_->wake(sleep->handle_);
}

// ---------------------------------------------------------------------------- Event

// An Event and the wait on it point at each other only while the wait is registered:
// from the moment it is taken as the event's waiter to the moment it ends, whichever way.
// Whoever goes first cuts both pointers. So neither can reach for the other once it is gone.

EventBase::~EventBase() {
  // Destroyed with a coroutine still waiting: end that wait. It is queued with kCancelled
  // and runs in a later step. Nothing is resumed from inside a destructor.
  if (waiter_ != nullptr)
    waiter_->orphaned();
}

EventBase::WaitBase::~WaitBase() {
  // Destroyed while waiting (a cancel): leave the event. The chain's timer goes with the chain.
  if (event_ != nullptr)
    event_->waiter_ = nullptr;
}

void EventBase::WaitBase::wait(Chain *chain, std::coroutine_handle<> handle) noexcept {
  chain_ = chain;
  handle_ = handle;
  if (event_->waiter_ != nullptr) {
    // Someone else waits here. They are not disturbed, and this wait ends with kBusy.
    // It ends through the executor all the same, so a "busy, try again" loop costs a
    // step for every turn. This wait was never registered, so it lets go of the event now.
    event_ = nullptr;
    status_ = Status::kBusy;
    chain->resume_soon(handle);
    return;
  }
  event_->waiter_ = this;
  chain->exec->timers().arm_in(chain->timer, timeout_ms_, &WaitBase::timed_out, this);
}

// The wait is over. Cut both pointers, take the timeout down and queue the coroutine.
void EventBase::WaitBase::finish(Status status) {
  status_ = status;
  if (event_ != nullptr) {
    event_->waiter_ = nullptr;
    event_ = nullptr;
  }
  chain_->exec->timers().disarm(chain_->timer);
}

void EventBase::WaitBase::settle(Status status) {
  finish(status);
  chain_->wake(handle_);
}

void EventBase::WaitBase::orphaned() {
  finish(Status::kCancelled);
  chain_->resume_soon(handle_);
}

void EventBase::WaitBase::timed_out(void *self) { static_cast<WaitBase *>(self)->settle(Status::kTimeout); }

bool EventBase::fail(Status why) {
  if (waiter_ == nullptr)
    return false;
  waiter_->settle(why);
  return true;
}

}  // namespace vcore
