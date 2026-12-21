// Timers: order, re-arming, disarming, the per-call limit, and time that never runs back.
#include "vc_timers.h"
#include "vt.h"

using namespace vcore;

namespace {

struct Trace {
  char text[32];
  size_t used = 0;
  void add(char c) {
    if (used + 1 < sizeof(text))
      text[used++] = c;
    text[used] = '\0';
  }
  bool is(const char *expected) const {
    size_t i = 0;
    while (expected[i] != '\0' && i < used && expected[i] == text[i])
      i++;
    return expected[i] == '\0' && i == used;
  }
};

struct Mark {
  Trace *trace;
  char letter;
};

void fire(void *ctx) {
  auto *mark = static_cast<Mark *>(ctx);
  mark->trace->add(mark->letter);
}

}  // namespace

VT_TEST(timers_run_in_deadline_then_arming_order) {
  Timers timers;
  Trace trace;
  Timer a, b, c, d;
  Mark ma{&trace, 'a'}, mb{&trace, 'b'}, mc{&trace, 'c'}, md{&trace, 'd'};
  timers.advance(100);
  timers.arm_at(a, 130, &fire, &ma);
  timers.arm_at(b, 120, &fire, &mb);
  timers.arm_at(c, 130, &fire, &mc);  // same deadline as a, armed later
  timers.arm_in(d, 10, &fire, &md);   // 110
  VT_CHECK(timers.armed_count() == 4 && a.armed() && a.deadline() == 130);
  ms_t next = 0;
  VT_CHECK(timers.next_deadline(&next) && next == 110 && !timers.any_due());
  VT_CHECK(timers.run_due(99) == 0);
  timers.advance(125);
  VT_CHECK(timers.any_due() && timers.run_due(99) == 2 && trace.is("db"));
  timers.advance(130);
  VT_CHECK(timers.run_due(99) == 2 && trace.is("dbac"));
  VT_CHECK(timers.armed_count() == 0 && !a.armed() && !timers.next_deadline(&next));
}

VT_TEST(timer_time_never_runs_backwards) {
  Timers timers;
  timers.advance(500);
  timers.advance(400);
  VT_CHECK(timers.now() == 500);
  timers.advance(0xFFFFFFFFFull);  // well past 32 bits
  VT_CHECK(timers.now() == 0xFFFFFFFFFull);
  Trace trace;
  Timer t;
  Mark m{&trace, 't'};
  timers.arm_in(t, 4000000000u, &fire, &m);  // a delay near the top of 32 bits does not wrap
  VT_CHECK(t.deadline() == 0xFFFFFFFFFull + 4000000000ull);
}

VT_TEST(timer_rearm_and_disarm) {
  Timers timers;
  Trace trace;
  Timer a, b;
  Mark ma{&trace, 'a'}, mb{&trace, 'b'};
  timers.arm_at(a, 10, &fire, &ma);
  timers.arm_at(b, 20, &fire, &mb);
  timers.arm_at(a, 30, &fire, &ma);  // re-arm moves it: still one entry
  VT_CHECK(timers.armed_count() == 2);
  timers.disarm(b);
  timers.disarm(b);  // twice is harmless
  VT_CHECK(timers.armed_count() == 1 && !b.armed());
  timers.advance(25);
  VT_CHECK(timers.run_due(99) == 0);
  timers.advance(30);
  VT_CHECK(timers.run_due(99) == 1 && trace.is("a"));
  Timers other;
  other.disarm(a);  // a timer that belongs to nobody is left alone
  VT_CHECK(other.armed_count() == 0 && !a.armed());
  // And so is one that is armed in ANOTHER list: it stays armed there and still fires.
  timers.arm_at(b, 40, &fire, &mb);
  other.disarm(b);
  VT_CHECK(b.armed() && b.deadline() == 40 && timers.armed_count() == 1 && other.armed_count() == 0);
  timers.advance(40);
  VT_CHECK(timers.run_due(99) == 1 && trace.is("ab") && !b.armed());
}

VT_TEST(timer_destroyed_while_armed_leaves_the_list) {
  Timers timers;
  Trace trace;
  Mark m{&trace, 'x'};
  Timer keep;
  Mark mk{&trace, 'k'};
  timers.arm_at(keep, 5, &fire, &mk);
  {
    Timer gone;
    timers.arm_at(gone, 1, &fire, &m);
    VT_CHECK(timers.armed_count() == 2);
  }
  VT_CHECK(timers.armed_count() == 1);
  timers.advance(10);
  VT_CHECK(timers.run_due(99) == 1 && trace.is("k"));  // the destroyed one never fires
}

namespace {

constexpr int kChatterEnd = 500;

struct Chatty {
  Timers *timers;
  Timer self;
  Timer *victim;
  int runs = 0;
};

// A callback that arms itself again for "now" and disarms another timer.
void chatter(void *ctx) {
  auto *chatty = static_cast<Chatty *>(ctx);
  chatty->runs++;
  if (chatty->victim != nullptr)
    chatty->timers->disarm(*chatty->victim);
  // It gives up after kChatterEnd runs, so that a run_due with no limit still returns
  // and the checks below, not a timeout or a sanitizer, are what report it.
  if (chatty->runs < kChatterEnd)
    chatty->timers->arm_at(chatty->self, chatty->timers->now(), &chatter, chatty);
}

}  // namespace

VT_TEST(timer_callback_may_rearm_and_the_limit_bounds_one_call) {
  Timers timers;
  Trace trace;
  Timer victim;
  Mark mv{&trace, 'v'};
  Chatty chatty{&timers, {}, &victim};
  timers.advance(50);
  timers.arm_at(chatty.self, 50, &chatter, &chatty);
  timers.arm_at(victim, 50, &fire, &mv);
  // The callback re-arms itself as already due. Without a limit this would never return.
  VT_CHECK(timers.run_due(5) == 5 && chatty.runs == 5);
  VT_CHECK(trace.is("") && !victim.armed());  // the victim was disarmed before its turn
  VT_CHECK(timers.any_due());                 // work is left for the next call
  VT_CHECK(timers.run_due(3) == 3 && chatty.runs == 8);
  timers.disarm(chatty.self);
  VT_CHECK(timers.run_due(3) == 0 && timers.armed_count() == 0);
}
