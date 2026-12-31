// The command desk and its gates (safety rule S7; docs/design/safety-gates.md G-H01 to
// G-H06, G-N01 to G-N03, G-N23, G-N24). Each gate test is named as that file names it.
// In an observer build every command is refused: the tests check that instead.

#include "vc_command_desk.h"
#include "vt.h"

namespace {

using vcore::Command;
using vcore::CommandFlags;
using vcore::CommandRequest;
using vcore::LineHold;
using vcore::Origin;
using vcore::Outcome;
using vcore::PanelView;
using vcore::PanelWord;

// A panel model that records what reached it and answers when told.
class StubModel final : public vcore::PanelModel {
 public:
  const PanelView &view() const override { return view_; }
  vcore::ZoneView zone(unsigned) const override { return vcore::ZoneView{}; }
  const vcore::ZoneTableRecord &zone_list() const override { return list_; }
  bool next_event(vcore::PanelEvent &) override { return false; }
  vcore::Ticket submit(const CommandRequest &request, vcore::CommandDone done, Outcome *refused) override {
    if (refuse != Outcome::kOk) {
      *refused = refuse;
      return 0;
    }
    last = request;
    calls++;
    done_ = done;
    return ticket_ = next_++;
  }
  bool request_state(vcore::ms_t) override {
    asked++;
    return can_ask;
  }
  vcore::CaptureQueued capture_queued(vcore::Ticket) const override { return vcore::CaptureQueued::kSent; }
  void answer(Outcome outcome) {
    if (done_.fn != nullptr)
      done_.fn(done_.ctx, ticket_, outcome);
  }

  PanelView view_{};
  vcore::ZoneTableRecord list_{};
  CommandRequest last{};
  unsigned calls = 0;
  unsigned asked = 0;
  bool can_ask = true;
  Outcome refuse = Outcome::kOk;

 private:
  vcore::CommandDone done_{};
  vcore::Ticket ticket_ = 0;
  vcore::Ticket next_ = 1;
};

class Listener final : public vcore::CommandListener {
 public:
  void on_command(const CommandRequest &request, Outcome outcome) override {
    last = request;
    outcome_ = outcome;
    told++;
  }
  CommandRequest last{};
  Outcome outcome_ = Outcome::kInternal;
  unsigned told = 0;
};

PanelView up(PanelWord word) {
  PanelView view;
  view.line_up = true;
  view.word = word;
  view.startup_download_done = true;
  view.panel_allows_bypass = true;
  view.disarmed_idle_fresh = word == PanelWord::kDisarmed;
  return view;
}

CommandFlags none() { return CommandFlags{}; }

Outcome judge(Origin origin, Command command, const CommandFlags &flags, const PanelView &view, uint8_t zone = 0,
              uint8_t frames = 0) {
  return vcore::judge_command(CommandRequest{origin, command, zone, frames}, flags, view);
}

// What a command that passes every gate gives: kOk, or kGateOff in an observer build.
Outcome passes() { return vcore::kObserver ? Outcome::kGateOff : Outcome::kOk; }

}  // namespace

VT_TEST(gate_h01_ha_arm_refused_without_flag) {
  const PanelView view = up(PanelWord::kDisarmed);
  CommandFlags flags = none();
  flags.ha_disarm = true;  // every other flag of Home Assistant, but not arm
  flags.ha_bypass = flags.ha_mute = flags.ha_panic = flags.ha_siren = flags.ha_capture = true;
  for (Command command : {Command::kArmHome, Command::kArmAway, Command::kArmHomeInstant, Command::kArmAwayInstant}) {
    VT_CHECK(judge(Origin::kHaEntity, command, flags, view) == Outcome::kGateOff);
    VT_CHECK(judge(Origin::kHaAction, command, flags, view) == Outcome::kGateOff);
  }
  flags.ha_arm = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kArmAway, flags, view) == passes());
}

