#pragma once
// The coroutine runtime: everything a C++20 coroutine in the core needs and nothing else.
// Lifted from spike E. Rules: docs/design/core-contracts.md,
// "Coroutines". Read those before adding a coroutine or an awaitable.
//
//   FramePool    where coroutine frames live: a fixed set of fixed-size blocks, no heap.
//   Executor     the one place a coroutine is ever resumed from.
//   Root         a top-level coroutine, held by an OpTable slot. Destroying it cancels it.
//   Task<T>      a coroutine that another coroutine awaits. The await gives a Result<T>.
//   SleepUntil   wait for a time.
//   Event<T>     wait for someone to signal a small value, or for a timeout.
//
// What the rest of the code relies on:
//   * Nothing resumes a coroutine directly. Timers and events put it on the executor's
//     ready list and the executor's drain loop runs it. So a coroutine never runs inside
//     another one, and the native stack is always "entry point, drain, one coroutine".
//   * EVERY await suspends, and every resumption is one step of the executor. That holds
//     for the awaits that have their answer at once as well: a sleep that is already due,
//     an event that has a waiter (kBusy), a child with no frame (kNoMemory). None of them
//     carries on inside the step that awaited. So the step grant of an entry point bounds
//     any loop a coroutine can write, and "busy, try again" cannot hold the loop thread.
//     An awaitable added here must keep the rule: await_ready is false, and await_suspend
//     either leaves the coroutine waiting or posts it with Chain::resume_soon.
//   * A root and the tasks it awaits form a chain, and a chain waits in exactly one place
//     at a time. The timer and the ready-list entry for that wait belong to the chain (they
//     sit in the root's promise), not to each awaiter. That keeps awaiters small, which
//     matters on GCC: it gives every awaiter in a function its own room in the frame.
//   * A suspended root can be destroyed at any time, and its whole chain goes with it: the
//     chain's timer and ready entry, every awaiter's place in whatever it waited on, and the
//     locals of every coroutine in the chain, innermost first. That is cancellation.
//   * A frame that cannot be allocated is the ordinary error kNoMemory, not a crash.

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <type_traits>
#include <utility>

#include "vc_config.h"
#include "vc_result.h"
#include "vc_timers.h"

namespace vcore {

// ---------------------------------------------------------------------------- frames

class FramePool {
 public:
  static constexpr size_t kBlockBytes = kFrameBlockBytes;
  static constexpr size_t kBlocks = kFramePoolBlocks;

  struct Stats {
    uint16_t in_use;
    uint16_t high_water;
    uint32_t largest_request;  // bytes. Above kBlockBytes means a coroutine that can never run
    uint32_t refused;          // requests that got nullptr
    uint32_t bad_release;      // releases of a block that was not in use: a bug in the caller, ignored
  };

  static void *allocate(size_t bytes) noexcept;  // nullptr when it does not fit or nothing is free
  static void release(void *block) noexcept;

  static const Stats &stats() noexcept;
  static void reset_stats() noexcept;
  // Tests: act as if the pool had only `blocks` blocks.
  static void set_limit(size_t blocks) noexcept;
};

// ---------------------------------------------------------------------------- executor

class Executor;

// A place on the executor's ready list. It takes itself off when it is destroyed.
class Ready {
 public:
  Ready() = default;
  ~Ready();
  Ready(const Ready &) = delete;
  Ready &operator=(const Ready &) = delete;

 private:
  friend class Executor;
  Executor *exec_ = nullptr;
  Ready *prev_ = nullptr;
  Ready *next_ = nullptr;
  std::coroutine_handle<> handle_;
};

class Executor {
 public:
  explicit Executor(Timers &timers) : timers_(timers) {}
  Executor(const Executor &) = delete;
  Executor &operator=(const Executor &) = delete;

  Timers &timers() { return timers_; }
  ms_t now() const { return timers_.now(); }

  void post(Ready &ready, std::coroutine_handle<> handle);  // run `handle` at the next drain
  void unpost(Ready &ready);

