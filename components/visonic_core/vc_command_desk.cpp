#include "vc_command_desk.h"

#include "vc_config.h"

namespace vcore {

bool is_arm(Command command) {
  switch (command) {
    case Command::kArmHome:
    case Command::kArmAway:
    case Command::kArmHomeInstant:
    case Command::kArmAwayInstant:
      return true;
    case Command::kDisarm:
    case Command::kMute:
    case Command::kPanic:
    case Command::kSiren:
    case Command::kBypassOn:
    case Command::kBypassOff:
    case Command::kCaptureRequest:
      return false;
  }
  return false;
}

bool counts_as_armed(const PanelView &view) {
  if (!view.line_up)
    return true;
  switch (view.word) {
    case PanelWord::kDisarmed:
      return false;
    case PanelWord::kInstaller:
    case PanelWord::kDownloading:
      // Our own session started only from a positive disarmed (S3). Anybody else's: unknown.
      return !view.own_session;
    case PanelWord::kUnknown:
    case PanelWord::kArmingHome:
    case PanelWord::kArmingAway:
    case PanelWord::kEntryDelay:
    case PanelWord::kEntryDelayInstant:
    case PanelWord::kArmedHome:
    case PanelWord::kArmedAway:
    case PanelWord::kArmedHomeBypass:
    case PanelWord::kArmedAwayBypass:
    case PanelWord::kArmedHomeInstant:
    case PanelWord::kArmedAwayInstant:
    case PanelWord::kUserTest:
    case PanelWord::kTriggered:
      return true;
  }
  return true;
}

// Apple Home and the board's own page. Nullptr: another origin.
static const CommandFlags::Direct *direct(Origin origin, const CommandFlags &flags) {
  switch (origin) {
    case Origin::kHome:
      return &flags.home;
    case Origin::kWeb:
      return &flags.web;
    case Origin::kHaEntity:
    case Origin::kHaAction:
    case Origin::kCloud:
      break;
  }
  return nullptr;
}

static bool direct_allowed(Command command, const CommandFlags::Direct &flags) {
  switch (command) {
    case Command::kArmHome:
    case Command::kArmAway:
    case Command::kArmHomeInstant:
    case Command::kArmAwayInstant:
      return flags.arm;
    case Command::kDisarm:
      return flags.disarm;
    case Command::kMute:
      return flags.mute;
    case Command::kBypassOn:
    case Command::kBypassOff:
      return flags.bypass;
    case Command::kCaptureRequest:
      return flags.capture;
    case Command::kPanic:
    case Command::kSiren:
      return false;
  }
  return false;
}

// The flag of this origin for this command. A command the origin may never send is false.
static bool allowed(Origin origin, Command command, const CommandFlags &flags) {
  if (const CommandFlags::Direct *own = direct(origin, flags); own != nullptr)
    return direct_allowed(command, *own);
  const bool ha = origin == Origin::kHaEntity || origin == Origin::kHaAction;
  switch (command) {
    case Command::kArmHome:
    case Command::kArmAway:
    case Command::kArmHomeInstant:
    case Command::kArmAwayInstant:
      return ha ? flags.ha_arm : flags.cloud_arm;
    case Command::kDisarm:
      return ha ? flags.ha_disarm : flags.cloud_arm;
    case Command::kMute:
      return ha ? flags.ha_mute : flags.cloud_mute;
    case Command::kPanic:
      // The cloud's arm modes are an allowlist without panic or siren (G-C05).
      return ha && flags.ha_panic;
    case Command::kSiren:
      return ha && flags.ha_siren;
    case Command::kBypassOn:
    case Command::kBypassOff:
      // A cloud bypass is a settings write and is judged by the write gate on its frame.
      return ha && flags.ha_bypass;
    case Command::kCaptureRequest:
      // The cloud may ask a camera for a capture with every flag off (yaml-schema.md 3.5).
      return ha ? flags.ha_capture : true;
  }
  return false;
}

// G-N24: a change of mode while armed also needs the disarm flag of the origin. For the
// cloud both are cloud.allow_arm.
static bool mode_change_allowed(Origin origin, const CommandFlags &flags) {
  if (origin == Origin::kCloud)
    return flags.cloud_arm;
  if (const CommandFlags::Direct *own = direct(origin, flags); own != nullptr)
    return own->arm && own->disarm;
  return flags.ha_arm && flags.ha_disarm;
}

static bool is_bypass(Command command) { return command == Command::kBypassOn || command == Command::kBypassOff; }

static bool zone_number(uint8_t zone) { return zone >= 1 && zone <= kZoneSlots; }

Outcome judge_command(const CommandRequest &request, const CommandFlags &flags, const PanelView &view) {
  // An observer has nothing that could send a command.
  if (kObserver)
    return Outcome::kGateOff;
  if (!allowed(request.origin, request.command, flags))
    return Outcome::kGateOff;
  if (is_arm(request.command) && counts_as_armed(view) && !mode_change_allowed(request.origin, flags))
    return Outcome::kGateOff;

  switch (request.command) {
    case Command::kBypassOn:
    case Command::kBypassOff:
      if (!zone_number(request.zone))
        return Outcome::kInvalid;
      break;
    case Command::kCaptureRequest:
      if (!zone_number(request.zone) || request.frames < 1 || request.frames > 10)
        return Outcome::kInvalid;
      break;
    case Command::kArmHome:
    case Command::kArmAway:
    case Command::kArmHomeInstant:
    case Command::kArmAwayInstant:
    case Command::kDisarm:
    case Command::kMute:
    case Command::kPanic:
    case Command::kSiren:
      break;
  }

  // G-H05 and G-H06: the line must be up, and not held. In the master's restart wait the
  // line is shown down but commands are still written (R-47). An arm there still counts as
  // armed for G-N24 above, as the state cannot be vouched for.
  if (!view.line_up && !view.restart_wait)
    return Outcome::kNotReady;
  switch (view.hold) {
    case LineHold::kNone:
      break;
    case LineHold::kMasterDownload:
    case LineHold::kFloodSilence:
    case LineHold::kParked:
      return Outcome::kBusy;
  }

  // G-H03: bypass needs the panel's own bypass setting, which only the start-up download
  // gives, and a positively disarmed panel.
  if (is_bypass(request.command)) {
    if (!view.startup_download_done)
      return Outcome::kNotReady;
    if (!view.disarmed_idle_fresh)
      return Outcome::kNotDisarmed;
    if (!view.panel_allows_bypass)
      return Outcome::kDenied;
  }
  return Outcome::kOk;
}

Ticket CommandDesk::submit(const CommandRequest &request, CommandDone done, Outcome *refused) {
  Outcome verdict = judge_command(request, flags_, model_.view());
  // The panel reports its state only every quarter of a minute or so, and G-H03 wants one no
  // older than kStateFreshMs. An old state that reads disarmed is not a reason to refuse, and
  // not good enough to act on: ask the panel, and judge again when it answers (tick). While
  // one waits, the next bypass waits behind it, so that two never change places.
  const bool wait = is_bypass(request.command) &&
                    ((verdict == Outcome::kNotDisarmed && model_.view().disarmed_idle_stale) ||
                     (verdict == Outcome::kOk && waiting_() != nullptr));
  Entry *slot = nullptr;
  if (verdict == Outcome::kOk || wait) {
    for (Entry &entry : pending_) {
      if (entry.ticket == 0) {
        slot = &entry;
        break;
      }
    }
    if (slot == nullptr)
      verdict = Outcome::kQueueFull;
  }
  Ticket ticket = 0;
  if (wait && slot != nullptr) {
    next_waiting_ = (next_waiting_ + 1) & ~kWaitingMark;
    *slot = Entry{kWaitingMark | next_waiting_, 0, request, done, 0};
    return slot->ticket;
  }
  if (verdict == Outcome::kOk) {
    ticket = model_.submit(request, CommandDone{&CommandDesk::completed_, this}, &verdict);
    if (ticket != 0) {
      *slot = Entry{ticket, ticket, request, done, 0};
      return ticket;
    }
    if (verdict == Outcome::kOk)
      verdict = Outcome::kInternal;  // a model that refused without a reason
  }
  if (refused != nullptr)
    *refused = verdict;
  tell_(request, verdict);
  return 0;
}

// The command that has waited longest, or none.
CommandDesk::Entry *CommandDesk::waiting_() {
  Entry *first = nullptr;
  for (Entry &entry : pending_) {
    if (entry.ticket != 0 && entry.model == 0 && (first == nullptr || entry.ticket < first->ticket))
      first = &entry;
  }
  return first;
}

void CommandDesk::tick(ms_t now) {
  for (Entry &entry : pending_) {
    if (entry.ticket != 0 && entry.model == 0 && entry.until == 0)
      entry.until = now + kStateWaitMs;
  }
  Entry *entry = waiting_();
  if (entry == nullptr)
    return;
  // Every gate again: a flag cannot have changed, the panel can.
  Outcome verdict = judge_command(entry->request, flags_, model_.view());
  if (verdict == Outcome::kNotDisarmed && model_.view().disarmed_idle_stale) {
    if (now < entry->until && model_.request_state(now))
      return;
    verdict = Outcome::kNotReady;  // no fresh state came: refuse (G-N05)
  } else if (verdict == Outcome::kOk) {
    const Ticket ticket = model_.submit(entry->request, CommandDone{&CommandDesk::completed_, this}, &verdict);
    if (ticket != 0) {
      entry->model = ticket;
      return;
    }
    if (verdict == Outcome::kBusy && now < entry->until)
      return;  // the command before it is not answered yet
    if (verdict == Outcome::kOk)
      verdict = Outcome::kInternal;
  }
  end_(*entry, verdict);
}

size_t CommandDesk::pending() const {
  size_t count = 0;
  for (const Entry &entry : pending_)
    count += entry.ticket != 0 ? 1U : 0U;
  return count;
}

void CommandDesk::completed_(void *ctx, Ticket ticket, Outcome outcome) {
  static_cast<CommandDesk *>(ctx)->finish_(ticket, outcome);
}

void CommandDesk::finish_(Ticket ticket, Outcome outcome) {
  for (Entry &entry : pending_) {
    if (entry.model != ticket || ticket == 0)
      continue;
    end_(entry, outcome);
    return;
  }
}

void CommandDesk::end_(Entry &entry, Outcome outcome) {
  const Entry was = entry;
  entry = Entry{};
  tell_(was.request, outcome);
  if (was.done.fn != nullptr)
    was.done.fn(was.done.ctx, was.ticket, outcome);
}

void CommandDesk::tell_(const CommandRequest &request, Outcome outcome) {
  if (listener_ != nullptr)
    listener_->on_command(request, outcome);
}

}  // namespace vcore
