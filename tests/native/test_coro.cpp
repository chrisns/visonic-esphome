// The coroutine runtime on its own: frame pool, executor, Root, Task, SleepUntil, Event.
#include <cstring>
#include <new>

#include "vc_coro.h"
#include "vt.h"

// AddressSanitizer, when this build has it: a dead Event's storage is poisoned, so that a
// read of it is reported as well as a write.
#if defined(__SANITIZE_ADDRESS__)
#define VT_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define VT_HAS_ASAN 1
#endif
#endif
#ifdef VT_HAS_ASAN
#include <sanitizer/asan_interface.h>
#endif

using namespace vcore;

namespace {

// Timers, an executor and the loop a test turns by hand.
struct Bench {
  Timers timers;
  Executor exec{timers};

  // Everything that is due at `now`: timers first, then whatever became ready.
  void at(ms_t now) {
    timers.advance(now);
    (void) timers.run_due(1000);
    exec.drain();
  }
  // Run until neither a timer nor a ready coroutine is left.
  void settle() {
    ms_t next = 0;
    int guard = 0;
    exec.drain();
    while (timers.next_deadline(&next) && ++guard < 10000)
      at(next);
    VT_CHECK(guard < 10000);
  }
};

// Counts how many are alive and records the order they die in.
struct Life {
  int alive = 0;
  char died[8] = {};
  size_t deaths = 0;
};

class Marker {
 public:
  Marker(Life *life, char letter) : life_(life), letter_(letter) { life_->alive++; }
  ~Marker() {
    life_->alive--;
    if (life_->deaths + 1 < sizeof(life_->died))
      life_->died[life_->deaths++] = letter_;
  }
  Marker(const Marker &) = delete;
  Marker &operator=(const Marker &) = delete;

 private:
  Life *life_;
  char letter_;
};

// ---- coroutines under test. Parameters are values and pointers only (rule 5).

Task<uint32_t> add_one(uint32_t value) { co_return value + 1; }

Root count_up(uint32_t rounds, uint32_t *out) {
  uint32_t total = 0;
  for (uint32_t i = 0; i < rounds; i++) {
    Result<uint32_t> next = co_await add_one(total);
    if (!next.ok())
      break;
    total = next.value;
  }
  *out = total;
}

Root sleeper(Executor *exec, uint32_t delay_ms, ms_t *woke_at) {
  co_await SleepUntil(exec->now() + delay_ms);
  *woke_at = exec->now();
}

Root waiter(Event<uint32_t> *event, uint32_t timeout_ms, Result<uint32_t> *out) {
  Result<uint32_t> got = co_await event->wait(timeout_ms);
  *out = got;
}

Task<Unit> inner(Event<uint32_t> *event, Life *life) {
  Marker mark(life, 'i');
  Result<uint32_t> got = co_await event->wait(1000);
  if (!got.ok())
    co_return got.status;
  co_return Unit{};
}

Root outer(Event<uint32_t> *event, Life *life, Status *out) {
  Marker mark(life, 'o');
  Result<Unit> done = co_await inner(event, life);
  *out = done.status;
}

volatile uint8_t g_seed = 3;  // volatile, so the optimiser cannot fold the buffer away

Task<uint32_t> too_big() {
  uint8_t hog[FramePool::kBlockBytes + 64];  // alive across the await below, so it is part of the frame
  for (size_t i = 0; i < sizeof(hog); i++)
    hog[i] = static_cast<uint8_t>(g_seed + i);
  Result<uint32_t> two = co_await add_one(hog[3]);
  uint32_t sum = two.value;
  for (size_t i = 0; i < sizeof(hog); i++)
    sum += hog[i];
  co_return sum;
}

Root call_too_big(Status *out) {
  Result<uint32_t> result = co_await too_big();
  *out = result.status;
}

// ---- loops over an await that has its answer at once (review finding 1). Each loop is
// bounded, so a runtime that lets them run inside one step still ends the test.

// "Busy, so try again": the natural reaction to an event that already has a waiter.
Root retry_while_busy(Event<uint32_t> *event, uint32_t rounds, uint32_t *turns) {
  for (uint32_t i = 0; i < rounds; i++) {
    Result<uint32_t> got = co_await event->wait(1000);
    if (got.status != Status::kBusy)
      break;
    (*turns)++;
  }
}

// A poll loop: sleep until "now", look, sleep again.
Root poll_with_due_sleep(Executor *exec, uint32_t rounds, uint32_t *turns) {
  for (uint32_t i = 0; i < rounds; i++) {
    co_await SleepUntil(exec->now());
    (*turns)++;
  }
}

// "No frame, so try again": the child can never be made, because it does not fit a block.
Root retry_while_no_frame(uint32_t rounds, uint32_t *turns) {
  for (uint32_t i = 0; i < rounds; i++) {
    Result<uint32_t> got = co_await too_big();
    if (got.status != Status::kNoMemory)
      break;
    (*turns)++;
  }
}

// The same rule for all three: one grant of `kGrant` steps lets the loop turn at most
// `kGrant` times, leaves it unfinished and ready, and the rest runs in later grants.
constexpr unsigned kGrant = 32;
constexpr uint32_t kRounds = 1000;

void check_budget_holds(Bench *bench, Root *root, const uint32_t *turns) {
  root->start(bench->exec);
  bench->exec.grant(kGrant);
  bench->exec.drain();
  VT_CHECK(bench->exec.steps_used() == kGrant);  // every turn of the loop cost a step
  VT_CHECK(*turns <= kGrant && *turns >= kGrant - 2);
  VT_CHECK(!root->done() && bench->exec.has_ready());  // the rest waits for the next grant
  unsigned grants = 1;
  while (!root->done() && grants < 1000) {
    bench->exec.grant(kGrant);
    bench->exec.drain();
    VT_CHECK(bench->exec.steps_used() <= kGrant);
    grants++;
  }
  VT_CHECK(root->done() && *turns == kRounds);
  VT_CHECK(grants >= kRounds / kGrant);  // it took the grants it should, not one
}

}  // namespace