  // Allow `steps` more coroutine steps. The Core calls this at the start of every entry
  // point. Until someone calls it there is no limit.
  void grant(unsigned steps) {
    steps_left_ = steps;
    steps_used_ = 0;
  }
  unsigned steps_used() const { return steps_used_; }

  // Run ready coroutines one after the other until none is left or the grant is used up.
  // A call from inside a coroutine does nothing: the loop already running picks the work up.
  void drain();
  bool draining() const { return draining_; }
  // True only while a coroutine is on the stack: from the moment a step is resumed to the
  // moment it suspends or ends. False in the call made between steps.
  bool in_step() const { return in_step_; }
  bool has_ready() const { return head_ != nullptr; }

  // Called after each coroutine step, with no coroutine on the stack. The OpTable uses it
  // to reap finished operations and to carry out cancels.
  void set_between(void (*fn)(void *ctx), void *ctx) {
    between_ = fn;
    between_ctx_ = ctx;
  }

 private:
  Timers &timers_;
  Ready *head_ = nullptr;
  Ready *tail_ = nullptr;
  bool draining_ = false;
  bool in_step_ = false;
  unsigned steps_left_ = ~0u;
  unsigned steps_used_ = 0;
  void (*between_)(void *) = nullptr;
  void *between_ctx_ = nullptr;
};

// What a root and everything it awaits share: where they run, and the one wait they can
// be in. It lives in the root's promise.
struct Chain {
  Executor *exec = nullptr;
  Timer timer;
  Ready ready;

  void resume_soon(std::coroutine_handle<> handle) { exec->post(ready, handle); }
  // For timer and event callbacks: queue the coroutine and run it if the grant allows.
  void wake(std::coroutine_handle<> handle) {
    exec->post(ready, handle);
    exec->drain();
  }
};

// A class whose member functions are coroutines derives from this. It is the one kind of
// object a coroutine may take by reference (its own `this`), because it outlives every
// coroutine it starts: it owns the OpTable slots or is owned alongside them.
struct CoroOwner {};

// ---------------------------------------------------------------------------- coroutine types

struct PromiseBase {
  Chain *chain = nullptr;
  std::coroutine_handle<> continuation;  // who awaits us; empty for a root

  // The frame comes from the pool. Because the promise has
  // get_return_object_on_allocation_failure, the compiler tests the result for nullptr
  // and does not touch the frame then.
  static void *operator new(size_t bytes) noexcept { return FramePool::allocate(bytes); }
  static void operator delete(void *frame, size_t) noexcept { FramePool::release(frame); }

  std::suspend_always initial_suspend() const noexcept { return {}; }
  void unhandled_exception() const noexcept { std::abort(); }  // exceptions are off