VT_TEST(gate_h02_ha_disarm_refused_without_flag) {
  const PanelView view = up(PanelWord::kArmedAway);
  CommandFlags flags = none();
  flags.ha_arm = true;
  VT_CHECK(judge(Origin::kHaEntity, Command::kDisarm, flags, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == Outcome::kGateOff);
  flags.ha_disarm = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == passes());
}

VT_TEST(gate_h03_bypass_needs_flag_and_disarmed) {
  CommandFlags flags = none();
  PanelView view = up(PanelWord::kDisarmed);
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 5) == Outcome::kGateOff);
  flags.ha_bypass = true;
  if (vcore::kObserver) {
    VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 5) == Outcome::kGateOff);
    return;
  }
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 5) == Outcome::kOk);
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 0) == Outcome::kInvalid);
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 65) == Outcome::kInvalid);
  // Armed: not disarmed. Before the start-up download: not ready, whatever the state.
  view = up(PanelWord::kArmedHome);
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOff, flags, view, 5) == Outcome::kNotDisarmed);
  view = up(PanelWord::kDisarmed);
  view.startup_download_done = false;
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 5) == Outcome::kNotReady);
  view = up(PanelWord::kDisarmed);
  view.panel_allows_bypass = false;
  VT_CHECK(judge(Origin::kHaAction, Command::kBypassOn, flags, view, 5) == Outcome::kDenied);
  // The cloud never bypasses through the desk: that is a settings write, judged on its frame.
  flags.cloud_arm = true;
  VT_CHECK(judge(Origin::kCloud, Command::kBypassOn, flags, up(PanelWord::kDisarmed), 5) == Outcome::kGateOff);
}

VT_TEST(gate_h05_command_accepted_whenever_the_line_is_up) {
  CommandFlags flags = none();
  flags.ha_arm = flags.ha_disarm = true;
  PanelView view = up(PanelWord::kArmedAway);
  // Starting, restarting, limited mode: the line is up, so the command goes.
  view.mode = vcore::PanelMode::kStarting;
  view.startup_download_done = false;
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == passes());
  view.mode = vcore::PanelMode::kStandard;
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == passes());
  if (vcore::kObserver)
    return;
  view.line_up = false;
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == Outcome::kNotReady);
  view.line_up = true;
  view.hold = LineHold::kMasterDownload;
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == Outcome::kBusy);
  view.hold = LineHold::kFloodSilence;
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == Outcome::kBusy);
}

VT_TEST(gate_h06_command_refused_while_parked) {
  CommandFlags flags = none();
  flags.ha_arm = flags.ha_disarm = flags.ha_mute = true;
  PanelView view = up(PanelWord::kArmedAway);
  view.hold = LineHold::kParked;
  if (vcore::kObserver) {
    VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == Outcome::kGateOff);
    return;
  }
  VT_CHECK(judge(Origin::kHaAction, Command::kDisarm, flags, view) == Outcome::kBusy);
  VT_CHECK(judge(Origin::kHaEntity, Command::kMute, flags, view) == Outcome::kBusy);
}

VT_TEST(gate_n01_every_command_carries_its_origin) {
  StubModel model;
  model.view_ = up(PanelWord::kDisarmed);
  CommandFlags flags = none();
  flags.ha_arm = flags.cloud_arm = true;
  vcore::CommandDesk desk(model, flags);
  Listener listener;
  desk.set_listener(&listener);
  for (Origin origin : {Origin::kHaEntity, Origin::kHaAction, Origin::kCloud}) {
    Outcome refused = Outcome::kOk;
    const vcore::Ticket ticket = desk.submit(CommandRequest{origin, Command::kArmHome, 0, 0}, vcore::CommandDone{}, &refused);
    if (vcore::kObserver) {
      VT_CHECK(ticket == 0 && refused == Outcome::kGateOff);
      VT_CHECK(listener.last.origin == origin);
      continue;
    }
    VT_CHECK(ticket != 0);
    VT_CHECK(model.last.origin == origin);
    model.answer(Outcome::kOk);
    VT_CHECK(listener.last.origin == origin && listener.outcome_ == Outcome::kOk);
  }
  VT_CHECK(listener.told == 3);
  VT_CHECK(desk.pending() == 0);
}

