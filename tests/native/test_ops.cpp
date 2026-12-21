// OpTable: the life of an operation. Accepted with a ticket, started from a timer, cancelled
// by destruction between steps, completed exactly once.
#include "vc_ops.h"
#include "vt.h"

using namespace vcore;

namespace {

struct Done {
  int calls = 0;
  Status status = Status::kOk;
  Ticket ticket = 0;
};

// A small owner of operations, the way an engine will be one.
class Owner final : public CoroOwner {
 public:
  Timers timers;
  Executor exec{timers};
  OpTable ops{exec};
  Event<uint32_t> gate;
  int guards = 0;     // guards alive now
  int releases = 0;   // guards that have run their cleanup
  int first_steps = 0;
  char order[8] = {};
  Done done[4];

  // Hooks for the re-entrancy tests.
  int cancel_inside_step_of = -1;  // this operation cancels itself from inside its own step
  Ticket also_cancel = 0;          // ... and this other one
  int in_completion_of = -1;       // when this one completes ...
  Ticket completion_cancels = 0;   // ... cancel that ticket
  int completion_starts = -1;      // ... and start that operation

  // An operation that waits on the gate for `timeout_ms` and ends with the wait's status.
  Started start(int index, uint32_t timeout_ms) {
    ctx_[index] = Ctx{this, index};
    OpTable::Slot *slot = ops.claim(Completion{&Owner::completed, &ctx_[index]});
    if (slot == nullptr)
      return Started{Status::kQueueFull, 0};
    const Started started = ops.launch(slot, wait_op(slot, index, timeout_ms));
    done[index].ticket = started.ticket;
    return started;
  }

  // One pass: timers, then whatever became ready.
  void at(ms_t now) {
    timers.advance(now);
    (void) timers.run_due(1000);
    exec.drain();
  }

 private:
  struct Ctx {
    Owner *owner;
    int index;
  };

  class Guard {
   public:
    explicit Guard(Owner *owner) : owner_(owner) { owner_->guards++; }
    ~Guard() {
      owner_->guards--;
      owner_->releases++;
    }
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;

   private:
    Owner *owner_;
  };

  Root wait_op(OpTable::Slot *slot, int index, uint32_t timeout_ms) {
    Guard guard(this);
    order[first_steps < 7 ? first_steps : 7] = static_cast<char>('0' + index);
    first_steps++;
    if (index == cancel_inside_step_of) {
      ops.cancel(done[index].ticket);  // from inside our own running step
      ops.cancel(also_cancel);
      VT_CHECK(done[index].calls == 0);  // nothing happens until this step has returned
    }
    Result<uint32_t> got = co_await gate.wait(timeout_ms);
    slot->result = got.status;
  }

  static void completed(void *ctx, Ticket ticket, Status status) {
    auto *c = static_cast<Ctx *>(ctx);
    Owner *owner = c->owner;
    Done &done = owner->done[c->index];
    done.calls++;
    done.status = status;
    VT_CHECK(ticket == done.ticket);
    VT_CHECK(!owner->exec.in_step());  // a completion runs between steps, never inside one
    if (c->index == owner->in_completion_of) {
      owner->in_completion_of = -1;
      owner->ops.cancel(owner->completion_cancels);
      if (owner->completion_starts >= 0)
        VT_CHECK(owner->start(owner->completion_starts, 50).ok());
    }
  }

  Ctx ctx_[4];
};

}  // namespace

VT_TEST(an_operation_never_completes_or_runs_inside_start) {
  Owner owner;
  owner.timers.advance(100);
  const Started started = owner.start(0, 30);
  VT_CHECK(started.ok() && started.ticket != 0);
  VT_CHECK(owner.first_steps == 0 && owner.done[0].calls == 0);  // not even its first step
  VT_CHECK(!owner.ops.idle() && owner.ops.in_hand() == 1);
  owner.exec.drain();  // draining alone does not start it: the start is a timer event
  VT_CHECK(owner.first_steps == 0);
  owner.at(100);
  VT_CHECK(owner.first_steps == 1 && owner.guards == 1 && owner.done[0].calls == 0);
  owner.at(130);
  VT_CHECK(owner.done[0].calls == 1 && owner.done[0].status == Status::kTimeout);
  VT_CHECK(owner.ops.idle() && owner.guards == 0 && owner.timers.armed_count() == 0);
  VT_CHECK(FramePool::stats().in_use == 0);
}