VT_TEST(frame_pool_hands_out_blocks_and_refuses_cleanly) {
  FramePool::reset_stats();
  VT_CHECK(FramePool::stats().in_use == 0);
  void *blocks[FramePool::kBlocks];
  for (size_t i = 0; i < FramePool::kBlocks; i++) {
    blocks[i] = FramePool::allocate(32);
    VT_CHECK(blocks[i] != nullptr);
    for (size_t j = 0; j < i; j++)
      VT_CHECK(blocks[j] != blocks[i]);
  }
  VT_CHECK(FramePool::stats().in_use == FramePool::kBlocks && FramePool::stats().high_water == FramePool::kBlocks);
  VT_CHECK(FramePool::allocate(32) == nullptr && FramePool::stats().refused == 1);  // none left
  FramePool::release(blocks[2]);
  void *again = FramePool::allocate(FramePool::kBlockBytes);  // a whole block is the most that fits
  VT_CHECK(again == blocks[2]);
  for (void *block : blocks)
    FramePool::release(block);
  VT_CHECK(FramePool::stats().in_use == 0);
  VT_CHECK(FramePool::allocate(FramePool::kBlockBytes + 1) == nullptr);  // too big for any block
  VT_CHECK(FramePool::stats().largest_request == FramePool::kBlockBytes + 1 && FramePool::stats().refused == 2);
  FramePool::set_limit(1);
  void *one = FramePool::allocate(8);
  VT_CHECK(one != nullptr && FramePool::allocate(8) == nullptr);
  FramePool::release(one);
  FramePool::set_limit(FramePool::kBlocks);
  int not_ours = 0;
  FramePool::release(&not_ours);  // a pointer that is not a block is ignored
  VT_CHECK(FramePool::stats().in_use == 0);
  FramePool::reset_stats();
  VT_CHECK(FramePool::stats().refused == 0 && FramePool::stats().largest_request == 0);
}

VT_TEST(a_second_release_of_a_frame_is_counted_and_does_no_harm) {
  // Review finding 11: the count of blocks in use went below zero and no frame could be
  // had again.
  FramePool::reset_stats();
  void *block = FramePool::allocate(16);
  VT_CHECK(block != nullptr && FramePool::stats().in_use == 1);
  FramePool::release(block);
  FramePool::release(block);  // a bug in the caller
  VT_CHECK(FramePool::stats().in_use == 0 && FramePool::stats().bad_release == 1);
  void *blocks[FramePool::kBlocks];
  for (void *&each : blocks) {
    each = FramePool::allocate(16);
    VT_CHECK(each != nullptr);  // the pool still hands out every block
  }
  VT_CHECK(FramePool::stats().in_use == FramePool::kBlocks);
  for (void *each : blocks)
    FramePool::release(each);
  VT_CHECK(FramePool::stats().in_use == 0 && FramePool::stats().bad_release == 1);
  FramePool::reset_stats();
  VT_CHECK(FramePool::stats().bad_release == 0);
}

