#include "vc_ops.h"

#include <utility>

namespace vcore {

OpTable::OpTable(Executor &exec, Ticket first_ticket) : exec_(exec), next_ticket_(first_ticket != 0 ? first_ticket : 1) {
  exec_.set_between(&OpTable::between, this);
}

OpTable::~OpTable() {
  shutdown();  // while the executor and the timers they point into still exist
  exec_.set_between(nullptr, nullptr);
}

void OpTable::shutdown() {
  for (Slot &slot : slots_) {
    slot.task.reset();
    slot.used = false;
    slot.cancel_asked = false;
  }
  exec_.timers().disarm(kick_);
}

bool OpTable::idle() const { return in_hand() == 0; }

size_t OpTable::in_hand() const {
  size_t count = 0;
  for (const Slot &slot : slots_) {
    if (slot.used)
      count++;
  }
  return count;
}

OpTable::Slot *OpTable::claim(Completion done) {
  for (Slot &slot : slots_) {
    if (slot.used)
      continue;
    slot.used = true;
    slot.started = false;
    slot.cancel_asked = false;
    slot.result = Status::kCancelled;
    slot.done = done;
    slot.order = next_order_++;
    slot.ticket = next_ticket_;
    next_ticket_ = next_ticket_ == ~Ticket{0} ? Ticket{1} : next_ticket_ + 1;  // never 0
    return &slot;
  }
  return nullptr;
}

Started OpTable::launch(Slot *slot, Root task) {
  if (!task) {
    slot->used = false;
    return Started{Status::kNoMemory, 0};
  }
  slot->task = std::move(task);
  // The coroutine first runs from this timer, so the caller has its ticket before
  // anything can complete.
  exec_.timers().arm_at(kick_, exec_.now(), &OpTable::kicked, this);
  return Started{Status::kOk, slot->ticket};
}

void OpTable::cancel(Ticket ticket) {
  if (ticket == 0)
    return;
  for (Slot &slot : slots_) {
    if (!slot.used || slot.ticket != ticket)
      continue;
    if (exec_.draining()) {
      slot.cancel_asked = true;  // a coroutine is running: reap() does it once none is
      return;
    }
    end(slot, Status::kCancelled);
    return;
  }
}

void OpTable::kicked(void *self) {
  auto *table = static_cast<OpTable *>(self);
  table->start_waiting();
  table->exec_.drain();
}

void OpTable::start_waiting() {
  for (;;) {  // oldest request first
    Slot *oldest = nullptr;
    for (Slot &slot : slots_) {
      // The order counter wraps: compare by distance, not by value.
      if (slot.used && !slot.started &&
          (oldest == nullptr || static_cast<int16_t>(static_cast<uint16_t>(slot.order - oldest->order)) < 0))
        oldest = &slot;
    }
    if (oldest == nullptr)
      return;
    oldest->started = true;
    oldest->task.start(exec_);
  }
}

void OpTable::between(void *self) { static_cast<OpTable *>(self)->reap(); }

// Runs after every coroutine step, with no coroutine on the stack.
void OpTable::reap() {
  bool again = true;
  while (again) {  // a completion may cancel or finish another slot: look until nothing moves
    again = false;
    for (Slot &slot : slots_) {
      if (!slot.used)
        continue;
      if (slot.task.done()) {
        end(slot, slot.result);
        again = true;
      } else if (slot.cancel_asked) {
        end(slot, Status::kCancelled);
        again = true;
      }
    }
  }
}

void OpTable::end(Slot &slot, Status status) {
  // Destroying the coroutine is the cancel: its locals are destructed, which runs every
  // guard. For a finished one it only frees the frame.
  slot.task.reset();
  const Completion done = slot.done;
  const Ticket ticket = slot.ticket;
  slot.used = false;
  slot.cancel_asked = false;
  if (done.fn != nullptr)
    done.fn(done.ctx, ticket, status);  // last: the callback may start the next operation in this slot
}

}  // namespace vcore