  // At the end, stay suspended and queue whoever awaits us. No direct transfer: the drain
  // loop runs the continuation, so the stack does not grow with the depth of the calls.
  struct Final {
    bool await_ready() const noexcept { return false; }
    template<typename P> void await_suspend(std::coroutine_handle<P> self) const noexcept {
      PromiseBase &promise = self.promise();
      if (promise.continuation)
        promise.chain->resume_soon(promise.continuation);
    }
    void await_resume() const noexcept {}
  };
  Final final_suspend() const noexcept { return {}; }
};

// For a Task that has nothing to hand back but its Status.
struct Unit {};

// A coroutine awaited by another coroutine: `Result<X> r = co_await something(...);`.
// It starts when it is awaited. It can only be awaited as a temporary, which keeps the
// rule "a child never outlives the statement that made it" in the type system.
// `co_return value;` and `co_return Status::kSomething;` both work.
template<typename T> class [[nodiscard]] Task {
 public:
  struct promise_type : PromiseBase {
    Result<T> value{Status::kCancelled};

    Task get_return_object() noexcept { return Task(std::coroutine_handle<promise_type>::from_promise(*this)); }
    static Task get_return_object_on_allocation_failure() noexcept { return Task(nullptr); }
    void return_value(Result<T> result) noexcept { value = result; }
  };

  Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Task(const Task &) = delete;
  Task &operator=(const Task &) = delete;
  Task &operator=(Task &&) = delete;
  ~Task() {
    if (handle_)
      handle_.destroy();
  }

  struct Awaiter {
    std::coroutine_handle<promise_type> child;

    bool await_ready() const noexcept { return false; }
    template<typename P> void await_suspend(std::coroutine_handle<P> parent) const noexcept {
      if (!child) {
        // No frame for the child. The parent gets kNoMemory, and gets it in a later step.
        parent.promise().chain->resume_soon(parent);
        return;
      }
      promise_type &promise = child.promise();
      promise.chain = parent.promise().chain;
      promise.continuation = parent;
      promise.chain->resume_soon(child);
    }
    Result<T> await_resume() const noexcept { return child ? child.promise().value : Result<T>(Status::kNoMemory); }
  };
  Awaiter operator co_await() &&noexcept { return Awaiter{handle_}; }

 private:
  explicit Task(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
  std::coroutine_handle<promise_type> handle_;
};

// A top-level coroutine. Empty when its frame could not be allocated.
class [[nodiscard]] Root {
 public:
  struct promise_type : PromiseBase {
    Chain own;  // the chain this root heads

    Root get_return_object() noexcept { return Root(std::coroutine_handle<promise_type>::from_promise(*this)); }
    static Root get_return_object_on_allocation_failure() noexcept { return Root(nullptr); }
    void return_void() const noexcept {}
  };

  Root() = default;
  Root(Root &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Root &operator=(Root &&other) noexcept {
    if (this != &other) {
      reset();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  Root(const Root &) = delete;
  Root &operator=(const Root &) = delete;
  ~Root() { reset(); }

  explicit operator bool() const { return static_cast<bool>(handle_); }
  bool done() const { return handle_ && handle_.done(); }

  void start(Executor &exec) {
    promise_type &promise = handle_.promise();
    promise.own.exec = &exec;
    promise.chain = &promise.own;
    promise.own.resume_soon(handle_);
  }

  // Destroy the frame, and with it the whole chain. Only while it is suspended: the
  // executor must not be inside it.
  void reset() {
    if (handle_) {
      handle_.destroy();
      handle_ = nullptr;
    }
  }

 private:
  explicit Root(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
  std::coroutine_handle<promise_type> handle_;
};

// ---------------------------------------------------------------------------- waiting for time

// `co_await SleepUntil(deadline);` A deadline that has passed still gives the step up: the
// coroutine carries on in a later step, at the same time.
class SleepUntil {
 public:
  explicit SleepUntil(ms_t deadline) : deadline_(deadline) {}
  SleepUntil(const SleepUntil &) = delete;
  SleepUntil &operator=(const SleepUntil &) = delete;

  bool await_ready() const noexcept { return false; }
  template<typename P> void await_suspend(std::coroutine_handle<P> handle) noexcept {
    wait(handle.promise().chain, handle);
  }
  void await_resume() const noexcept {}

 private:
  void wait(Chain *chain, std::coroutine_handle<> handle) noexcept;
  static void fired(void *self);

  ms_t deadline_;
  Chain *chain_ = nullptr;
  std::coroutine_handle<> handle_;
};

// ---------------------------------------------------------------------------- waiting for an event

// The part of Event<T> that does not depend on T.
class EventBase {
 public:
  EventBase() = default;
  // An event may be destroyed while a coroutine waits on it. That wait ends with
  // kCancelled, in a later step, and never touches the event again.
  ~EventBase();
  EventBase(const EventBase &) = delete;
  EventBase &operator=(const EventBase &) = delete;

  bool waiting() const { return waiter_ != nullptr; }
  // End the current wait with an error, for example when the link it watches goes down.
  // False when nobody waits.
  bool fail(Status why);

 protected:
  class WaitBase {
   public:
    WaitBase(EventBase &event, uint32_t timeout_ms) : event_(&event), timeout_ms_(timeout_ms) {}
    ~WaitBase();
    WaitBase(const WaitBase &) = delete;
    WaitBase &operator=(const WaitBase &) = delete;

   protected:
    friend class EventBase;
    void wait(Chain *chain, std::coroutine_handle<> handle) noexcept;
    void finish(Status status);
    void settle(Status status);  // ended by a signal, a fail() or the timeout
    void orphaned();             // ended because the event itself is being destroyed
    static void timed_out(void *self);

    // Set only while this wait is the event's waiter. Null before, after, and for a wait
    // that was told kBusy: an event that is gone cannot be reached through it.
    EventBase *event_;
    uint32_t timeout_ms_;
    Status status_ = Status::kTimeout;
    Chain *chain_ = nullptr;
    std::coroutine_handle<> handle_;
  };

  // For Event<T>::signal, which is not a friend of WaitBase.
  static void settle(WaitBase *waiter, Status status) { waiter->settle(status); }

  WaitBase *waiter_ = nullptr;
};

// Something a coroutine can wait for: `Result<T> r = co_await event.wait(timeout_ms);`.
// The result is the signalled value, kTimeout, the status given to fail(), kCancelled when
// the event was destroyed under the wait, or kBusy when
// another coroutine already waits here (one waiter at a time, and that one is not disturbed).
// kBusy arrives in a later step, never inside the step that asked.
// A signal with nobody waiting is dropped: an event is not a queue.
template<typename T> class Event : public EventBase {
  static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 8,
                "an Event carries a small plain value: it is copied into the waiting coroutine's frame");

 public:
  class [[nodiscard]] Wait : public WaitBase {
   public:
    using WaitBase::WaitBase;

    bool await_ready() const noexcept { return false; }
    template<typename P> void await_suspend(std::coroutine_handle<P> handle) noexcept {
      wait(handle.promise().chain, handle);
    }
    Result<T> await_resume() const noexcept { return status_ == Status::kOk ? Result<T>(value_) : Result<T>(status_); }

   private:
    friend class Event;
    T value_{};
  };

  Wait wait(uint32_t timeout_ms) { return Wait(*this, timeout_ms); }

  // Hand `value` to the waiting coroutine. False when nobody waits.
  bool signal(T value) {
    if (waiter_ == nullptr)
      return false;
    Wait *waiter = static_cast<Wait *>(waiter_);
    waiter->value_ = value;
    settle(waiter, Status::kOk);
    return true;
  }
};

}  // namespace vcore

// ---------------------------------------------------------------------------- the parameter rule
//
// The compiler looks a coroutine's promise type up through std::coroutine_traits, giving it
// the declared type of every parameter (for a member function, a reference to the object
// comes first). That is the hook for a rule the language does not have:
//   * a value parameter must be small and plain (it is copied into the frame);
//   * a reference parameter is refused, because what it refers to can be gone by the time
//     the coroutine runs on after its first wait. The one exception is a reference to a
//     CoroOwner, which is how a member coroutine receives its object.
// A lambda coroutine is refused as a side effect: its closure is not a CoroOwner.

namespace vcore::detail {

template<typename P>
inline constexpr bool kCoroParamOk =
    std::is_lvalue_reference_v<P>
        ? std::is_base_of_v<CoroOwner, std::remove_cvref_t<P>>
        : (!std::is_rvalue_reference_v<P> && std::is_trivially_copyable_v<P> && sizeof(P) <= 2 * sizeof(void *));

}  // namespace vcore::detail

template<typename T, typename... Params> struct std::coroutine_traits<vcore::Task<T>, Params...> {
  static_assert((vcore::detail::kCoroParamOk<Params> && ...),
                "coroutine parameters: small plain values and pointers only, no references "
                "(docs/design/core-contracts.md, coroutine rule 5)");
  using promise_type = typename vcore::Task<T>::promise_type;
};

template<typename... Params> struct std::coroutine_traits<vcore::Root, Params...> {
  static_assert((vcore::detail::kCoroParamOk<Params> && ...),
                "coroutine parameters: small plain values and pointers only, no references "
                "(docs/design/core-contracts.md, coroutine rule 5)");
  using promise_type = vcore::Root::promise_type;
};
