#pragma once
// OpTable: the slots that hold running operations (top-level coroutines).
//
// It gives every operation the same life: accepted with a ticket, started from a timer
// event (never inside the caller), cancelled by destroying it between steps, and completed
// exactly once through a callback that runs with no coroutine on the stack.
// Contract: docs/design/core-contracts.md, 1.6 to 1.8 and coroutine rules 7 and 9.

#include <cstddef>
#include <cstdint>

#include "vc_config.h"
#include "vc_coro.h"
#include "vc_result.h"

namespace vcore {

// Names one accepted operation. 0 is "none". A ticket is not handed out a second time
// until four thousand million operations later, so one that a caller kept too long names
// nothing in hand and cancels nobody else's operation.
using Ticket = uint32_t;

struct Started {
  Status status;
  Ticket ticket;
  bool ok() const { return status == Status::kOk; }
};

// Called once per accepted operation, between coroutine steps. It may start or cancel
// other operations.
struct Completion {
  void (*fn)(void *ctx, Ticket ticket, Status status) = nullptr;
  void *ctx = nullptr;
};

class OpTable {
 public:
  class Slot {
   public:
    // The operation's coroutine writes its outcome here just before it ends. An operation
    // that is destroyed before that completes as kCancelled.
    Status result = Status::kCancelled;

   private:
    friend class OpTable;
    Root task;
    Completion done;
    uint16_t order = 0;  // lower is older
    Ticket ticket = 0;
    bool used = false;
    bool started = false;  // its coroutine has been handed to the executor
    bool cancel_asked = false;
  };

  // `first_ticket` is the first ticket handed out. Only a test has a reason to give one.
  explicit OpTable(Executor &exec, Ticket first_ticket = 1);
  ~OpTable();
  OpTable(const OpTable &) = delete;
  OpTable &operator=(const OpTable &) = delete;

  // Step 1 of starting an operation: take a slot. nullptr when every slot is taken.
  Slot *claim(Completion done);
  // Step 2: hand over the coroutine, which was created with the slot as an argument.
  // An empty root (no frame for it) frees the slot again and reports kNoMemory; nothing
  // has run. On kOk the first step runs from a timer in a later tick.
  Started launch(Slot *slot, Root task);

  // Give an operation up. Its coroutine is destroyed, which runs its guards, and its
  // completion is called with kCancelled: at once, or after the current step if a
  // coroutine is running. A ticket that names nothing in hand is ignored.
  void cancel(Ticket ticket);

  // Destroy every operation without calling anyone back. For the owner's destructor: the
  // guards of the operations run here, while the objects they refer to still exist.
  void shutdown();

  bool idle() const;
  size_t in_hand() const;
  // The ticket a claimed slot was given.
  static Ticket ticket_of(const Slot *slot) { return slot->ticket; }

 private:
  static void kicked(void *self);
  static void between(void *self);
  void start_waiting();
  void reap();
  void end(Slot &slot, Status status);

  Executor &exec_;
  Timer kick_;
  Ticket next_ticket_ = 1;
  uint16_t next_order_ = 0;
  Slot slots_[kOpSlots];
};

}  // namespace vcore