VT_TEST(gate_n02_flags_do_not_cross_origins) {
  const PanelView view = up(PanelWord::kDisarmed);
  CommandFlags ha = none();
  ha.ha_arm = ha.ha_disarm = ha.ha_mute = true;
  VT_CHECK(judge(Origin::kCloud, Command::kArmAway, ha, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kCloud, Command::kDisarm, ha, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kCloud, Command::kMute, ha, view) == Outcome::kGateOff);
  CommandFlags cloud = none();
  cloud.cloud_arm = cloud.cloud_mute = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kArmAway, cloud, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kHaEntity, Command::kDisarm, cloud, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kHaAction, Command::kMute, cloud, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kCloud, Command::kArmAway, cloud, view) == passes());
  // G-C25: a cloud mute never rides on the cloud's arm flag.
  cloud.cloud_mute = false;
  VT_CHECK(judge(Origin::kCloud, Command::kMute, cloud, view) == Outcome::kGateOff);
}

VT_TEST(gate_n03_siren_panic_mute_refused_without_flags) {
  const PanelView view = up(PanelWord::kTriggered);
  CommandFlags flags = none();
  flags.ha_arm = flags.ha_disarm = flags.ha_bypass = flags.ha_capture = true;
  flags.cloud_arm = flags.cloud_mute = true;  // the cloud's flags open nothing for Home Assistant
  for (Origin origin : {Origin::kHaEntity, Origin::kHaAction}) {
    VT_CHECK(judge(origin, Command::kSiren, flags, view) == Outcome::kGateOff);
    VT_CHECK(judge(origin, Command::kPanic, flags, view) == Outcome::kGateOff);
    VT_CHECK(judge(origin, Command::kMute, flags, view) == Outcome::kGateOff);
  }
  // The cloud may never ask for panic or the siren: they are not in its arm modes.
  VT_CHECK(judge(Origin::kCloud, Command::kPanic, flags, view) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kCloud, Command::kSiren, flags, view) == Outcome::kGateOff);
  flags.ha_siren = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kSiren, flags, view) == passes());
  VT_CHECK(judge(Origin::kHaAction, Command::kPanic, flags, view) == Outcome::kGateOff);
  flags.ha_panic = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kPanic, flags, view) == passes());
  flags.ha_mute = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kMute, flags, view) == passes());
}

VT_TEST(gate_n23_capture_request_needs_its_flag) {
  const PanelView view = up(PanelWord::kArmedAway);
  CommandFlags flags = none();
  flags.ha_arm = flags.ha_disarm = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kCaptureRequest, flags, view, 4, 1) == Outcome::kGateOff);
  flags.ha_capture = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kCaptureRequest, flags, view, 4, 1) == passes());
  if (vcore::kObserver)
    return;
  VT_CHECK(judge(Origin::kHaAction, Command::kCaptureRequest, flags, view, 4, 0) == Outcome::kInvalid);
  VT_CHECK(judge(Origin::kHaAction, Command::kCaptureRequest, flags, view, 4, 11) == Outcome::kInvalid);
  VT_CHECK(judge(Origin::kHaAction, Command::kCaptureRequest, flags, view, 0, 1) == Outcome::kInvalid);
  // The cloud may ask for a capture with every flag off (yaml-schema.md 3.5).
  VT_CHECK(judge(Origin::kCloud, Command::kCaptureRequest, none(), view, 4, 1) == Outcome::kOk);
}