VT_TEST(root_runs_only_when_started_and_drained) {
  Bench bench;
  uint32_t total = 99;
  Root root = count_up(3, &total);
  VT_CHECK(static_cast<bool>(root) && !root.done() && total == 99);
  bench.exec.drain();  // not started: nothing to run
  VT_CHECK(total == 99 && !bench.exec.has_ready());
  root.start(bench.exec);
  VT_CHECK(total == 99 && bench.exec.has_ready());  // starting only queues it
  bench.exec.drain();
  VT_CHECK(root.done() && total == 3 && !bench.exec.has_ready());
  root.reset();
  VT_CHECK(!root && FramePool::stats().in_use == 0);
  Root empty;
  VT_CHECK(!empty && !empty.done());
}

VT_TEST(sleep_until_waits_for_its_deadline) {
  Bench bench;
  bench.timers.advance(100);
  ms_t woke = 0;
  Root root = sleeper(&bench.exec, 50, &woke);
  root.start(bench.exec);
  bench.at(100);
  VT_CHECK(woke == 0 && bench.timers.armed_count() == 1);
  bench.at(149);
  VT_CHECK(woke == 0);
  bench.at(150);
  VT_CHECK(woke == 150 && root.done() && bench.timers.armed_count() == 0);

  ms_t at_once = 0;
  Root past = sleeper(&bench.exec, 0, &at_once);  // a deadline that is already here does not suspend
  past.start(bench.exec);
  bench.exec.drain();
  VT_CHECK(past.done() && at_once == 150 && bench.timers.armed_count() == 0);
}

VT_TEST(a_million_child_calls_run_on_a_flat_stack) {
  // A child that finishes without waiting, a million times. If finishing or starting a
  // child nested one resume inside another, this would run out of stack.
  Bench bench;
  uint32_t total = 0;
  Root root = count_up(1000000, &total);
  root.start(bench.exec);
  bench.exec.drain();
  VT_CHECK(root.done() && total == 1000000);
  root.reset();
  VT_CHECK(FramePool::stats().in_use == 0);
}

VT_TEST(the_step_grant_bounds_one_drain) {
  Bench bench;
  uint32_t total = 0;
  Root root = count_up(10, &total);  // 1 step to start, then 2 per child call
  root.start(bench.exec);
  bench.exec.grant(5);
  bench.exec.drain();
  VT_CHECK(!root.done() && bench.exec.steps_used() == 5 && bench.exec.has_ready());
  bench.exec.drain();  // nothing left of the grant: no progress
  VT_CHECK(bench.exec.steps_used() == 5 && !root.done());
  int grants = 1;
  while (!root.done() && grants < 100) {
    bench.exec.grant(5);
    bench.exec.drain();
    grants++;
  }
  VT_CHECK(root.done() && total == 10);
  VT_CHECK(grants == 5);  // 21 steps in portions of 5
}

VT_TEST(event_hands_a_value_to_its_waiter) {
  Bench bench;
  Event<uint32_t> event;
  Result<uint32_t> got = Status::kFailed;
  VT_CHECK(!event.waiting() && !event.signal(1));  // nobody waits: the signal is dropped
  Root root = waiter(&event, 500, &got);
  root.start(bench.exec);
  bench.at(0);
  VT_CHECK(event.waiting() && bench.timers.armed_count() == 1);
  bench.timers.advance(20);
  VT_CHECK(event.signal(77));
  VT_CHECK(root.done() && got.ok() && got.value == 77);
  VT_CHECK(!event.waiting() && bench.timers.armed_count() == 0);  // the timeout was taken down
  VT_CHECK(!event.signal(78));
}

VT_TEST(event_wait_times_out) {
  Bench bench;
  Event<uint32_t> event;
  Result<uint32_t> got = Status::kFailed;
  Root root = waiter(&event, 500, &got);
  root.start(bench.exec);
  bench.at(0);
  bench.at(499);
  VT_CHECK(!root.done());
  bench.at(500);
  VT_CHECK(root.done() && got.status == Status::kTimeout && !event.waiting());

  Result<uint32_t> poll = Status::kFailed;
  Root zero = waiter(&event, 0, &poll);  // a timeout of nothing still ends through a timer, not in the call
  zero.start(bench.exec);
  bench.exec.drain();
  VT_CHECK(!zero.done() && event.waiting());
  bench.at(500);
  VT_CHECK(zero.done() && poll.status == Status::kTimeout);
}