VT_TEST(operations_start_oldest_first_and_a_third_is_refused) {
  Owner owner;
  VT_CHECK(owner.start(1, 10).ok());
  VT_CHECK(owner.start(0, 500).ok());
  const Started third = owner.start(2, 10);
  VT_CHECK(third.status == Status::kQueueFull && third.ticket == 0);  // both slots are taken
  owner.at(0);
  VT_CHECK(owner.first_steps == 2 && owner.order[0] == '1' && owner.order[1] == '0');
  // Both wait on the same event: the second one is told kBusy, in its next step, and completes.
  VT_CHECK(owner.done[0].calls == 1 && owner.done[0].status == Status::kBusy);
  owner.at(10);
  VT_CHECK(owner.done[1].calls == 1 && owner.done[1].status == Status::kTimeout);
  VT_CHECK(owner.start(2, 10).ok());  // a slot is free again
  owner.at(10);
  owner.at(20);
  VT_CHECK(owner.done[2].calls == 1 && owner.ops.idle() && owner.done[2].status == Status::kTimeout);
  VT_CHECK(owner.done[1].ticket != owner.done[0].ticket);
}

VT_TEST(cancel_before_the_first_step) {
  Owner owner;
  const Started started = owner.start(0, 30);
  owner.ops.cancel(started.ticket);
  VT_CHECK(owner.done[0].calls == 1 && owner.done[0].status == Status::kCancelled);
  VT_CHECK(owner.first_steps == 0 && owner.releases == 0);  // it never ran, so there is nothing to undo
  VT_CHECK(owner.ops.idle() && FramePool::stats().in_use == 0);
  owner.at(0);  // the start timer finds nothing to start
  VT_CHECK(owner.first_steps == 0 && owner.done[0].calls == 1);
  owner.ops.cancel(started.ticket);  // a ticket that names nothing is ignored
  owner.ops.cancel(0);
  owner.ops.cancel(200);
  owner.ops.cancel(static_cast<Ticket>(0x100u + started.ticket));  // the same low byte is another ticket
  VT_CHECK(owner.done[0].calls == 1);
}

VT_TEST(cancel_mid_wait_runs_the_guard_and_completes_once) {
  Owner owner;
  const Started started = owner.start(0, 500);
  owner.at(0);
  VT_CHECK(owner.guards == 1 && owner.gate.waiting());
  owner.timers.advance(40);
  owner.ops.cancel(started.ticket);
  VT_CHECK(owner.done[0].calls == 1 && owner.done[0].status == Status::kCancelled);
  VT_CHECK(owner.guards == 0 && owner.releases == 1);
  VT_CHECK(!owner.gate.waiting() && owner.timers.armed_count() == 0 && owner.ops.idle());
  VT_CHECK(FramePool::stats().in_use == 0);
  owner.at(500);  // the old timeout is gone
  VT_CHECK(owner.done[0].calls == 1);
  VT_CHECK(owner.start(1, 5).ok());  // and the table is usable
  owner.at(500);
  owner.at(505);
  VT_CHECK(owner.done[1].calls == 1 && owner.done[1].status == Status::kTimeout);
}

VT_TEST(cancel_from_inside_a_running_step_waits_for_the_step_to_return) {
  Owner owner;
  owner.cancel_inside_step_of = 0;
  VT_CHECK(owner.start(0, 500).ok());
  VT_CHECK(owner.start(1, 500).ok());
  owner.also_cancel = owner.done[1].ticket;  // the first one also cancels the second, which has not started
  owner.at(0);
  VT_CHECK(owner.done[0].calls == 1 && owner.done[0].status == Status::kCancelled);
  VT_CHECK(owner.done[1].calls == 1 && owner.done[1].status == Status::kCancelled);
  VT_CHECK(owner.first_steps == 1 && owner.releases == 1 && owner.guards == 0);
  VT_CHECK(owner.ops.idle() && owner.timers.armed_count() == 0 && !owner.gate.waiting());
  VT_CHECK(FramePool::stats().in_use == 0);
}

VT_TEST(a_completion_may_cancel_and_start_operations) {
  Owner owner;
  VT_CHECK(owner.start(0, 10).ok());
  VT_CHECK(owner.start(1, 500).ok());
  owner.in_completion_of = 1;  // the one that ends first (told kBusy at once)
  owner.completion_cancels = owner.done[0].ticket;
  owner.completion_starts = 2;
  owner.at(0);
  VT_CHECK(owner.done[1].calls == 1 && owner.done[1].status == Status::kBusy);
  VT_CHECK(owner.done[0].calls == 1 && owner.done[0].status == Status::kCancelled);
  VT_CHECK(owner.done[2].calls == 0 && owner.ops.in_hand() == 1);  // the new one waits for its own start
  owner.at(0);
  VT_CHECK(owner.first_steps == 3);
  owner.at(50);
  VT_CHECK(owner.done[2].calls == 1 && owner.done[2].status == Status::kTimeout && owner.ops.idle());
  VT_CHECK(owner.guards == 0 && FramePool::stats().in_use == 0);
}