VT_TEST(gate_n24_mode_change_while_armed_needs_both_flags) {
  CommandFlags flags = none();
  flags.ha_arm = true;
  // Armed away; Home Assistant asks for home with only the arm flag: gate_off.
  VT_CHECK(judge(Origin::kHaAction, Command::kArmHome, flags, up(PanelWord::kArmedAway)) == Outcome::kGateOff);
  VT_CHECK(judge(Origin::kHaEntity, Command::kArmHome, flags, up(PanelWord::kArmedAway)) == Outcome::kGateOff);
  // Arming, entry delay, triggered and unknown count as armed. A line that is down too.
  for (PanelWord word : {PanelWord::kArmingAway, PanelWord::kEntryDelay, PanelWord::kTriggered, PanelWord::kUnknown,
                         PanelWord::kUserTest, PanelWord::kInstaller, PanelWord::kArmedHomeBypass}) {
    VT_CHECK(judge(Origin::kHaAction, Command::kArmAway, flags, up(word)) == Outcome::kGateOff);
  }
  PanelView down = up(PanelWord::kDisarmed);
  down.line_up = false;
  VT_CHECK(judge(Origin::kHaAction, Command::kArmAway, flags, down) == Outcome::kGateOff);
  // Disarmed: the arm flag alone is enough. Our own session from disarmed counts as disarmed.
  VT_CHECK(judge(Origin::kHaAction, Command::kArmAway, flags, up(PanelWord::kDisarmed)) == passes());
  PanelView own = up(PanelWord::kInstaller);
  own.own_session = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kArmAway, flags, own) == passes());
  // Both flags: the change of mode passes.
  flags.ha_disarm = true;
  VT_CHECK(judge(Origin::kHaAction, Command::kArmHome, flags, up(PanelWord::kArmedAway)) == passes());
  // The cloud: its arm flag covers both.
  CommandFlags cloud = none();
  cloud.cloud_arm = true;
  VT_CHECK(judge(Origin::kCloud, Command::kArmHome, cloud, up(PanelWord::kArmedAway)) == passes());
}

VT_TEST(gate_n26_apple_home_and_the_page_have_flags_of_their_own) {
  struct Case {
    Command command;
    bool CommandFlags::Direct::*flag;
    PanelWord word;
  };
  static const Case CASES[] = {{Command::kArmHome, &CommandFlags::Direct::arm, PanelWord::kDisarmed},
                               {Command::kArmAway, &CommandFlags::Direct::arm, PanelWord::kDisarmed},
                               {Command::kDisarm, &CommandFlags::Direct::disarm, PanelWord::kArmedAway},
                               {Command::kMute, &CommandFlags::Direct::mute, PanelWord::kTriggered},
                               {Command::kBypassOn, &CommandFlags::Direct::bypass, PanelWord::kDisarmed},
                               {Command::kBypassOff, &CommandFlags::Direct::bypass, PanelWord::kDisarmed},
                               {Command::kCaptureRequest, &CommandFlags::Direct::capture, PanelWord::kArmedAway}};
  for (Origin origin : {Origin::kHome, Origin::kWeb}) {
    CommandFlags::Direct CommandFlags::*own = origin == Origin::kHome ? &CommandFlags::home : &CommandFlags::web;
    CommandFlags::Direct CommandFlags::*other = origin == Origin::kHome ? &CommandFlags::web : &CommandFlags::home;
    // Every flag of everybody else opens nothing.
    CommandFlags others = none();
    others.ha_arm = others.ha_disarm = others.ha_bypass = others.ha_mute = others.ha_capture = true;
    others.ha_panic = others.ha_siren = others.cloud_arm = others.cloud_mute = true;
    others.*other = CommandFlags::Direct{true, true, true, true, true};
    for (const Case &c : CASES) {
      const uint8_t frames = c.command == Command::kCaptureRequest ? 1 : 0;
      const PanelView view = up(c.word);
      VT_CHECK(judge(origin, c.command, others, view, 4, frames) == Outcome::kGateOff);
      CommandFlags flags = none();
      (flags.*own).*c.flag = true;
      VT_CHECK(judge(origin, c.command, flags, view, 4, frames) == passes());
      // And its own open nothing for the others.
      VT_CHECK(judge(Origin::kHaAction, c.command, flags, view, 4, frames) == Outcome::kGateOff);
    }
    // Neither can sound an alarm, with every flag there is.
    others.*own = CommandFlags::Direct{true, true, true, true, true};
    VT_CHECK(judge(origin, Command::kPanic, others, up(PanelWord::kDisarmed)) == Outcome::kGateOff);
    VT_CHECK(judge(origin, Command::kSiren, others, up(PanelWord::kDisarmed)) == Outcome::kGateOff);
    // G-N24 for them: away to home needs both.
    CommandFlags arm = none();
    (arm.*own).arm = true;
    VT_CHECK(judge(origin, Command::kArmHome, arm, up(PanelWord::kArmedAway)) == Outcome::kGateOff);
    (arm.*own).disarm = true;
    VT_CHECK(judge(origin, Command::kArmHome, arm, up(PanelWord::kArmedAway)) == passes());
  }
}