VT_TEST(event_fail_ends_the_wait_with_a_status) {
  Bench bench;
  Event<uint32_t> event;
  Result<uint32_t> got = Status::kFailed;
  VT_CHECK(!event.fail(Status::kLinkDown));  // nobody waits
  Root root = waiter(&event, 500, &got);
  root.start(bench.exec);
  bench.at(0);
  VT_CHECK(event.fail(Status::kLinkDown));
  VT_CHECK(root.done() && got.status == Status::kLinkDown && bench.timers.armed_count() == 0);
}

VT_TEST(event_has_one_waiter_and_a_second_gets_busy) {
  Bench bench;
  Event<uint32_t> event;
  Result<uint32_t> first = Status::kFailed, second = Status::kFailed;
  Root one = waiter(&event, 500, &first);
  Root two = waiter(&event, 500, &second);
  one.start(bench.exec);
  two.start(bench.exec);
  bench.at(0);
  VT_CHECK(!one.done() && two.done() && second.status == Status::kBusy);  // told at once
  VT_CHECK(event.waiting() && bench.timers.armed_count() == 1);           // the first is undisturbed
  VT_CHECK(event.signal(5) && one.done() && first.value == 5);
}

VT_TEST(destroying_a_waiting_root_is_a_clean_cancel) {
  Bench bench;
  Event<uint32_t> event;
  Life life;
  Status out = Status::kOk;
  {
    Root root = outer(&event, &life, &out);
    root.start(bench.exec);
    bench.at(0);
    VT_CHECK(life.alive == 2 && event.waiting() && bench.timers.armed_count() == 1);
    // Two frames, or one when an optimising compiler has folded the child's frame into its parent's.
    VT_CHECK(FramePool::stats().in_use >= 1 && FramePool::stats().in_use <= 2);
  }  // the root is destroyed while its child waits on the event
  VT_CHECK(life.alive == 0 && life.deaths == 2);
  VT_CHECK(life.died[0] == 'i' && life.died[1] == 'o');  // innermost first
  VT_CHECK(!event.waiting() && bench.timers.armed_count() == 0 && !bench.exec.has_ready());
  VT_CHECK(FramePool::stats().in_use == 0);
  VT_CHECK(!event.signal(1));  // and a late signal finds nobody
  bench.settle();
}

VT_TEST(destroying_a_ready_root_takes_it_off_the_ready_list) {
  Bench bench;
  uint32_t total = 0;
  {
    Root root = count_up(2, &total);
    root.start(bench.exec);
    VT_CHECK(bench.exec.has_ready());
  }
  VT_CHECK(!bench.exec.has_ready() && total == 0);
  bench.exec.drain();  // nothing left to resume: must not touch the freed frame
  VT_CHECK(FramePool::stats().in_use == 0);
}

VT_TEST(a_child_error_reaches_the_parent_as_a_status) {
  Bench bench;
  Event<uint32_t> event;
  Life life;
  Status out = Status::kOk;
  Root root = outer(&event, &life, &out);
  root.start(bench.exec);
  bench.at(0);
  bench.at(1000);  // the child's wait times out
  VT_CHECK(root.done() && out == Status::kTimeout && life.alive == 0);
}

VT_TEST(no_frame_for_a_child_is_an_error_value_not_a_crash) {
  Bench bench;
  FramePool::reset_stats();
  FramePool::set_limit(1);  // room for the root only
  uint32_t total = 7;
  Root root = count_up(3, &total);
  VT_CHECK(static_cast<bool>(root));
  root.start(bench.exec);
  bench.exec.drain();
  VT_CHECK(root.done() && total == 0);  // the first child could not be made: the loop stopped
  VT_CHECK(FramePool::stats().refused == 1);
  root.reset();

  FramePool::set_limit(0);
  Root none = count_up(3, &total);  // no frame for the root itself: an empty Root, nothing ran
  VT_CHECK(!none && total == 0);
  FramePool::set_limit(FramePool::kBlocks);
  VT_CHECK(FramePool::stats().in_use == 0);
}

