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
  if (request.command == Command::kBypassOn || request.command == Command::kBypassOff) {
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
  Entry *slot = nullptr;
  if (verdict == Outcome::kOk) {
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
  if (verdict == Outcome::kOk) {
    ticket = model_.submit(request, CommandDone{&CommandDesk::completed_, this}, &verdict);
    if (ticket != 0) {
      slot->ticket = ticket;
      slot->request = request;
      slot->done = done;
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
    if (entry.ticket != ticket || ticket == 0)
      continue;
    const Entry was = entry;
    entry = Entry{};
    tell_(was.request, outcome);
    if (was.done.fn != nullptr)
      was.done.fn(was.done.ctx, ticket, outcome);
    return;
  }
}

void CommandDesk::tell_(const CommandRequest &request, Outcome outcome) {
  if (listener_ != nullptr)
    listener_->on_command(request, outcome);
}

}  // namespace vcore