VT_TEST(command_desk_tells_the_listener_once_and_keeps_tickets) {
  StubModel model;
  model.view_ = up(PanelWord::kDisarmed);
  CommandFlags flags = none();
  flags.ha_disarm = true;
  vcore::CommandDesk desk(model, flags);
  Listener listener;
  desk.set_listener(&listener);
  // Refused at once: told once, no ticket, the model saw nothing.
  Outcome refused = Outcome::kOk;
  VT_CHECK(desk.submit(CommandRequest{Origin::kHaAction, Command::kArmAway, 0, 0}, vcore::CommandDone{}, &refused) == 0);
  VT_CHECK(refused == Outcome::kGateOff && listener.told == 1 && model.calls == 0);
  if (vcore::kObserver)
    return;
  // The model refuses: its reason is the answer.
  model.refuse = Outcome::kBusy;
  VT_CHECK(desk.submit(CommandRequest{Origin::kHaAction, Command::kDisarm, 0, 0}, vcore::CommandDone{}, &refused) == 0);
  VT_CHECK(refused == Outcome::kBusy && listener.told == 2 && listener.outcome_ == Outcome::kBusy);
  model.refuse = Outcome::kOk;
  // Eight in hand, the ninth is refused as queue_full.
  for (unsigned n = 0; n < vcore::CommandDesk::kPending; n++)
    VT_CHECK(desk.submit(CommandRequest{Origin::kHaAction, Command::kDisarm, 0, 0}, vcore::CommandDone{}, &refused) != 0);
  VT_CHECK(desk.submit(CommandRequest{Origin::kHaAction, Command::kDisarm, 0, 0}, vcore::CommandDone{}, &refused) == 0);
  VT_CHECK(refused == Outcome::kQueueFull);
  VT_CHECK(desk.pending() == vcore::CommandDesk::kPending);
}