VT_TEST(a_frame_larger_than_a_block_is_refused) {
  Bench bench;
  FramePool::reset_stats();
  Status status = Status::kOk;
  Root root = call_too_big(&status);
  root.start(bench.exec);
  bench.exec.drain();
  VT_CHECK(root.done() && status == Status::kNoMemory);
  VT_CHECK(FramePool::stats().largest_request > FramePool::kBlockBytes);
  root.reset();
  VT_CHECK(FramePool::stats().in_use == 0);
  FramePool::reset_stats();
}

// ---- the work budget cannot be walked round (review finding 1)

VT_TEST(a_retry_loop_on_a_busy_event_is_bounded_by_the_step_grant) {
  Bench bench;
  Event<uint32_t> event;
  Result<uint32_t> first = Status::kFailed;
  Root holder = waiter(&event, 100000, &first);  // the one waiter the event allows
  holder.start(bench.exec);
  bench.exec.drain();
  VT_CHECK(event.waiting());
  uint32_t turns = 0;
  Root root = retry_while_busy(&event, kRounds, &turns);
  check_budget_holds(&bench, &root, &turns);
  VT_CHECK(event.waiting() && !holder.done());  // the first waiter was never disturbed
  VT_CHECK(event.signal(9) && holder.done() && first.value == 9);
}

VT_TEST(a_poll_loop_on_a_sleep_that_is_due_is_bounded_by_the_step_grant) {
  Bench bench;
  bench.timers.advance(500);
  uint32_t turns = 0;
  Root root = poll_with_due_sleep(&bench.exec, kRounds, &turns);
  check_budget_holds(&bench, &root, &turns);
  VT_CHECK(bench.timers.armed_count() == 0);  // a due sleep arms no timer
}

VT_TEST(a_retry_loop_on_a_child_with_no_frame_is_bounded_by_the_step_grant) {
  Bench bench;
  FramePool::reset_stats();
  uint32_t turns = 0;
  Root root = retry_while_no_frame(kRounds, &turns);
  check_budget_holds(&bench, &root, &turns);
  root.reset();
  VT_CHECK(FramePool::stats().in_use == 0 && FramePool::stats().refused == kRounds);
  FramePool::reset_stats();
}

VT_TEST(a_due_sleep_and_a_busy_wait_never_finish_inside_the_step_that_awaits_them) {
  // What the three tests above rest on, one await at a time: after the step that awaits,
  // the coroutine is on the ready list and has not gone on.
  Bench bench;
  bench.timers.advance(40);
  ms_t woke = 0;
  Root sleepy = sleeper(&bench.exec, 0, &woke);
  sleepy.start(bench.exec);
  bench.exec.grant(1);
  bench.exec.drain();
  VT_CHECK(woke == 0 && !sleepy.done() && bench.exec.has_ready());
  bench.exec.grant(1);
  bench.exec.drain();
  VT_CHECK(woke == 40 && sleepy.done());

  Event<uint32_t> event;
  Result<uint32_t> first = Status::kFailed, second = Status::kFailed;
  Root one = waiter(&event, 500, &first);
  Root two = waiter(&event, 500, &second);
  one.start(bench.exec);
  two.start(bench.exec);
  bench.exec.grant(2);
  bench.exec.drain();
  VT_CHECK(!two.done() && second.status == Status::kFailed && bench.exec.has_ready());
  bench.exec.grant(1);
  bench.exec.drain();
  VT_CHECK(two.done() && second.status == Status::kBusy && !one.done() && event.waiting());
}

// ---- an Event that dies before its waiter (review finding 3)

namespace {

// An Event whose life the test ends by hand. Its storage is static. After the end it is
// filled with a pattern, and under AddressSanitizer poisoned, so that a waiter that still
// reaches for its event is caught: a write by the pattern in every build, a read by ASan.
class MortalEvent {
 public:
  MortalEvent() : event_(new (storage_) Event<uint32_t>()) {}
  ~MortalEvent() {
    if (event_ != nullptr)
      kill();
#ifdef VT_HAS_ASAN
    ASAN_UNPOISON_MEMORY_REGION(storage_, sizeof(storage_));
#endif
  }
  MortalEvent(const MortalEvent &) = delete;
  MortalEvent &operator=(const MortalEvent &) = delete;