VT_TEST(no_frame_for_an_operation_refuses_it_before_anything_runs) {
  Owner owner;
  FramePool::set_limit(0);
  const Started refused = owner.start(0, 10);
  FramePool::set_limit(FramePool::kBlocks);
  VT_CHECK(refused.status == Status::kNoMemory && refused.ticket == 0);
  VT_CHECK(owner.ops.idle() && owner.done[0].calls == 0);
  owner.at(0);
  VT_CHECK(owner.first_steps == 0 && owner.done[0].calls == 0);  // refused means never called back
  VT_CHECK(owner.start(0, 10).ok());                           // the slot was given back
  owner.at(0);
  owner.at(10);
  VT_CHECK(owner.done[0].calls == 1);
  FramePool::reset_stats();
}

VT_TEST(a_ticket_is_never_zero_and_a_stale_one_cancels_nothing) {
  // Review finding 10: with a ticket of one byte, the 256th operation got the ticket of
  // the first, and a caller that kept the old ticket cancelled a stranger.
  Owner owner;
  const Started first = owner.start(0, 500);
  VT_CHECK(first.ok() && first.ticket != 0);
  owner.ops.cancel(first.ticket);
  VT_CHECK(owner.done[0].calls == 1);
  Ticket last = first.ticket;
  for (int round = 0; round < 70000; round++) {  // past one byte and past two
    const Started started = owner.start(1, 500);
    VT_CHECK(started.ok() && started.ticket != 0 && started.ticket != last && started.ticket != first.ticket);
    last = started.ticket;
    owner.ops.cancel(first.ticket);  // the stale ticket: it names nothing in hand
    VT_CHECK(owner.ops.in_hand() == 1);
    owner.ops.cancel(started.ticket);
    VT_CHECK(owner.ops.idle());
  }
  VT_CHECK(owner.done[1].calls == 70000 && owner.done[0].calls == 1);
  owner.at(0);
}

VT_TEST(the_ticket_count_skips_zero_when_it_wraps) {
  Timers timers;
  Executor exec{timers};
  OpTable ops{exec, static_cast<Ticket>(~0u)};  // the last ticket there is
  OpTable::Slot *last = ops.claim(Completion{});
  OpTable::Slot *next = ops.claim(Completion{});
  VT_CHECK(last != nullptr && next != nullptr);
  const Started a = ops.launch(last, Root());  // no frame: the slot is given back, the ticket is spent
  const Started b = ops.launch(next, Root());
  VT_CHECK(a.status == Status::kNoMemory && b.status == Status::kNoMemory);
  OpTable::Slot *after = ops.claim(Completion{});
  VT_CHECK(after != nullptr && OpTable::ticket_of(after) == 2);  // the last one, then 1 (0 is "none"), then 2
  ops.shutdown();
}

VT_TEST(operations_start_oldest_first_across_the_wrap_of_the_order_count) {
  // The order count is 16 bits. Two requests either side of its wrap must still start
  // oldest first: the comparison is by distance, not by value.
  Owner owner;
  for (int round = 0; round < 65535; round++) {
    const Started started = owner.start(0, 500);
    owner.ops.cancel(started.ticket);
  }
  VT_CHECK(owner.start(1, 500).ok());  // order 65535
  VT_CHECK(owner.start(0, 500).ok());  // order 0, the younger of the two
  owner.at(0);
  VT_CHECK(owner.first_steps == 2 && owner.order[0] == '1' && owner.order[1] == '0');
  owner.ops.shutdown();
}

VT_TEST(shutdown_runs_guards_and_calls_nobody) {
  Owner owner;
  VT_CHECK(owner.start(0, 500).ok());
  VT_CHECK(owner.start(1, 500).ok());
  owner.at(0);  // one waits on the gate, the other was told kBusy and is done
  VT_CHECK(owner.done[1].calls == 1);
  VT_CHECK(owner.start(2, 500).ok());  // accepted, not started yet
  owner.ops.shutdown();
  VT_CHECK(owner.done[0].calls == 0 && owner.done[2].calls == 0);
  VT_CHECK(owner.guards == 0 && owner.ops.idle() && owner.timers.armed_count() == 0);
  VT_CHECK(FramePool::stats().in_use == 0);
}