// A panel that reports every quarter of a minute, as the real one does (31 Dec 2026: two
// presses in three were refused as not_disarmed on a disarmed panel). The desk asks for a
// fresh state and judges again; it never acts on the old one.
VT_TEST(gate_h03_bypass_on_an_old_state_asks_the_panel_first) {
  if (vcore::kObserver)
    return;
  struct Answer {
    vcore::Ticket ticket = 0;
    Outcome outcome = Outcome::kInternal;
    unsigned told = 0;
  };
  const auto done = [](void *ctx, vcore::Ticket ticket, Outcome outcome) {
    auto *a = static_cast<Answer *>(ctx);
    *a = Answer{ticket, outcome, a->told + 1};
  };
  CommandFlags flags = none();
  flags.ha_bypass = flags.ha_disarm = true;
  PanelView old = up(PanelWord::kDisarmed);
  old.disarmed_idle_fresh = false;
  old.disarmed_idle_stale = true;
  const CommandRequest on{Origin::kHaAction, Command::kBypassOn, 5, 0};
  const CommandRequest off{Origin::kHaAction, Command::kBypassOff, 5, 0};
  Outcome refused = Outcome::kOk;

  {  // The panel answers disarmed: sent once, then answered with the caller's own ticket.
    StubModel model;
    model.view_ = old;
    vcore::CommandDesk desk(model, flags);
    Listener listener;
    desk.set_listener(&listener);
    Answer answer;
    const vcore::Ticket ticket = desk.submit(on, vcore::CommandDone{done, &answer}, &refused);
    VT_CHECK(ticket != 0 && listener.told == 0);
    desk.tick(1000);
    desk.tick(1500);
    VT_CHECK(model.asked == 2 && model.calls == 0 && desk.pending() == 1);
    // The next one waits behind it, though its own state is fresh.
    model.view_ = up(PanelWord::kDisarmed);
    Answer second;
    const vcore::Ticket next = desk.submit(off, vcore::CommandDone{done, &second}, &refused);
    VT_CHECK(next != 0 && next != ticket && model.calls == 0);
    desk.tick(2000);
    VT_CHECK(model.calls == 1 && model.last.command == Command::kBypassOn && answer.told == 0);
    // One at a time: the panel side is busy until the first is answered.
    model.refuse = Outcome::kBusy;
    desk.tick(2100);
    VT_CHECK(second.told == 0);
    model.refuse = Outcome::kOk;
    model.answer(Outcome::kOk);
    VT_CHECK(answer.told == 1 && answer.ticket == ticket && answer.outcome == Outcome::kOk);
    desk.tick(2200);
    VT_CHECK(model.calls == 2 && model.last.command == Command::kBypassOff);
    model.answer(Outcome::kDenied);
    VT_CHECK(second.told == 1 && second.ticket == next && second.outcome == Outcome::kDenied);
    VT_CHECK(listener.told == 2 && desk.pending() == 0);
  }
  {  // The panel answers armed: refused, and nothing was sent.
    StubModel model;
    model.view_ = old;
    vcore::CommandDesk desk(model, flags);
    Answer answer;
    VT_CHECK(desk.submit(on, vcore::CommandDone{done, &answer}, &refused) != 0);
    desk.tick(1000);
    model.view_ = up(PanelWord::kArmedAway);
    desk.tick(1100);
    VT_CHECK(answer.told == 1 && answer.outcome == Outcome::kNotDisarmed && model.calls == 0 && desk.pending() == 0);
  }
  {  // The panel does not answer: refused at the end of the wait, not before and not later.
    StubModel model;
    model.view_ = old;
    vcore::CommandDesk desk(model, flags);
    Answer answer;
    VT_CHECK(desk.submit(on, vcore::CommandDone{done, &answer}, &refused) != 0);
    desk.tick(1000);
    desk.tick(1000 + vcore::CommandDesk::kStateWaitMs - 1);
    VT_CHECK(answer.told == 0);
    desk.tick(1000 + vcore::CommandDesk::kStateWaitMs);
    VT_CHECK(answer.told == 1 && answer.outcome == Outcome::kNotReady && model.calls == 0 && desk.pending() == 0);
  }
  {  // Only a bypass waits, and only on a state that is old: every other refusal is at once.
    StubModel model;
    model.view_ = up(PanelWord::kArmedAway);
    vcore::CommandDesk desk(model, flags);
    VT_CHECK(desk.submit(on, vcore::CommandDone{}, &refused) == 0 && refused == Outcome::kNotDisarmed);
    model.view_ = old;
    VT_CHECK(desk.submit(CommandRequest{Origin::kHaAction, Command::kDisarm, 0, 0}, vcore::CommandDone{}, &refused) != 0);
    VT_CHECK(model.calls == 1 && model.asked == 0);
    // Without its flag it is refused before anything is asked.
    vcore::CommandDesk shut(model, none());
    VT_CHECK(shut.submit(on, vcore::CommandDone{}, &refused) == 0 && refused == Outcome::kGateOff && model.asked == 0);
  }
}