  Event<uint32_t> *get() { return event_; }
  void kill() {
    event_->~Event<uint32_t>();
    event_ = nullptr;
    std::memset(storage_, kPattern, sizeof(storage_));
#ifdef VT_HAS_ASAN
    ASAN_POISON_MEMORY_REGION(storage_, sizeof(storage_));
#endif
  }
  // True when nothing has written to the dead event's storage.
  bool untouched() {
#ifdef VT_HAS_ASAN
    ASAN_UNPOISON_MEMORY_REGION(storage_, sizeof(storage_));
#endif
    bool same = true;
    for (const uint8_t byte : storage_)
      same = same && byte == kPattern;
#ifdef VT_HAS_ASAN
    ASAN_POISON_MEMORY_REGION(storage_, sizeof(storage_));
#endif
    return same;
  }

 private:
  static constexpr uint8_t kPattern = 0xA5;
  alignas(Event<uint32_t>) static inline uint8_t storage_[sizeof(Event<uint32_t>)];
  Event<uint32_t> *event_;
};

}  // namespace

VT_TEST(an_event_destroyed_under_its_waiter_ends_the_wait_and_the_timeout_touches_nothing) {
  Bench bench;
  MortalEvent mortal;
  Result<uint32_t> got = Status::kFailed;
  Root root = waiter(mortal.get(), 500, &got);
  root.start(bench.exec);
  bench.at(0);
  VT_CHECK(mortal.get()->waiting() && bench.timers.armed_count() == 1);
  mortal.kill();  // the owner of the event goes away first
  // The wait is over: its timeout is taken down, and the coroutine is queued, not run.
  VT_CHECK(bench.timers.armed_count() == 0 && bench.exec.has_ready() && !root.done());
  bench.at(500);  // the moment the old timeout would have struck
  VT_CHECK(root.done() && got.status == Status::kCancelled);
  VT_CHECK(mortal.untouched());
  root.reset();
  VT_CHECK(mortal.untouched() && FramePool::stats().in_use == 0);
}

VT_TEST(an_event_destroyed_under_its_waiter_and_then_a_cancel_touches_nothing) {
  Bench bench;
  MortalEvent mortal;
  Life life;
  Status out = Status::kOk;
  Root root = outer(mortal.get(), &life, &out);  // a child waits on the event
  root.start(bench.exec);
  bench.at(0);
  VT_CHECK(life.alive == 2 && mortal.get()->waiting());
  mortal.kill();
  root.reset();  // the cancel: the waiter is destroyed after its event
  VT_CHECK(life.alive == 0 && mortal.untouched());
  VT_CHECK(bench.timers.armed_count() == 0 && !bench.exec.has_ready() && FramePool::stats().in_use == 0);
  bench.settle();
  VT_CHECK(mortal.untouched());
}

VT_TEST(an_event_destroyed_after_it_settled_a_wait_is_not_touched_by_that_waiter) {
  // The waiter has its value and is queued. Its event dies before the coroutine runs on.
  Bench bench;
  MortalEvent mortal;
  Result<uint32_t> got = Status::kFailed;
  Root root = waiter(mortal.get(), 500, &got);
  root.start(bench.exec);
  bench.at(0);
  bench.exec.grant(0);  // no step may run: the signal only queues the waiter
  VT_CHECK(mortal.get()->signal(31) && !root.done() && !mortal.get()->waiting());
  mortal.kill();
  bench.exec.grant(8);
  bench.exec.drain();
  VT_CHECK(root.done() && got.ok() && got.value == 31 && mortal.untouched());
  root.reset();
  VT_CHECK(mortal.untouched());
}

VT_TEST(an_event_destroyed_while_a_second_waiter_is_being_told_busy_is_not_touched) {
  Bench bench;
  MortalEvent mortal;
  Result<uint32_t> first = Status::kFailed, second = Status::kFailed;
  Root one = waiter(mortal.get(), 500, &first);
  Root two = waiter(mortal.get(), 500, &second);
  one.start(bench.exec);
  two.start(bench.exec);
  bench.exec.grant(2);  // each reaches its wait. The second is queued with kBusy, not yet told
  bench.exec.drain();
  VT_CHECK(!one.done() && !two.done());
  mortal.kill();
  bench.exec.grant(8);
  bench.exec.drain();
  VT_CHECK(one.done() && first.status == Status::kCancelled);
  VT_CHECK(two.done() && second.status == Status::kBusy && mortal.untouched());
  one.reset();
  two.reset();
  VT_CHECK(mortal.untouched() && bench.timers.armed_count() == 0);
}
