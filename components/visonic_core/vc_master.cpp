// The PowerLink master (vc_master.h). Derived from pyvisonic 4.1.6; the file:line
// citations are to third_party/pyvisonic-4.1.6/src/pyvisonic/. Where the firmware does not
// copy upstream, the comment names the design row that says why.
#include "vc_master.h"

#include <cstring>

#include "vc_panel_frame.h"
#include "vc_records.h"

namespace vcore {

namespace {

// The four poll sets (py_visonic_sequencer.py:295-300), in tag order (parity.md D1).
constexpr uint8_t kPollSet0[] = {0x1D, 0x1F, 0x21, 0x24, 0x2D, 0x37};
constexpr uint8_t kPollSet1[] = {0x08, 0x09, 0x0B, 0x0E, 0x24, 0x38};
constexpr uint8_t kPollSet2[] = {0x0A, 0x18, 0x20, 0x24, 0x37, 0x3D};
constexpr uint8_t kPollSet3[] = {0x24, 0x27, 0x28, 0x38, 0x53};

struct TagSet {
  const uint8_t *tags;
  size_t count;
};
constexpr TagSet kPollSets[4] = {{kPollSet0, sizeof(kPollSet0)}, {kPollSet1, sizeof(kPollSet1)}, {kPollSet2, sizeof(kPollSet2)},
                                 {kPollSet3, sizeof(kPollSet3)}};

// pyvisonic's update_time_check_power_master: which set falls due on this counter, or -1.
int poll_set_due(unsigned counter, unsigned interval) {
  for (unsigned u = 0; u < 4; u++) {
    const unsigned offset = (u * interval) / 4;
    if ((counter + offset) % interval == 0)
      return static_cast<int>(u);
  }
  return -1;
}

bool tag_has(const uint8_t *set, uint8_t tag) { return (set[tag / 8] & (1u << (tag % 8))) != 0; }
void tag_add(uint8_t *set, uint8_t tag) { set[tag / 8] = static_cast<uint8_t>(set[tag / 8] | (1u << (tag % 8))); }
void tag_del(uint8_t *set, uint8_t tag) { set[tag / 8] = static_cast<uint8_t>(set[tag / 8] & ~(1u << (tag % 8))); }
bool tags_any(const uint8_t *set) {
  for (size_t i = 0; i < 32; i++)
    if (set[i] != 0)
      return true;
  return false;
}

// pyvisonic's alternate checksum for AB frames on this panel type (py_checksum.py:68-84).
uint8_t checksum_alt(ByteView body) {
  unsigned sum = 0;
  for (size_t i = 0; i < body.size; i++)
    sum += body[i];
  unsigned c = 256u - (sum % 255u);
  if (c == 256u)
    c = 1;
  return static_cast<uint8_t>(c);
}

// Matchers for the replies a request waits for (py_types_sending.py replytype).
bool match_a5(const void *, ByteView frame) { return frame.size > 1 && frame[1] == 0xA5; }
bool match_ad(const void *, ByteView frame) { return frame.size > 1 && frame[1] == 0xAD; }
bool match_3f(const void *, ByteView frame) { return frame.size > 1 && frame[1] == 0x3F; }
bool match_3c(const void *, ByteView frame) { return frame.size > 1 && frame[1] == 0x3C; }

bool is_running(MasterMode mode) { return mode == MasterMode::kStandard || mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink; }

// PM_SIREN_MODE's siren code for panic (py_enum.py EventType.PANIC_PANEL).
constexpr uint8_t kSirenModePanic = 0x0C;

// Days since 1970-01-01 of a civil date, and back (Howard Hinnant's algorithms).
int64_t days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2 ? 1 : 0;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? static_cast<unsigned>(-3) : 9u)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civil_from_days(int64_t z, int *y, int *m, int *d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t yy = static_cast<int64_t>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned dd = doy - (153 * mp + 2) / 5 + 1;
  const unsigned mm = mp < 10 ? mp + 3 : mp - 9;
  *y = static_cast<int>(yy + (mm <= 2 ? 1 : 0));
  *m = static_cast<int>(mm);
  *d = static_cast<int>(dd);
}

}  // namespace

// ---------------------------------------------------------------------------- names

const char *master_result_name(MasterResult result) {
  switch (result) {
    case MasterResult::kSuccess:
      return "SUCCESS";
    case MasterResult::kDownloadInProgress:
      return "FAIL_DOWNLOAD_IN_PROGRESS";
    case MasterResult::kInvalidState:
      return "FAIL_INVALID_STATE";
    case MasterResult::kEntityIncorrect:
      return "FAIL_ENTITY_INCORRECT";
    case MasterResult::kPanelConfigPrevented:
      return "FAIL_PANEL_CONFIG_PREVENTED";
    case MasterResult::kRecoveryInProgress:
      return "FAIL_RECOVERY_IN_PROGRESS";
    case MasterResult::kNoConnection:
      return "FAIL_PANEL_NO_CONNECTION";
    case MasterResult::kBusy:
      return "FAIL_BUSY";
    case MasterResult::kNoCode:
      return "FAIL_NO_CODE";
    case MasterResult::kParked:
      return "FAIL_PARKED";
  }
  return "?";
}

Outcome master_result_outcome(MasterResult result) {
  switch (result) {
    case MasterResult::kSuccess:
      return Outcome::kOk;
    case MasterResult::kDownloadInProgress:
    case MasterResult::kRecoveryInProgress:
    case MasterResult::kBusy:
      return Outcome::kBusy;
    case MasterResult::kInvalidState:
    case MasterResult::kNoConnection:
    case MasterResult::kParked:
      return Outcome::kNotReady;
    case MasterResult::kEntityIncorrect:
    case MasterResult::kPanelConfigPrevented:
    case MasterResult::kNoCode:
      return Outcome::kInvalid;
  }
  return Outcome::kInternal;
}

const char *master_step_name(MasterStep step) {
  switch (step) {
    case MasterStep::kIdle:
      return "idle";
    case MasterStep::kProbe:
      return "probe";
    case MasterStep::kLookForBridge:
      return "look_for_bridge";
    case MasterStep::kReset:
      return "reset";
    case MasterStep::kInitialise:
      return "initialise";
    case MasterStep::kWaitDetails:
      return "wait_details";
    case MasterStep::kGettingB0:
      return "getting_b0";
    case MasterStep::kEpromInit:
      return "eprom_init";
    case MasterStep::kEpromTrigger:
      return "eprom_trigger";
    case MasterStep::kEpromStarted:
      return "eprom_started";
    case MasterStep::kEpromDoing:
      return "eprom_doing";
    case MasterStep::kEpromComplete:
      return "eprom_complete";
    case MasterStep::kCreateSensors:
      return "create_sensors";
    case MasterStep::kExitDownload:
      return "exit_download";
    case MasterStep::kEnrolling:
      return "enrolling";
    case MasterStep::kWaitEnrol:
      return "wait_enrol";
    case MasterStep::kAimStandard:
      return "aim_standard";
    case MasterStep::kDoingStandard:
      return "standard";
    case MasterStep::kDoingStandardPlus:
      return "standard_plus";
    case MasterStep::kDoingPowerlink:
      return "powerlink";
    case MasterStep::kRestartWait:
      return "restart_wait";
    case MasterStep::kFloodSilent:
      return "flood_silent";
    case MasterStep::kStopped:
      return "stopped";
  }
  return "?";
}

// ---------------------------------------------------------------------------- life

void PanelMaster::go(MasterStep step) {
  step_ = step;
}

void PanelMaster::start(ms_t now, uint32_t stored_baud) {
  now_ = now;
  // B1: the store. Baud: a blank or corrupt record means 9600 first (G-N17, row R22).
  if (stored_baud == 0) {
    const Loaded<BaudRecord> b = load<BaudRecord>(store_);
    store_reset_ = b.state == Status::kCorrupt || b.state == Status::kOldVersion;
    stored_baud = b.value.known() ? b.value.first() : BaudRecord::kLow;
  }
  stored_baud_ = stored_baud;
  line_.load_budget();
  line_.set_flood_start_on_master_tick(true);  // fixm (MO-20)
  running_ = true;
  started_ = true;
  parked_ = false;
  ever_downloaded_ = false;
  type_ = cfg_.panel_type;
  type_refused_ = false;
  if (caps().powermaster)
    dec_.set_zone_capacity(caps().zones);  // until a 3C says otherwise (limited mode may never see one)
  faulted_ = false;
  failed_once_ = false;
  limited_decided_ = false;
  limited_ = LimitedReason::kNone;
  start_logins_ = start_denials_ = 0;
  enrol_attempts_ = 0;
  baud_change_tried_ = false;
  code_mismatch_ = false;
  code_doubt_ = CodeDoubt::kNone;
  dec_.set_reassemble_every_capture(true);  // G0 section 2, ruling 1
  restart_now(now);
}

// A new start of the master: pyvisonic's new protocol object, beginning with the probe.
void PanelMaster::restart_now(ms_t now) {
  // pyvisonic's new protocol object forgets everything. A restart inside one firmware run
  // keeps the memory image it read, for a warm restart when S3 forbids the download.
  dec_.reset_connection(now, ever_downloaded_);
  st_.set_up(true);
  set_mode(MasterMode::kPaused);
  line_.set_restart_wait(false, now);
  line_.set_line_up(false);
  line_.set_master_starting(true);
  line_.set_panel_type_known(false);
  for (Pending &p : pend_)
    p = Pending();
  cmd_in_hand_ = false;
  pm_download_mode_ = pm_download_complete_ = pm_download_in_progress_ = false;
  dec_.set_download_mode(false);
  force_standard_ = stop_trying_download_ = false;
  allow_ack_restore_ = received_plink_ack_ = panel_wants_enrol_ = false;
  init_supported_ = false;
  startup_sent_ = false;
  details_sent_ = false;
  keep_alive_ = powerlink_ = watchdog_ = 0;
  writes_seen_ = line_.stats().written;
  b0_flushed_ = false;
  std::memset(wanted_, 0, sizeof(wanted_));
  std::memset(waiting_, 0, sizeof(waiting_));
  std::memset(pending_at_, 0, sizeof(pending_at_));
  state_deferred_ = state_decoded_ = false;
  clear_errors();
  last_type_ = 0;
  withdraw_ask(now);
  mode_held_ = false;
  ask_for_time_ = false;
  stay_logins_ = 0;
  exit_repeats_ = 0;
  blocks_kept_ = false;
  login_after_reset_ = false;
  release_on_exit_ = false;
  login_ask_due_ = false;
  time_known_ = false;
  boot_known_ = false;
  boot_polls_ = 0;
  any_packet_ = false;
  no_packet_passes_ = 0;
  delay_loops_ = 0;
  counter_ = 0;
  init_slept_ = false;
  panel_state_trigger_ = 5;
  {
    // fixm (review 2 F3): the day's back-off after a clock write that did not hold
    // survives a restart of the master.
    const TimeWrite kept = time_;
    time_ = TimeWrite();
    time_.hold_until = kept.hold_until;
    time_.failed = kept.failed;
  }
  // B2 and B3: open the UART at the stored rate and probe.
  probe_tries_ = 0;
  probe_written_ = false;
  baud_changing_ = false;
  baud_save_due_ = false;
  go(MasterStep::kProbe);
  prev_step_ = MasterStep::kIdle;
  rerate(stored_baud_, now);
  probe_send(now);
  pass_due_ = false;
}

void PanelMaster::stop(ms_t now) {
  now_ = now;
  if (!running_)
    return;
  running_ = false;
  held_ack_ = HeldAck();
  // fixm (MO-49): "nothing is sent" holds for the EXIT too. Released with no EXIT owed: the
  // scheduler would otherwise write one after the stop, where a power cut writes nothing.
  // The next start's reset sequence (B5) ends the panel's session.
  if (mode_held_)
    line_.release_master_download(now, true, LineRelease::kMasterStopped);
  withdraw_ask(now);
  mode_held_ = false;
  ask_for_time_ = false;
  for (Pending &p : pend_) {
    if (p.used)
      line_.cancel(p.ticket, now);
    p = Pending();
  }
  st_.set_up(false);
  set_mode(MasterMode::kStopped);
  go(MasterStep::kStopped);
  pass_due_ = false;
}

// Park (boot-recovery.md section 7): P1 to P4 here. P5 to P7 belong to the cloud role, the
// arena owner and the store, which the Core runs after this.
void PanelMaster::park(ms_t now) {
  now_ = now;
  if (parked_)
    return;
  parked_ = true;
  held_ack_ = HeldAck();
  // P2 and P3: the scheduler releases the mode through its reserved EXIT and cancels every
  // owner's queue. Acknowledgements are still written for the park wait.
  withdraw_ask(now);
  line_.park(now);
  mode_held_ = false;
  ask_for_time_ = false;
  for (Pending &p : pend_)
    p = Pending();
  cmd_in_hand_ = false;
  pass_due_ = false;
}

void PanelMaster::set_mode(MasterMode mode) {
  if (st_.mode() != mode)
    st_.set_mode(mode);
  line_.set_master_starting(mode == MasterMode::kStarting || mode == MasterMode::kPaused);
}

void PanelMaster::push(DecodeEventKind kind, ms_t now) {
  DecodeEvent ev;
  ev.kind = kind;
  ev.at = now;
  st_.push(ev);
}

void PanelMaster::rerate(uint32_t baud, ms_t now) {
  baud_ = baud;
  line_.rerate(baud, now);
}

void PanelMaster::save_baud(uint32_t baud, ms_t now, bool to_store) {
  if (to_store)
    (void) save(store_, BaudRecord::of(baud));
  DecodeEvent ev;
  ev.kind = DecodeEventKind::kBaudSaved;
  ev.baud = baud;
  ev.at = now;
  st_.push(ev);
  stored_baud_ = baud;
}

// ---------------------------------------------------------------------------- the probe (B3)

void PanelMaster::probe_send(ms_t now) {
  // STATUS_SEN at the rate in hand (client_connection_test.py:56-58).
  static const uint8_t kStatusSen[] = {0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  Pending info;
  info.want = Want::kA5;
  (void) send(kStatusSen, sizeof(kStatusSen), Prio::kUrgent, LineKind::kMProbe, Want::kA5, now, false, &info);
  probe_at_ = now;
  probe_written_ = true;
  probe_tries_++;
  stats_.probes++;
}

void PanelMaster::run_probe(ms_t now) {
  if (now - probe_at_ < kBaudProbeWaitMs)
    return;
  // No valid frame inside 5 s: the next rate (stored, other, stored, other).
  if (probe_tries_ >= kBaudProbeRates) {
    // Row R9: the panel is silent. Wait the restart delay and probe again, for ever.
    // The master stays up and in PAUSED, as pyvisonic's client does between its tries.
    line_.set_line_up(false);
    wait_mode_ = MasterMode::kPaused;  // no running mode to read the state in: S3's read only
    go(MasterStep::kRestartWait);
    restart_at_ = now + kMasterRestartDelayMs;
    return;
  }
  const uint32_t other = baud_ == BaudRecord::kHigh ? BaudRecord::kLow : BaudRecord::kHigh;
  line_.set_line_up(false);
  for (Pending &p : pend_) {
    if (p.used)
      line_.cancel(p.ticket, now);
    p = Pending();
  }
  rerate(other, now);
  probe_send(now);
}

// The boot's own read of the panel state, from frames the decoder does not take while the
// master is not in a running mode (B4). It decides S3 and nothing else.
void PanelMaster::boot_read(ByteView frame, ms_t now) {
  if (frame.size < 6)
    return;
  int status = -1;
  bool alarm = false;
  if (frame[1] == 0xA5 && frame.size >= 15 && frame[3] == 0x04) {
    status = frame[4] & 0x1F;
    alarm = (frame[5] & 0x80) != 0;
  } else if (frame[1] == 0xB0 && frame.size >= 32 && frame[3] == 0x24 && frame[5] == 0xFF && frame[8] == 0x15 && frame[25] == 1) {
    // B0 03 24 with one partition: 0D B0 03 24 len FF 08 FF 15, eight panel bytes, six date
    // bytes, two more, the count, then the partition (py_visonic_message_b0_chunk.py:327-364).
    const size_t part = 26;
    if ((frame[part + 1] & 0x80) != 0)
      status = (frame[part] & 0x0F) | ((frame[part + 2] << 4) & 0x10);
  }
  if (status < 0)
    return;
  boot_known_ = true;
  boot_status_ = PanelState::status_of_raw(static_cast<uint8_t>(status));
  boot_alarm_ = alarm;
  boot_at_ = now;
  st_.note_safety_read(boot_status_, alarm, now);
}

// ---------------------------------------------------------------------------- scheduler notes

PanelMaster::Pending *PanelMaster::pending(uint16_t ticket) {
  for (Pending &p : pend_)
    if (p.used && p.ticket == ticket)
      return &p;
  return nullptr;
}

void PanelMaster::forget(uint16_t ticket) {
  Pending *p = pending(ticket);
  if (p != nullptr) {
    if (p->command)
      cmd_in_hand_ = false;
    *p = Pending();
  }
}

void PanelMaster::on_line(const LineNote &note) {
  if (!running_)
    return;
  switch (note.kind) {
    case LineNoteKind::kWritten: {
      Pending *p = pending(note.ticket);
      if (p == nullptr)
        return;
      if (p->type != 0x02)
        last_type_ = p->type;
      if (p->type == 0x0F && (time_exit_pending_ || release_on_exit_) && mode_held_) {
        if (time_exit_pending_)
          time_.verify = true;  // fixm (review 2 F3): the next reading must agree
        time_exit_pending_ = false;
        release_on_exit_ = false;
        mode_held_ = false;
        line_.release_master_download(now_, true);
      }
      if (p->type == 0x0F && !mode_held_)
        line_.stamp_session_end(now_);  // every EXIT the firmware writes (line-scheduler.md 7.1)
      if (login_after_reset_ && (p->type == 0x0F || p->type == 0x0B || (p->type == 0xAB && p->sub == 0x0A))) {
        bool reset_left = false;
        for (const Pending &q : pend_)
          reset_left = reset_left || (q.used && !q.written && &q != p && (q.type == 0x0F || q.type == 0x0B || (q.type == 0xAB && q.sub == 0x0A)));
        if (!reset_left) {
          // The S3 decision falls where pyvisonic writes its login: when the silence after
          // the last reset frame is over (B5 then B7).
          login_after_reset_ = false;
          login_ask_due_ = true;
          login_ask_at_ = now_ + (p->type == 0xAB ? kPostSendInitMs : kPostSendExitMs);
        }
      }
      if (p->login) {
        stats_.logins++;
        if (p->sub == 1) {  // PANEL_DETAILS
          details_sent_ = true;
          details_sent_at_ = now_;
        }
      }
      if (p->download) {
        // DOWNLOAD_DL sets the download flag when written (py_visonic_despatcher.py:270-273).
        pm_download_mode_ = true;
        dec_.set_download_mode(true);
      }
      if (p->b0_tags) {
        for (size_t i = 0; i < p->tag_count; i++) {
          pending_at_[p->tags[i]] = now_ == 0 ? 1 : now_;
          tag_add(waiting_, p->tags[i]);
        }
      }
      if (p->image_zone != 0)
        dec_.capture_requested(p->image_zone, now_);
      if (p->type == 0xB0 && p->sub == 0x41) {
        baud_changing_ = true;
        baud_check_at_ = now_ + kBaudRerateMs;
      }
      if (p->command)
        stats_.commands++;
      p->written = true;
      if (p->want == Want::kNone && !(cmd_waiting_ && note.ticket == cmd_ticket_))
        forget(note.ticket);
      return;
    }
    case LineNoteKind::kPanelAck: {
      if (cmd_waiting_ && note.ticket == cmd_ticket_)
        finish_command(Outcome::kOk);
      Pending *p = pending(note.ticket);
      if (p != nullptr && p->want == Want::kAck)
        forget(note.ticket);
      return;
    }
    case LineNoteKind::kReply: {
      // A frame taken for the mode holder (step 4a) reaches no one else: decode it here.
      if (mode_held_ && note.frame.size > 1 && note.ticket == mode_ticket_) {
        on_panel_frame(note.frame, now_, false);
        return;
      }
      if (note.status == Status::kRefused) {
        denied_after_preempt_ = note.after_preempt;
        if (cmd_waiting_ && note.ticket == cmd_ticket_)
          finish_command(Outcome::kDenied);
        if (note.after_preempt) {
          forget(note.ticket);
          return;
        }
      }
      forget(note.ticket);
      return;
    }
    case LineNoteKind::kDone: {
      if (cmd_waiting_ && note.ticket == cmd_ticket_)
        finish_command(note.status == Status::kOk ? Outcome::kOk : note.status == Status::kTimeout ? Outcome::kTimeout
                       : note.status == Status::kRefused                                         ? Outcome::kDenied
                                                                                                  : Outcome::kBusy);
      Pending *p = pending(note.ticket);
      if (p == nullptr)
        return;
      const Want want = p->want;
      forget(note.ticket);
      // The reply timeout (py_visonic_despatcher.py:342-354): waiting only for an ACK is
      // forgotten; waiting for anything else clears the line and asks for the state again.
      if (note.status == Status::kTimeout && want != Want::kAck && want != Want::kNone && step_ != MasterStep::kProbe) {
        clear_queue(true, now_);
        send_restore_status(now_);
      }
      return;
    }
    case LineNoteKind::kGranted:
      if (note.ticket == mode_ticket_)
        on_granted(now_);
      return;
    case LineNoteKind::kGrantFailed:
      if (note.ticket == mode_ticket_)
        on_grant_failed(note.status, now_);
      return;
    case LineNoteKind::kReleased:
      if (note.ticket == mode_ticket_ && mode_held_) {
        // The scheduler's watchdog (kMasterDownloadMaxHoldMs) or park took the mode back.
        mode_held_ = false;
        if (!parked_)
          end_try(false, now_);
      }
      return;
    case LineNoteKind::kSettlePoll:
      // The scheduler wants a fresh state: after a session, or for a grant (T-N05). In the
      // boot, only when the build lets the master ask for one (boot_state_reads).
      if (step_ == MasterStep::kProbe || parked_)
        return;
      if (!is_running(st_.mode()) && !cfg_.boot_state_reads)
        return;
      if (line_.image_stream(now_))
        send_status(Prio::kUrgent, now_);  // no B0 request while F4 frames arrive (B4)
      else
        fetch_panel_status(Prio::kUrgent, now_);
      return;
    case LineNoteKind::kRefill:
      return;
    case LineNoteKind::kFrame:
      on_panel_frame(note.frame, now_, note.status == Status::kMalformed);
      return;
    case LineNoteKind::kFloodEnd:
      // Flood silence is over (line-scheduler.md 7.2). Settled: restart at once. Not
      // settled: the restart wait first. The restart is warm when S3 forbids the download.
      if (note.status == Status::kOk) {
        stats_.restarts++;
        restart_now(now_);
      } else {
        report_problem(LinkProblem::kNoPowerlinkForPeriod, now_);
      }
      return;
  }
}

// ---------------------------------------------------------------------------- panel frames

void PanelMaster::on_panel_frame(ByteView frame, ms_t now, bool damaged) {
  if (frame.size < 2)
    return;
  last_rx_ = now;
  if (damaged) {
    dec_.on_damaged(frame, now);
    if (dec_.flags().crc_problem) {
      dec_.clear_flags();
      report_problem(LinkProblem::kCrcError, now);
    }
    return;
  }
  any_packet_ = true;
  // Every valid frame counts for the quiet-panel detector, the probe's answer too: after a
  // restart the decoder sees no frame until the start is under way, and `Panel link`
  // dropped for those 250 ms while frames were arriving.
  st_.note_frame(now);
  if (baud_save_due_ && baud_ == BaudRecord::kHigh) {
    baud_save_due_ = false;  // fixm (review 2 F7): the first valid frame at the new rate
    (void) save(store_, BaudRecord::of(BaudRecord::kHigh));
  }
  const uint8_t type = frame[1];
  if (step_ == MasterStep::kProbe) {
    // The probe ends at the first status or B0 frame (client_connection_test.py:62-71).
    if (type == 0xA5 || type == 0xB0) {
      boot_read(frame, now);
      if (baud_ != stored_baud_)
        save_baud(baud_, now);
      line_.set_line_up(true);
      for (Pending &p : pend_) {
        if (p.used)
          line_.cancel(p.ticket, now);
        p = Pending();
      }
      set_mode(MasterMode::kStarting);
      go(MasterStep::kLookForBridge);
      prev_step_ = MasterStep::kIdle;
      pass_due_ = true;
      pass_at_ = now;
    }
    return;
  }
  if (step_ == MasterStep::kRestartWait) {
    // Upstream's port is closed for the wait. The firmware keeps that silence, and nothing
    // here may write: no reply, no request, no counter of the sequencer. But it still reads
    // the panel's state, so Home Assistant keeps a true alarm state for the 90 s
    // (boot-recovery.md rows R8 and R20): the boot's own read for S3, and A5 and B0 decoded
    // as in the mode the wait began from. A wait that began outside a running mode (row R9,
    // or a problem during the start) reads nothing but the time of the frame.
    if (is_running(wait_mode_))
      boot_read(frame, now);
    dec_.on_wait_frame(frame, now, wait_mode_);
    return;
  }
  // The boot read goes on while no running mode decodes the state (limited mode included).
  if (!is_running(st_.mode()) && !dec_.download_mode())
    boot_read(frame, now);
  if (type == 0xB0)
    note_b0_reply(frame);
  dec_.on_panel_frame(frame, now);
  after_decode(now);
}

void PanelMaster::note_b0_reply(ByteView frame) {
  // A reply (message type 3) takes its tag off the pending and waiting lists
  // (py_visonic_message_handling.py:873-876).
  if (frame.size > 4 && frame[2] == 0x03) {
    pending_at_[frame[3]] = 0;
    tag_del(waiting_, frame[3]);
  }
}

void PanelMaster::after_decode(ms_t now) {
  PanelDecoder::Flags &f = dec_.flags();
  const MasterMode mode = st_.mode();
  const bool plink_modes = mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink;
  if (f.ack_any)
    watchdog_ = 0;
  if (f.ack_plink) {
    // py_visonic_message_handling.py:216-222.
    received_plink_ack_ = true;
    if (allow_ack_restore_) {
      send_restore_status(now);
      allow_ack_restore_ = false;
    }
  }
  if (f.ab_seen)
    watchdog_ = 0;
  if (f.b0_seen) {
    watchdog_ = 0;
    powerlink_ = 0;
  }
  if (f.status_seen)
    watchdog_ = 0;
  if (f.timeout)
    timeout_received_ = true;
  if (f.access_denied) {
    access_denied_ = true;
    denied_type_ = last_type_;
    if (time_.in_stay) {
      // fixm (review 2 F3): a refusal inside the clock write's own stay is a refusal of the
      // download code, whatever frame was written last. No more clock writes for a day.
      time_.in_stay = false;
      time_.verify = false;
      time_.failed = true;
      time_.hold_until = now + kStartFaultRetryMs;
      code_mismatch_ = true;
      code_doubt_ = CodeDoubt::kDownloadCode;
    }
  }
  if (f.exit)
    exit_received_ = true;
  if (f.download_retry)
    retry_received_ = true;
  if (f.panel_details) {
    // The 3C (py_visonic_devices.py:462-519): the panel's own type from now on. A PowerMaster
    // supports INIT, its keep-alive is 15 ticks and the gap 150 ms. Any other type is refused
    // before a block is read or an ENROL sent (F4).
    type_ = dec_.panel_type();
    type_refused_ = !caps().powermaster;
    init_supported_ = !type_refused_;
    dec_.set_zone_capacity(caps().zones);
    line_.set_panel_type_known(true);
  }
  if (f.panel_keepalive) {
    // py_visonic_message_handling.py:724-745.
    powerlink_ = 0;
    if (plink_modes) {
      keep_alive_ = 0;
      send_alive(now);
    }
    if (f.powerlink_now)
      send_restore_status(now);
  }
  if (f.enrol_request && !force_standard_)
    panel_wants_enrol_ = true;
  if (f.bypasstat_wanted)
    send_bypasstat(now);
  if (f.b0_bypass_wanted)
    tag_add(wanted_, 0x19);
  for (uint8_t i = 0; i < f.retry_tag_count; i++)
    tag_add(wanted_, f.retry_tags[i]);
  if (f.b0_invalid != 0)
    b0_invalid_ = f.b0_invalid;
  if (f.panel_state_24) {
    state_decoded_ = true;
    state_decoded_at_ = now;
    state_deferred_ = false;
    if (f.panel_time_valid)
      check_time(now);
  }
  if (f.ask_me && plink_modes) {
    if (f.ask_me_count > 0)
      queue_b0(f.ask_me_tags, f.ask_me_count, Prio::kUrgent, now);
    else
      fetch_panel_status(Prio::kUrgent, now);
  } else if (f.ask_me && mode == MasterMode::kStandard) {
    if (f.ask_me_count > 0)
      queue_b0(f.ask_me_tags, f.ask_me_count, Prio::kUrgent, now);
    else
      fetch_panel_status(Prio::kUrgent, now);
  }
  if (f.image_ack_due)
    handle_image_ack(now);
  if (f.crc_problem) {
    dec_.clear_flags();
    report_problem(LinkProblem::kCrcError, now);
    return;
  }
  // The download: the next block goes when a good one arrived (py_visonic_message_handling.py:319-338).
  if (f.block_good) {
    pm_download_in_progress_ = true;
    if (dec_.download_complete()) {
      pm_download_in_progress_ = false;
      pm_download_mode_ = false;
      pm_download_complete_ = true;
    } else {
      send_dl(now);
    }
  }
  // A changed state stamps the session end (line-scheduler.md 7.1) through the scheduler.
  dec_.clear_flags();
}

void PanelMaster::handle_image_ack(ms_t now) {
  const PanelDecoder::Flags &f = dec_.flags();
  if (held_ack_.held)
    release_held_ack(now);  // a newer file's answer: the held one goes first
  // F6: the acknowledgement of a good file is never held back for a slot. With no
  // slot free the panel is still answered on time, and the next file finds no slot and is read past, lost for Home
  // Assistant and filled for the cloud (R-09). film-streaming.md section 7, "drop".
  (void) line_.submit_image_ack(f.image_ack_zone, f.image_ack_uid, f.image_ack_id, f.image_ack_status, f.image_ack_last, now);
}

void PanelMaster::release_held_ack(ms_t now) {
  const HeldAck h = held_ack_;
  held_ack_ = HeldAck();
  (void) line_.submit_image_ack(h.zone, h.uid, h.id, 0, h.last, now);
}

// The clock (py_visonic_message_base.py:102-135). The firmware writes the panel's clock
// only with the flag on and a trusted wall clock; otherwise it only keeps the offset.
void PanelMaster::check_time(ms_t now) {
  const PanelDecoder::Flags &f = dec_.flags();
  const WallTime wall = clock_.wall();
  if (!wall.valid)
    return;
  const int64_t panel = days_from_civil(2000 + f.panel_time[5], f.panel_time[4], f.panel_time[3]) * 86400 + int64_t{f.panel_time[2]} * 3600 +
                        int64_t{f.panel_time[1]} * 60 + int64_t{f.panel_time[0]};
  // fixm (review 2 F3): the panel keeps local time, as pyvisonic writes it
  // (py_visonic_message_base.py:110). The wall clock gives its offset from UTC.
  const int64_t diff = wall.unix_s + wall.local_offset_s - panel;
  dec_.set_panel_offset(diff);  // the 4B freshness check reads the panel's own clock
  time_known_ = (diff < 0 ? -diff : diff) <= 5;
  if ((diff < 0 ? -diff : diff) < static_cast<int64_t>(kTimeErrorS)) {
    time_.errors = 0;
    time_.verify = time_.in_stay = false;
    time_.failed = false;
    return;
  }
  if (!cfg_.time_sync || !cfg_.have_download_code)
    return;
  if (time_.verify) {
    // The first reading after a clock write does not agree: the panel did not keep it.
    // Back off for a day (T-N23) and say so, instead of a new login every three readings.
    time_.verify = time_.in_stay = false;
    time_.failed = true;
    time_.hold_until = now + kStartFaultRetryMs;
    time_.errors = 0;
    return;
  }
  if (time_.hold_until != 0 && now < time_.hold_until)
    return;
  time_.errors++;
  if (time_.errors >= kTimeErrorTimes) {
    time_.errors = 0;
    time_.wanted = true;  // written at the next pass, as a download-class write (S3, the gap, a token)
  }
}

// ---------------------------------------------------------------------------- sends

Status PanelMaster::send(const uint8_t *body, size_t len, Prio prio, LineKind kind, Want want, ms_t now, bool alt_checksum, Pending *info,
                         LineOrigin origin) {
  if (parked_)
    return Status::kRefused;
  uint8_t frame[kLineFrameMax];
  if (len + 3 > sizeof(frame))
    return Status::kOverflow;
  frame[0] = kPanelStart;
  std::memcpy(frame + 1, body, len);
  const ByteView b(body, len);
  frame[len + 1] = alt_checksum ? checksum_alt(b) : panel_checksum(b);
  frame[len + 2] = kPanelEnd;
  LineRequest r;
  r.owner = LineOwner::kMaster;
  r.origin = origin;
  r.kind = kind;
  r.frame = ByteView(frame, len + 3);
  r.matcher = want == Want::kA5 || want == Want::kA5Only ? match_a5
              : want == Want::kAD                        ? match_ad
              : want == Want::k3F                        ? match_3f
              : want == Want::k3C                        ? match_3c
                                                         : nullptr;
  r.wait_ack = want == Want::kAck || want == Want::kA5 || want == Want::kAD || want == Want::k3F;
  r.session = mode_held_;
  r.login = len > 0 && body[0] == 0x24;
  r.after_command = kind == LineKind::kMCmd && len > 0 && body[0] == 0xB0;
  // The re-rate after the baud command is the master's own, so that a refusal (the panel's
  // "invalid command 4") keeps the line at 9600 (py_visonic.py:352-369, row R12).
  r.baud_to_38400 = false;
  switch (body[0]) {
    case 0x0F:
    case 0x0B:
      r.post_delay_ms = kPostSendExitMs;
      break;
    case 0x24:
      r.post_delay_ms = info != nullptr && info->sub == 1   ? kPostSendDetailsMs
                        : info != nullptr && info->sub == 3 ? kPostSendTimeLoginMs
                                                            : 0;
      break;
    case 0x46:
      r.post_delay_ms = kPostSendSetTimeMs;
      break;
    case 0xAB:
      if (len > 3 && body[1] == 0x0A)
        r.post_delay_ms = body[3] == 0x01 ? kPostSendInitMs : kPostSendEnrolMs;
      break;
    case 0xB0:
      if (len > 2 && body[1] == 0x00 && body[2] == 0x3E)
        r.post_delay_ms = kPostSendSirenMs;
      if (len > 2 && body[1] == 0x00 && body[2] == 0x41)
        r.post_delay_ms = kPostSendBaudMs;
      break;
    default:
      break;
  }
  const Result<uint16_t> t = line_.submit(r, now);
  if (!t.ok()) {
    stats_.refused++;
    return t.status;
  }
  for (Pending &p : pend_) {
    if (p.used)
      continue;
    if (info != nullptr)
      p = *info;
    else
      p = Pending();
    p.used = true;
    p.ticket = t.value;
    p.type = body[0];
    if (p.sub == 0 && len > 3)
      p.sub = body[0] == 0xA2 ? body[3] : body[0] == 0xAB ? body[1] : body[0] == 0xB0 ? body[2] : 0;
    p.want = want;
    p.prio = prio;
    if (p.command)
      cmd_in_hand_ = true;
    last_sent_ticket_ = t.value;  // fixm (review 2 F4)
    return Status::kOk;
  }
  last_sent_ticket_ = 0;  // not tracked: nothing waits on it
  return Status::kOk;
}

Status PanelMaster::send_simple(uint8_t type, Prio prio, LineKind kind, ms_t now) {
  const uint8_t body[1] = {type};
  return send(body, 1, prio, kind, Want::kNone, now);
}

void PanelMaster::send_exit(Prio prio, ms_t now) {
  if (mode_held_) {
    // The EXIT that ends the master's own stay (B9): written inside the mode, then released.
    Pending info;
    (void) send(reinterpret_cast<const uint8_t *>("\x0F"), 1, prio, LineKind::kMRst, Want::kNone, now, false, &info);
    return;
  }
  (void) send_simple(0x0F, prio, LineKind::kMRst, now);
}

void PanelMaster::send_stop(Prio prio, ms_t now) { (void) send_simple(0x0B, prio, LineKind::kMRst, now); }

void PanelMaster::send_init(ms_t now) {
  static const uint8_t kInit[] = {0xAB, 0x0A, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  (void) send(kInit, sizeof(kInit), st_.mode() == MasterMode::kStarting ? Prio::kAck : Prio::kNormal, LineKind::kMRst, Want::kAck, now, caps().ab_crc_alt);
}

// _reset_panel_interface (py_visonic_sequencer.py:315-328).
void PanelMaster::reset_panel_interface(ms_t now) {
  clear_queue(false, now);
  const Prio prio = st_.mode() == MasterMode::kStarting ? Prio::kAck : Prio::kNormal;
  send_exit(prio, now);
  send_stop(prio, now);
  if (init_supported_)
    send_init(now);
}

void PanelMaster::send_alive(ms_t now) {
  static const uint8_t kAlive[] = {0xAB, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  // M-KA is never written behind the slot (matrix A): a keep-alive the panel's own one
  // asked for may be due while a frame is in flight, so it then goes as an ordinary poll.
  // While a picture streams only M-KA passes (matrix B, IMAGE column); otherwise an ALIVE
  // queued behind other frames goes as a poll.
  const LineKind kind = line_.image_stream(now) || (!line_.slot_busy() && queue_empty()) ? LineKind::kMKa : LineKind::kMPoll;
  const bool alt = caps().ab_crc_alt;
  if (send(kAlive, sizeof(kAlive), Prio::kNormal, kind, Want::kAck, now, alt) == Status::kBadArgument && kind == LineKind::kMKa)
    (void) send(kAlive, sizeof(kAlive), Prio::kNormal, LineKind::kMPoll, Want::kAck, now, alt);
}

// _trigger_restore_status (py_visonic_despatcher.py:158-171).
void PanelMaster::send_restore_status(ms_t now) {
  watchdog_ = 0;
  keep_alive_ = 0;
  const MasterMode mode = st_.mode();
  if (mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink) {
    static const uint8_t kRestore[] = {0xAB, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
    (void) send(kRestore, sizeof(kRestore), Prio::kNormal, LineKind::kMRest, Want::kAck, now, caps().ab_crc_alt);
  } else {
    static const uint8_t kStatus[] = {0xA2, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
    (void) send(kStatus, sizeof(kStatus), Prio::kNormal, LineKind::kMRest, Want::kA5, now);
  }
}

void PanelMaster::send_status(Prio prio, ms_t now) {
  static const uint8_t kStatusSen[] = {0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  const LineKind kind = is_running(st_.mode()) ? (prio == Prio::kUrgent ? LineKind::kMUrg : LineKind::kMPoll) : LineKind::kMProbe;
  (void) send(kStatusSen, sizeof(kStatusSen), prio, kind, Want::kA5, now);
}

void PanelMaster::send_bypasstat(ms_t now) {
  static const uint8_t kBypassStat[] = {0xA2, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  (void) send(kBypassStat, sizeof(kBypassStat), Prio::kNormal, LineKind::kMPoll, Want::kA5Only, now);
}

void PanelMaster::send_login(bool details, ms_t now) {
  uint8_t body[11] = {0x24, 0x00, 0x00, cfg_.download_code[0], cfg_.download_code[1], 0, 0, 0, 0, 0, 0};
  Pending info;
  info.login = true;
  info.sub = details ? 1 : 2;
  info.download = !details;
  const Prio prio = details && st_.mode() == MasterMode::kStarting ? Prio::kAck : Prio::kNormal;
  const LineKind kind = details ? LineKind::kMRst : LineKind::kMPoll;
  (void) send(body, sizeof(body), prio, kind, details ? Want::k3C : Want::kNone, now, false, &info);
  std::memset(body, 0, sizeof(body));
  stay_logins_++;
  start_logins_++;
}

void PanelMaster::send_dl(ms_t now) {
  // The next block that is still missing, in the list's order (py_eprom.py collate).
  for (size_t n = 0; n < kEpromBlocks; n++) {
    const size_t i = (next_block_ + n) % kEpromBlocks;
    if (dec_.has_block(i))
      continue;
    const EpromBlock &b = kPm30EpromBlocks[i];
    const uint8_t body[11] = {0x3E, static_cast<uint8_t>(b.addr & 0xFF), static_cast<uint8_t>(b.addr >> 8), b.len, 0x00, 0xB0, 0, 0, 0, 0, 0};
    next_block_ = static_cast<uint8_t>((i + 1) % kEpromBlocks);
    (void) send(body, sizeof(body), Prio::kNormal, LineKind::kMPoll, Want::k3F, now);
    return;
  }
}

void PanelMaster::send_enrol(ms_t now) {
  // send_msg_enrol (py_visonic_sequencer.py:510-524), with the download code.
  allow_ack_restore_ = true;
  uint8_t body[12] = {0xAB, 0x0A, 0x00, 0x00, cfg_.download_code[0], cfg_.download_code[1], 0, 0, 0, 0, 0, 0x43};
  (void) send(body, sizeof(body), Prio::kImmediate, LineKind::kMEnr, Want::kAck, now, caps().ab_crc_alt);
  std::memset(body, 0, sizeof(body));
  enrol_attempts_++;
}

void PanelMaster::queue_b0(const uint8_t *tags_in, size_t count, Prio prio, ms_t now) {
  // _queue_b0_data_request (py_visonic_sequencer.py:1594-1618).
  uint8_t want[32] = {};
  for (size_t i = 0; i < count; i++)
    tag_add(want, tags_in[i]);
  if (count == 0)
    tag_add(want, 0x24);
  if (prio == Prio::kImmediate || prio == Prio::kAck) {
    // An explicit request: no coalescing.
  } else {
    if (prio == Prio::kNormal && tag_has(want, 0x24) && state_decoded_ && now - state_decoded_at_ < kB0StateFreshMs) {
      tag_del(want, 0x24);
      state_deferred_ = true;
    } else if (tag_has(want, 0x24)) {
      state_deferred_ = false;
    }
    // Tags queued already (and an overlapping request raised to this priority), or asked
    // for less than 10 s ago and not answered, are taken out.
    for (Pending &p : pend_) {
      if (!p.used || !p.b0_tags || p.written)
        continue;
      bool overlap = false;
      for (size_t i = 0; i < p.tag_count; i++) {
        overlap = overlap || tag_has(want, p.tags[i]);
      }
      for (size_t i = 0; i < p.tag_count; i++)
        tag_del(want, p.tags[i]);
      if (overlap && static_cast<uint8_t>(prio) < static_cast<uint8_t>(p.prio)) {
        // Promote: the same request again at the higher priority.
        Pending copy = p;
        line_.cancel(p.ticket, now);
        p = Pending();
        uint8_t body[10 + 16 + 1];
        size_t n = 0;
        body[n++] = 0xB0;
        body[n++] = 0x01;
        body[n++] = 0x17;
        body[n++] = static_cast<uint8_t>(copy.tag_count + 5);
        body[n++] = 0x01;
        body[n++] = 0xFF;
        body[n++] = 0x08;
        body[n++] = 0xFF;
        body[n++] = copy.tag_count;
        for (size_t i = 0; i < copy.tag_count; i++)
          body[n++] = copy.tags[i];
        body[n++] = 0x43;
        copy.used = false;
        copy.prio = prio;
        (void) send(body, n, prio, prio == Prio::kUrgent ? (is_running(st_.mode()) ? LineKind::kMUrg : LineKind::kMProbe) : LineKind::kMPoll,
                    Want::kNone, now, false, &copy);
      }
    }
    for (unsigned t = 0; t < 256; t++) {
      if (tag_has(want, static_cast<uint8_t>(t)) && pending_at_[t] != 0 && now - pending_at_[t] < kB0PendingMs)
        tag_del(want, static_cast<uint8_t>(t));
    }
  }
  Pending info;
  info.b0_tags = prio != Prio::kImmediate && prio != Prio::kAck;
  for (unsigned t = 0; t < 256 && info.tag_count < sizeof(info.tags); t++)
    if (tag_has(want, static_cast<uint8_t>(t)))
      info.tags[info.tag_count++] = static_cast<uint8_t>(t);
  if (info.tag_count == 0)
    return;
  uint8_t body[10 + 16 + 1];
  size_t n = 0;
  body[n++] = 0xB0;
  body[n++] = 0x01;
  body[n++] = 0x17;
  body[n++] = static_cast<uint8_t>(info.tag_count + 5);
  body[n++] = 0x01;
  body[n++] = 0xFF;
  body[n++] = 0x08;
  body[n++] = 0xFF;
  body[n++] = info.tag_count;
  for (size_t i = 0; i < info.tag_count; i++)
    body[n++] = info.tags[i];
  body[n++] = 0x43;
  LineKind kind = LineKind::kMPoll;
  if (prio == Prio::kImmediate)
    kind = LineKind::kMUrg;
  else if (prio == Prio::kUrgent)
    kind = is_running(st_.mode()) ? LineKind::kMUrg : LineKind::kMProbe;
  info.prio = prio;
  (void) send(body, n, prio, kind, Want::kNone, now, false, &info);
}

// The B0 flush of the running modes (py_visonic_sequencer.py:1507-1526).
void PanelMaster::flush_b0_wanted(ms_t now) {
  const bool image = dec_.image_sequence_active(now);
  if (!image && state_deferred_ && !(state_decoded_ && now - state_decoded_at_ < kB0StateFreshMs)) {
    state_deferred_ = false;
    fetch_panel_status(Prio::kUrgent, now);
  }
  if (image)
    return;
  if (!queue_empty() || (b0_flushed_ && now - last_b0_flush_ < kB0FlushGapMs))
    return;
  for (size_t i = 0; i < 32; i++)
    wanted_[i] = static_cast<uint8_t>(wanted_[i] | waiting_[i]);
  if (!tags_any(wanted_))
    return;
  uint8_t tags[16];
  size_t n = 0;
  for (unsigned t = 0; t < 256 && n < sizeof(tags); t++)
    if (tag_has(wanted_, static_cast<uint8_t>(t)))
      tags[n++] = static_cast<uint8_t>(t);
  std::memset(wanted_, 0, sizeof(wanted_));
  queue_b0(tags, n, Prio::kNormal, now);
  last_b0_flush_ = now;
  b0_flushed_ = true;
}

void PanelMaster::clear_queue(bool keep_immediate, ms_t now) {
  // _empty_send_queue(priority=ACK) keeps IMMEDIATE and ACK entries; DELETE_ALL keeps none.
  for (Pending &p : pend_) {
    if (!p.used || p.written)
      continue;
    if (keep_immediate && (p.prio == Prio::kImmediate || p.prio == Prio::kAck))
      continue;
    line_.cancel(p.ticket, now);
    const bool the_command = cmd_waiting_ && p.ticket == cmd_ticket_;
    if (p.command)
      cmd_in_hand_ = false;
    p = Pending();
    // Integration (review 2, F1): a cancelled command completes its ticket, or the desk
    // waits for it for ever and refuses every later command busy.
    if (the_command)
      finish_command(Outcome::kNotReady);
  }
}

bool PanelMaster::queue_empty() const {
  for (const Pending &p : pend_)
    if (p.used && !p.written)
      return false;
  return line_.acks_owed() == 0;
}

// ---------------------------------------------------------------------------- errors

void PanelMaster::clear_errors() {
  access_denied_ = exit_received_ = retry_received_ = timeout_received_ = false;
  b0_invalid_ = 0;
}

PanelMaster::PanelError PanelMaster::panel_error() {
  if (access_denied_) {
    access_denied_ = false;
    const uint8_t t = denied_type_;
    if (t == 0x24 || t == 0x09)
      return PanelError::kDeniedDownload;
    if (t != 0xAB && t != 0xA5 && (t & 0xA0) == 0xA0)
      return PanelError::kDeniedPin;
    if (t == 0x0B)
      return PanelError::kDeniedStop;
    return PanelError::kDeniedCommand;
  }
  if (exit_received_) {
    exit_received_ = false;
    return PanelError::kExit;
  }
  if (retry_received_) {
    retry_received_ = false;
    return PanelError::kRetry;
  }
  if (timeout_received_) {
    timeout_received_ = false;
    return PanelError::kTimeout;
  }
  if (b0_invalid_ == 2) {
    b0_invalid_ = 0;
    return PanelError::kB0Invalid;
  }
  return PanelError::kNone;
}

// ---------------------------------------------------------------------------- the tick

void PanelMaster::tick(ms_t now) {
  now_ = now;
  dec_.set_wall(clock_.wall());  // the 4B freshness check (20 Dec 2026)
  if (!running_ || parked_)
    return;
  // Keep-alive: every write of any kind resets the count (py_visonic_despatcher.py:252-253).
  if (line_.stats().written != writes_seen_) {
    writes_seen_ = line_.stats().written;
    keep_alive_ = 0;
  }
  if (login_ask_due_ && now >= login_ask_at_) {
    login_ask_due_ = false;
    want_download(now);
  }
  if (held_ack_.held && pacer_ != nullptr) {
    if (now - held_ack_.since >= kFilmPaceMaxMs) {
      pacer_->pace_expired(now);
      release_held_ack(now);
    } else if (pacer_->may_ack(now)) {
      release_held_ack(now);
    }
  }
  if (baud_set_due_) {
    // Queued after the pass that raised STARTUP_SUCCESS, as the client's task runs after it.
    baud_set_due_ = false;
    begin_baud_change(now);
  }
  if (baud_changing_ && now >= baud_check_at_) {
    baud_changing_ = false;
    if (b0_invalid_ == 4) {
      // R12: refused. Stay at 9600 and do not try again in this run.
      b0_invalid_ = 0;
    } else {
      rerate(BaudRecord::kHigh, now);
      // fixm (review 2 F7): the event goes now, where pyvisonic saves the rate (the traces
      // record it here). The store is written when the first valid frame at the new rate is
      // read: a late refusal must not leave a rate in the store that was never heard.
      save_baud(BaudRecord::kHigh, now, false);
      baud_save_due_ = true;
    }
  }
  if (step_ == MasterStep::kProbe) {
    run_probe(now);
    return;
  }
  if (step_ == MasterStep::kRestartWait) {
    if (now >= restart_at_) {
      stats_.restarts++;
      restart_now(now);
    }
    return;
  }
  if (step_ == MasterStep::kIdle || step_ == MasterStep::kStopped)
    return;
  if (pass_due_ && now >= pass_at_)
    line_.flood_master_tick(now);  // fixm (MO-20): the flood check at the sequencer's tick (seq:822)
  if (line_.flood_silent()) {
    // Flood silence (py_visonic_sequencer.py:822-826): nothing counts until it ends.
    pass_at_ = now + kMasterTickMs;
    return;
  }
  int guard = 0;
  while (pass_due_ && now >= pass_at_ && guard++ < 32 && running_)
    pass(now);
}

bool PanelMaster::next_wake(ms_t *out) const {
  if (!running_ || parked_)
    return false;
  ms_t best = 0;
  bool any = false;
  const auto take = [&](ms_t at) {
    if (!any || at < best)
      best = at;
    any = true;
  };
  if (held_ack_.held)
    take(held_ack_.since + kFilmPaceMaxMs);
  if (step_ == MasterStep::kProbe)
    take(probe_at_ + kBaudProbeWaitMs);
  if (step_ == MasterStep::kRestartWait)
    take(restart_at_);
  if (pass_due_)
    take(pass_at_);
  if (baud_changing_)
    take(baud_check_at_);
  if (login_ask_due_)
    take(login_ask_at_);
  if (any)
    *out = best;
  return any;
}

// One pass of the sequencer loop (py_visonic_sequencer.py:818-1539).
void PanelMaster::pass(ms_t now) {
  const bool changed = step_ != prev_step_;
  const bool doing = step_ == MasterStep::kDoingStandard || step_ == MasterStep::kDoingStandardPlus || step_ == MasterStep::kDoingPowerlink;
  if (changed) {
    counter_ = 0;
    if (doing && !init_slept_) {
      // The 1 s on entering a running state (py_visonic_sequencer.py:835-837).
      init_slept_ = true;
      pass_at_ = now + kMasterTickMs;
      return;
    }
    init_slept_ = false;
  } else {
    counter_ = counter_ < 86399 ? counter_ + 1 : 0;
  }
  prev_step_ = step_;
  // Next pass: at once when the state changes, one tick later otherwise.
  pass_at_ = now + kMasterTickMs;
  if (!global_checks(now))
    return;
  const MasterStep before = step_;
  if (step_ == MasterStep::kLookForBridge) {
    // Mode STARTING. pyvisonic queues two bridge probes and a read of the download code
    // here and sleeps 1 s; the firmware sends none of the three (parity.md D2) and keeps
    // the second, so that the reset sequence keeps upstream's place.
    set_mode(MasterMode::kStarting);
    go(MasterStep::kReset);
    pass_at_ = now + kMasterTickMs;
    return;
  }
  if (step_ == MasterStep::kReset) {
    set_mode(MasterMode::kStarting);
    go(MasterStep::kInitialise);
    prev_step_ = MasterStep::kIdle;
    counter_ = 0;
    pass_at_ = now;
    return;
  }
  if (delay_loops_ > 0) {
    delay_loops_--;
    no_packet_passes_ = 0;
    clear_errors();
    return;
  }
  if (!pm_download_mode_ && !force_standard_ && !allow_ack_restore_ && panel_wants_enrol_ && cfg_.have_download_code) {
    // The panel asks to be enrolled (py_visonic_sequencer.py:947-957).
    panel_wants_enrol_ = false;
    send_enrol(now);
    delay_loops_ = 3;
    return;
  }
  switch (step_) {
    case MasterStep::kInitialise:
      do_initialise(now);
      break;
    case MasterStep::kWaitDetails:
      do_wait_details(now);
      break;
    case MasterStep::kGettingB0:
      do_getting_b0(now);
      break;
    case MasterStep::kEpromInit:
      // The blocks of an earlier try of this start are kept (boot-recovery.md 2a).
      if (!blocks_kept_)
        dec_.begin_download();
      blocks_kept_ = true;
      next_block_ = 0;
      go(MasterStep::kEpromTrigger);
      break;
    case MasterStep::kEpromTrigger:
      do_eprom_trigger(now);
      break;
    case MasterStep::kEpromStarted:
      do_eprom_started(now);
      break;
    case MasterStep::kEpromDoing:
      do_eprom_doing(now);
      break;
    case MasterStep::kEpromComplete:
      do_eprom_complete(now);
      break;
    case MasterStep::kCreateSensors:
      do_create_sensors(now);
      break;
    case MasterStep::kExitDownload:
      do_exit_download(now);
      break;
    case MasterStep::kEnrolling:
      do_enrolling(now);
      break;
    case MasterStep::kWaitEnrol:
      do_wait_enrol(now);
      break;
    case MasterStep::kAimStandard:
      do_aim_standard(now);
      break;
    case MasterStep::kDoingStandard:
    case MasterStep::kDoingStandardPlus:
    case MasterStep::kDoingPowerlink:
      do_running(now);
      break;
    case MasterStep::kIdle:
    case MasterStep::kProbe:
    case MasterStep::kLookForBridge:
    case MasterStep::kReset:
    case MasterStep::kRestartWait:
    case MasterStep::kFloodSilent:
    case MasterStep::kStopped:
      break;
  }
  if (step_ != before && pass_due_)
    pass_at_ = now;  // a changed state runs at once
}

// The three global link checks (py_visonic_sequencer.py:860-885). False: the pass ends.
bool PanelMaster::global_checks(ms_t now) {
  if (!any_packet_) {
    if (++no_packet_passes_ >= kNoPacketPasses) {
      no_packet_passes_ = 0;
      report_problem(LinkProblem::kNoDataFromPanel, now);
      return false;
    }
    return true;
  }
  no_packet_passes_ = 0;
  if (now - last_rx_ >= kPanelSilentMs) {
    report_problem(LinkProblem::kNoDataFromPanel, now);
    return false;
  }
  return true;
}

void PanelMaster::do_initialise(ms_t now) {
  if (!init_slept_) {
    // InitialisePanel sleeps 1 s before it acts (py_visonic_sequencer.py:977).
    set_mode(MasterMode::kStarting);
    init_slept_ = true;
    pass_at_ = now + kMasterTickMs;
    prev_step_ = step_;
    counter_ = 0;
    return;
  }
  init_slept_ = false;
  if (type_refused_ || (faulted_ && now < retry_at_)) {
    // fixm (review 2 F5): a restart inside the same firmware run (R9, R17, R20, a flood)
    // keeps the fault ladder's wait (1 h, then 24 h). No login: straight to Standard with the
    // fault and its reason kept; may_retry_start decides when the wait is over.
    go(MasterStep::kAimStandard);
    prev_step_ = MasterStep::kIdle;
    pass_due_ = true;
    return;
  }
  set_mode(MasterMode::kStarting);
  details_sent_ = false;
  reset_panel_interface(now);
  clear_errors();
  // B7 and B8: the login waits for the master download mode, which S3, the gap and a
  // token decide. pyvisonic queues it here and writes it 3 s later. It is asked for once
  // the reset frames are written, so that the gap counts from this EXIT. A later try of the
  // same start, the panel's details known, logs in with DOWNLOAD_DL alone (seq:422-423).
  login_after_reset_ = true;
  go(MasterStep::kWaitDetails);
  prev_step_ = MasterStep::kIdle;
  pass_due_ = true;
}

void PanelMaster::do_wait_details(ms_t now) {
  if (type_refused_) {
    refuse_panel_type(now);
    return;
  }
  if (dec_.got_panel_details() && (!mode_held_ || release_on_exit_)) {
    // A later try: the stay has not been granted yet.
    if (!asked_mode_ && !login_after_reset_ && !login_ask_due_)
      want_download(now);
    return;
  }
  if (dec_.got_panel_details()) {
    // do_got_panel_details (py_visonic_sequencer.py:544-559).
    clear_errors();
    if (force_standard_) {
      go(MasterStep::kGettingB0);
      return;
    }
    download_first_ = now;
    go(MasterStep::kEpromInit);
    return;
  }
  const PanelError e = panel_error();
  if (e != PanelError::kNone) {
    clear_errors();
    if (e == PanelError::kDeniedDownload || e == PanelError::kDeniedStop) {
      // Row R13: nothing more with that code, and never another code (G-N07).
      end_try(true, now, 4);
      return;
    }
    if (e == PanelError::kExit || e == PanelError::kTimeout || e == PanelError::kRetry) {
      end_try(false, now, e == PanelError::kRetry ? 10 : 4);
      return;
    }
    return;
  }
  if (details_sent_ && now - details_sent_at_ >= kPanelDetailsWaitMs) {
    // Row R14: the login was not answered.
    end_try(false, now);
  }
}

void PanelMaster::do_getting_b0(ms_t now) {
  // After a full EPROM decode nothing mandatory is missing: one pass (D1 1.5, step 11).
  (void) now;
  clear_errors();
  go(MasterStep::kCreateSensors);
}

void PanelMaster::do_eprom_trigger(ms_t now) {
  // do_eprom_trigger_download (py_visonic_sequencer.py:630-661), inside the stay.
  if (!mode_held_) {
    end_try(false, now);
    return;
  }
  if (stay_dl_sent_) {
    // A second try inside the stay is never made (boot-recovery.md 2a).
    end_try(false, now);
    return;
  }
  clear_queue(true, now);
  if (cfg_.logins_per_stay >= 2 || dec_.got_panel_details())
    send_login(false, now);
  stay_dl_sent_ = true;
  last_dl_login_ = now;
  set_mode(MasterMode::kDownload);
  PartitionState &p = st_.partition_rw();
  p.status = PartitionStatus::kDownloading;
  p.source = -1;
  st_.touch();
  pm_download_in_progress_ = true;
  if (stay_logins_ == 0) {
    pm_download_mode_ = true;
    dec_.set_download_mode(true);
  }
  send_dl(now);
  lastrecv_set_ = true;
  lastrecv_mark_ = last_rx_;
  go(MasterStep::kEpromStarted);
}

void PanelMaster::do_eprom_started(ms_t now) {
  const PanelError e = panel_error();
  if (e != PanelError::kNone) {
    end_try(e == PanelError::kDeniedDownload, now);
    return;
  }
  if (now - last_dl_login_ > kDownloadFirstDataMs || (last_rx_ <= last_dl_login_ && now - last_dl_login_ >= kDownloadStallMs)) {
    // Row R14: the login was not answered. Upstream waits 60 s here; the firmware leaves the
    // mode after the stall time, so that a command is not refused for a minute.
    end_try(false, now);
    return;
  }
  if (lastrecv_set_ && last_rx_ != lastrecv_mark_ && (pm_download_in_progress_ || pm_download_complete_))
    go(MasterStep::kEpromDoing);
}

void PanelMaster::do_eprom_doing(ms_t now) {
  const PanelError e = panel_error();
  if (e != PanelError::kNone) {
    end_try(e == PanelError::kDeniedDownload, now);
    return;
  }
  if (pm_download_complete_) {
    go(MasterStep::kEpromComplete);
    return;
  }
  if (now - last_dl_login_ > kMasterDownloadMaxHoldMs) {
    end_try(false, now);
    return;
  }
  if (now - last_rx_ >= kDownloadStallMs) {
    // Row R15: a stall. The last block is dropped as upstream does, and the try ends.
    dec_.drop_last_block();
    end_try(false, now);
  }
}

void PanelMaster::do_eprom_complete(ms_t now) {
  (void) now;
  // The panel's type was checked on its 3C, before any block was read (F4).
  go(MasterStep::kGettingB0);
}

void PanelMaster::do_create_sensors(ms_t now) {
  // Zones, DOWNLOAD_SUCCESS (py_visonic_sequencer.py:794-815).
  (void) dec_.finish_download(now);
  ever_downloaded_ = true;
  last_download_at_known_ = true;
  last_download_at_ = now;
  start_logins_ = 0;
  start_denials_ = 0;
  failed_once_ = false;
  faulted_ = false;
  limited_ = LimitedReason::kNone;
  limited_decided_ = true;
  // The code check (boot-recovery.md section 3): is the build's user code one of the panel's.
  if (cfg_.have_user_code && !dec_.user_code_listed(cfg_.user_code)) {
    code_mismatch_ = true;
    code_doubt_ = CodeDoubt::kUserCode;
  } else if (code_doubt_ == CodeDoubt::kDownloadCode || code_doubt_ == CodeDoubt::kUserCode) {
    code_mismatch_ = false;
    code_doubt_ = CodeDoubt::kNone;
  }
  if (!force_standard_ && cfg_.have_user_code) {
    set_mode(MasterMode::kStandardPlus);
    exit_repeats_ = 0;
    go(MasterStep::kExitDownload);
    return;
  }
  go(MasterStep::kAimStandard);
}

void PanelMaster::do_exit_download(ms_t now) {
  // do_eeprom_exit_download (py_visonic_sequencer.py:764-792), with a limit (T-N13).
  if (st_.status() != PartitionStatus::kDownloading) {
    pm_download_in_progress_ = false;
    pm_download_mode_ = false;
    dec_.set_download_mode(false);
    pm_download_complete_ = true;
    if (mode_held_) {
      mode_held_ = false;
      line_.release_master_download(now, true);
    }
    go(MasterStep::kEnrolling);
    return;
  }
  const PanelError e = panel_error();
  if (e != PanelError::kNone) {
    clear_errors();
    if (e != PanelError::kExit && e != PanelError::kDeniedDownload && e != PanelError::kDeniedPin && e != PanelError::kDeniedStop &&
        e != PanelError::kDeniedCommand) {
      go(MasterStep::kInitialise);
      delay_loops_ = 4;
      return;
    }
    clear_queue(true, now);
    send_exit(Prio::kUrgent, now);
    send_stop(Prio::kUrgent, now);
    fetch_panel_status(Prio::kUrgent, now);
    delay_loops_ = 4;
    return;
  }
  if (counter_ % 3 == 0) {
    if (exit_repeats_ >= kExitDownloadMaxRepeats) {
      // Row R17: the panel still reads downloading. Reset: the sequence from B5.
      exit_repeats_ = 0;
      restart_now(now);
      return;
    }
    exit_repeats_++;
    clear_queue(true, now);
    send_exit(Prio::kUrgent, now);
    if (mode_held_) {
      mode_held_ = false;
      line_.release_master_download(now, true);
    }
    fetch_panel_status(Prio::kUrgent, now);
  }
}

void PanelMaster::do_enrolling(ms_t now) {
  if (st_.mode() == MasterMode::kPowerlink) {
    go(MasterStep::kDoingPowerlink);
    return;
  }
  if (!caps().auto_enrol) {
    // PowerMaster-360 and -360R: no ENROL of the master's own; Standard Plus at once
    // (py_visonic_sequencer.py:517 and 1086-1087). A panel's own enrol request is still answered.
    set_mode(MasterMode::kStandardPlus);
    go(MasterStep::kDoingStandardPlus);
    return;
  }
  if (enrol_attempts_ >= kEnrolMaxAttempts) {
    // Row R16: Standard Plus. ENROL goes on at the same rate from the running state.
    set_mode(MasterMode::kStandardPlus);
    go(MasterStep::kDoingStandardPlus);
    return;
  }
  if (cfg_.have_download_code)
    send_enrol(now);
  go(MasterStep::kWaitEnrol);
}

void PanelMaster::do_wait_enrol(ms_t now) {
  keep_alive_++;
  const PanelError e = panel_error();
  if (e != PanelError::kNone) {
    clear_errors();
    set_mode(MasterMode::kStandardPlus);
    go(MasterStep::kExitDownload);
    return;
  }
  if (st_.mode() == MasterMode::kPowerlink) {
    keep_alive_ = 0;
    go(MasterStep::kDoingPowerlink);
    return;
  }
  if (counter_ == kEnrolRetryTicks) {
    // One number, 60 ticks, for every retry (T-N20, erratum E-02).
    set_mode(MasterMode::kStandardPlus);
    go(MasterStep::kExitDownload);
    return;
  }
  if (queue_empty() && !pm_download_mode_ && keep_alive_ >= kKeepAliveTicks) {
    keep_alive_ = 0;
    send_exit(Prio::kNormal, now);
    send_alive(now);
  }
}

void PanelMaster::do_aim_standard(ms_t now) {
  // _goto_standard_mode_stop_download (py_visonic_sequencer.py:372-396), then 1113-1141.
  if (pm_download_complete_ && !force_standard_ && cfg_.have_user_code && dec_.eprom_done())
    set_mode(MasterMode::kStandardPlus);
  else {
    set_mode(MasterMode::kStandard);
    force_standard_ = true;
  }
  pm_download_complete_ = false;
  pm_download_mode_ = false;
  dec_.set_download_mode(false);
  stop_trying_download_ = true;
  reset_panel_interface(now);
  send_status(Prio::kNormal, now);
  line_.set_panel_type_known(true);  // the type comes from the build (D1 section 2d)
  if (st_.mode() == MasterMode::kStandardPlus) {
    go(MasterStep::kDoingStandardPlus);
    return;
  }
  go(MasterStep::kDoingStandard);
  if (type_refused_)
    return;  // a PowerMax: no B0 poll is ever sent to it
  for (const TagSet &s : kPollSets)
    for (size_t i = 0; i < s.count; i++)
      tag_add(wanted_, s.tags[i]);
  tag_add(wanted_, 0x4B);
  tag_add(wanted_, 0x22);
}

// The running states and the generic part of the loop (py_visonic_sequencer.py:1143-1532).
void PanelMaster::do_running(ms_t now) {
  if (step_ == MasterStep::kDoingStandard && may_retry_start(now)) {
    // Limited mode or a fault ends here: a new start, from B5 (boot-recovery.md sections 3, 6).
    begin_start(now);
    return;
  }
  if (step_ == MasterStep::kDoingStandard) {
    keep_alive_++;
    if (queue_empty() && !pm_download_mode_ && keep_alive_ >= kKeepAliveTicks) {
      keep_alive_ = 0;
      send_status(Prio::kNormal, now);
    }
    if (counter_ % kStandardCheckTicks == 0) {
      const PartitionStatus s = st_.status();
      if (s == PartitionStatus::kUnknown)
        send_status(Prio::kNormal, now);
      else if (s == PartitionStatus::kDownloading)
        send_exit(Prio::kUrgent, now);
      else {
        if (!type_refused_ && dec_.zone_names_len() < dec_.zone_capacity())
          tag_add(wanted_, 0x21);
        if (!type_refused_ && dec_.zone_types_len() < dec_.zone_capacity())
          tag_add(wanted_, 0x2D);
      }
    }
  } else if (step_ == MasterStep::kDoingStandardPlus) {
    keep_alive_++;
    if (queue_empty() && !pm_download_mode_ && keep_alive_ >= kKeepAliveTicks) {
      keep_alive_ = 0;
      send_alive(now);
    }
    if (st_.mode() == MasterMode::kPowerlink) {
      go(MasterStep::kDoingPowerlink);
      return;
    }
    if (caps().auto_enrol && enrol_attempts_ >= kEnrolMaxAttempts && counter_ != 0 && counter_ % kEnrolRetryTicks == 0 &&
        cfg_.have_download_code)
      send_enrol(now);  // row R16: ENROL goes on at the same rate
  } else {
    set_mode(MasterMode::kPowerlink);
    keep_alive_++;
    powerlink_++;
    if (powerlink_ > kPowerlinkLostTicks) {
      // Row R8: PowerLink lost. Upstream's outcome: stop, wait, restart (warm when S3
      // forbids the download, boot-recovery.md section 4).
      received_plink_ack_ = false;
      set_mode(MasterMode::kStandardPlus);
      report_problem(LinkProblem::kNoPowerlinkForPeriod, now);
      return;
    }
    if (queue_empty() && !pm_download_mode_ && keep_alive_ >= kKeepAliveTicks) {
      keep_alive_ = 0;
      send_alive(now);
    }
  }
  // Generic part.
  if (st_.status() == PartitionStatus::kDownloading || st_.mode() == MasterMode::kDownload) {
    if (panel_state_trigger_ > 0) {
      panel_state_trigger_--;
      return;
    }
    // Row R21: the panel reads downloading and no mode is held.
    panel_state_trigger_ = 10;
    keep_alive_ = 0;
    watchdog_ = 0;
    if (line_.mode_holder() == LineOwner::kLine) {
      reset_panel_interface(now);
      clear_errors();
      if (pm_download_complete_ || force_standard_)
        send_restore_status(now);
    }
    delay_loops_ = 5;
    return;
  }
  panel_state_trigger_ = 5;
  if (!startup_sent_)
    startup_success(now);
  const MasterMode mode = st_.mode();
  if (mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink) {
    // The poll rota. pyvisonic also polls set 0 every 10 ticks while the panel's clock
    // offset is unknown; with no trusted wall clock the firmware does not (D1 3.5).
    // The rota set due on the same tick is added too: every set-2 tick is a multiple of 10,
    // so replacing it would never poll set 2 (review 3).
    const bool offset_unknown = clock_.wall().valid && !time_known_;
    if (counter_ % 10 == 0 && offset_unknown) {
      for (size_t i = 0; i < kPollSets[0].count; i++)
        tag_add(wanted_, kPollSets[0].tags[i]);
    }
    const int u = poll_set_due(counter_, 4 * kPollSetTicks);
    if (u >= 0)
      for (size_t i = 0; i < kPollSets[u].count; i++)
        tag_add(wanted_, kPollSets[u].tags[i]);
  } else if (mode == MasterMode::kStandard) {
    const int u = poll_set_due(counter_, 4 * kStandardPollTicks);
    if (u >= 0)
      for (size_t i = 0; i < kPollSets[u].count; i++)
        tag_add(wanted_, kPollSets[u].tags[i]);
  }
  bool trigger = false;
  for (PanelError e = panel_error(); e != PanelError::kNone; e = panel_error()) {
    switch (e) {
      case PanelError::kDeniedDownload:
      case PanelError::kDeniedStop:
        pm_download_in_progress_ = false;
        pm_download_mode_ = false;
        trigger = true;
        break;
      case PanelError::kDeniedPin:
        watchdog_ = 0;
        if (!denied_after_preempt_) {
          push(DecodeEventKind::kPinRejected, now);
          code_mismatch_ = true;
          code_doubt_ = CodeDoubt::kUserCode;
        }
        break;
      case PanelError::kDeniedCommand:
        watchdog_ = 0;
        break;
      case PanelError::kTimeout:
      case PanelError::kRetry:
        trigger = true;
        break;
      case PanelError::kNone:
      case PanelError::kExit:
      case PanelError::kB0Invalid:
        break;
    }
  }
  // The watchdog (py_visonic_sequencer.py:1431-1486). Outside PowerLink only one expiry
  // has an effect: the queue is dropped and the state asked for (row R18, erratum E-13).
  watchdog_++;
  if (watchdog_ >= kWatchdogTicks) {
    watchdog_ = 0;
    keep_alive_ = 0;
    // fixm (review 2 F7): every expiry has this effect; the always-true condition is gone.
    push(DecodeEventKind::kWatchdogTimeout, now);
    clear_queue(true, now);
    trigger = true;
  }
  if (trigger)
    send_restore_status(now);
  // The clock write of the flag: after S3, inside a stay of its own (a token, the gap).
  if (time_.wanted && !mode_held_ && !asked_mode_)
    want_download(now);
  flush_b0_wanted(now);
}

void PanelMaster::startup_success(ms_t now) {
  startup_sent_ = true;
  push(DecodeEventKind::kStartupSuccess, now);
  // The baud change (cmi:206-233, row R12): at 9600, in PowerLink, once a run. Never with
  // panel.baud: 9600 (no_baud_change).
  if (baud_ == BaudRecord::kLow && st_.mode() == MasterMode::kPowerlink && !baud_change_tried_ && cfg_.have_user_code &&
      !cfg_.no_baud_change)
    baud_set_due_ = true;
}

void PanelMaster::begin_baud_change(ms_t now) {
  // PM_SETBAUD with the user code (py_visonic.py:332-369).
  baud_change_tried_ = true;
  b0_invalid_ = 0;
  uint8_t body[18] = {0xB0, 0x00, 0x41, 0x0D, cfg_.user_code[0], cfg_.user_code[1], 0x01, 0xFF, 0x28, 0x0C, 0x05, 0x01, 0x00,
                      0x96, 0x00, 0x00, 0x05, 0x43};
  (void) send(body, sizeof(body), Prio::kImmediate, LineKind::kMBaud, Want::kAck, now);
  std::memset(body, 0, sizeof(body));
}

// ---------------------------------------------------------------------------- the stay and the ladder

void PanelMaster::want_download(ms_t now) {
  if (asked_mode_ || mode_held_ || parked_)
    return;
  if (!cfg_.have_download_code) {
    limited(LimitedReason::kNone, now);  // Standard mode by configuration
    return;
  }
  // fixm (review 2 F2, F3): what the grant is for is decided here and kept with the ask. A
  // clock write is only ever asked for from a running mode; a start never takes over a
  // clock write's purpose, nor the other way round.
  const bool for_time = time_.wanted && is_running(st_.mode());
  // A start begins only with kLoginReserveUser tokens in the bucket (line-scheduler.md 8).
  // A clock write keeps the same reserve (review 2 F3): with fewer it is not made.
  if (line_.tokens() < kLoginReserveUser + (for_time ? 1 : 0)) {
    if (for_time) {
      time_.wanted = false;
      return;
    }
    limited(LimitedReason::kNoToken, now);
    return;
  }
  const Result<uint16_t> t = line_.request_master_download(now);
  if (!t.ok()) {
    if (for_time) {
      time_.wanted = false;  // fixm (review 2 F2): a clock write that cannot ask is dropped, the master stays as it is
      return;
    }
    limited(LimitedReason::kNoToken, now);
    return;
  }
  asked_mode_ = true;
  mode_ticket_ = t.value;
  ask_for_time_ = for_time;
}

void PanelMaster::withdraw_ask(ms_t now) {
  // Only an ask: a mode still held keeps its ticket (end_try may keep the stay).
  if (asked_mode_) {
    line_.cancel(mode_ticket_, now);
    mode_ticket_ = 0;
  }
  asked_mode_ = false;
}

void PanelMaster::on_granted(ms_t now) {
  asked_mode_ = false;
  mode_held_ = true;
  stay_logins_ = 0;
  stay_dl_sent_ = false;
  limited_decided_ = true;
  if (ask_for_time_) {
    // The clock write: login, set-time, EXIT, then the mode is released (MO-29).
    ask_for_time_ = false;
    time_.wanted = false;
    const WallTime wall = clock_.wall();
    if (!wall.valid) {
      mode_held_ = false;
      line_.release_master_download(now, false);
      return;
    }
    int y = 0, mo = 0, d = 0;
    const int64_t t = wall.unix_s + wall.local_offset_s + 1;  // fixm (review 2 F3): local time
    civil_from_days(t / 86400, &y, &mo, &d);
    const int64_t sod = t % 86400;
    uint8_t login[11] = {0x24, 0x00, 0x00, cfg_.download_code[0], cfg_.download_code[1], 0, 0, 0, 0, 0, 0};
    Pending info;
    info.login = true;
    info.sub = 3;
    (void) send(login, sizeof(login), Prio::kImmediate, LineKind::kMUrg, Want::kNone, now, false, &info);
    std::memset(login, 0, sizeof(login));
    const uint8_t set_time[11] = {0x46, 0xF8, 0x00, static_cast<uint8_t>(sod % 60), static_cast<uint8_t>((sod / 60) % 60),
                                  static_cast<uint8_t>(sod / 3600), static_cast<uint8_t>(d), static_cast<uint8_t>(mo),
                                  static_cast<uint8_t>(y - 2000), 0xFF, 0xFF};
    (void) send(set_time, sizeof(set_time), Prio::kImmediate, LineKind::kMUrg, Want::kNone, now, false);
    send_exit(Prio::kImmediate, now);
    stats_.time_writes++;
    time_.in_stay = true;  // fixm (review 2 F3): a refusal from here on is the clock write's
    time_exit_pending_ = true;  // the mode is released when this EXIT is written
    return;
  }
  if (step_ == MasterStep::kWaitDetails || step_ == MasterStep::kInitialise) {
    if (dec_.got_panel_details()) {
      // A later try of the start: straight to the download login (seq:422-431).
      download_first_ = now;
      go(MasterStep::kEpromInit);
      pass_due_ = true;
      pass_at_ = now;
      prev_step_ = MasterStep::kIdle;
    } else if (cfg_.logins_per_stay >= 2) {
      send_login(true, now);
    } else {
      // One login per start (R-26): the download login itself, after the 3C the build
      // already knows.
      send_login(false, now);
    }
  }
}

void PanelMaster::on_grant_failed(Status why, ms_t now) {
  asked_mode_ = false;
  if (ask_for_time_) {
    // fixm (review 2 F2): routed by the purpose of the ask, not by time_.wanted.
    ask_for_time_ = false;
    time_.wanted = false;  // a refused clock write is not tried again until it is due again
    return;
  }
  if (why == Status::kRefused) {
    // S3 said no (B7): armed, in a delay, in alarm, unknown.
    const PartitionStatus s = boot_known_ ? boot_status_ : st_.status();
    LimitedReason reason = LimitedReason::kNotDisarmed;
    if (!st_.s3_known())
      reason = LimitedReason::kStateUnknown;
    else if (s == PartitionStatus::kInstaller || s == PartitionStatus::kDownloading)
      reason = LimitedReason::kInstaller;
    limited(reason, now);
    return;
  }
  // Busy: the grant did not come in its time (the settle, the gap, no token).
  limited(line_.tokens() < kLoginReserveUser ? LimitedReason::kNoToken : LimitedReason::kInstaller, now);
}

// The 3C named a type this firmware does not drive (F4): leave the stay at once with no
// block read and no ENROL, and stay in read-only Standard mode for the rest of this run.
void PanelMaster::refuse_panel_type(ms_t now) {
  clear_errors();
  pm_download_mode_ = false;
  pm_download_in_progress_ = false;
  dec_.set_download_mode(false);
  clear_queue(false, now);
  for (Pending &p : pend_) {
    if (!p.used || !p.written)
      continue;
    line_.cancel(p.ticket, now);
    const bool the_command = cmd_waiting_ && p.ticket == cmd_ticket_;
    p = Pending();
    if (the_command)
      finish_command(Outcome::kNotReady);
  }
  withdraw_ask(now);
  if (mode_held_) {
    send_exit(Prio::kUrgent, now);
    mode_held_ = false;
    line_.release_master_download(now, true);
  }
  release_on_exit_ = false;
  limited_decided_ = true;
  limited_ = LimitedReason::kUnsupportedPanel;
  force_standard_ = true;
  go(MasterStep::kAimStandard);
}

// A try of the start ends (boot-recovery.md 2a): leave the mode, and decide what follows.
void PanelMaster::end_try(bool denied, ms_t now, unsigned delay_loops) {
  if (denied) {
    start_denials_++;
    code_mismatch_ = true;
    code_doubt_ = CodeDoubt::kDownloadCode;
  }
  pm_download_mode_ = false;
  pm_download_in_progress_ = false;
  dec_.set_download_mode(false);
  set_mode(MasterMode::kStarting);
  clear_queue(false, now);
  // _clear_receive_response_list (seq:433): a reply still awaited is no longer awaited, so
  // its timeout asks for nothing.
  for (Pending &p : pend_) {
    if (!p.used || !p.written)
      continue;
    line_.cancel(p.ticket, now);
    const bool the_command = cmd_waiting_ && p.ticket == cmd_ticket_;
    p = Pending();
    if (the_command)
      finish_command(Outcome::kNotReady);  // integration (review 2, F1)
  }
  withdraw_ask(now);
  ask_for_time_ = false;
  exit_repeats_ = 0;
  const bool limit = start_denials_ >= kStartLoginFailLimit || start_logins_ >= kStartLoginMax;
  if (mode_held_ && limit) {
    send_exit(Prio::kUrgent, now);
    mode_held_ = false;
    line_.release_master_download(now, true);
  } else if (mode_held_) {
    // Leave the mode with the EXIT of the reset sequence that follows, as upstream does
    // after its delay loops (seq:427-457); the mode is released when that EXIT is written,
    // and the next login waits the gap from it (boot-recovery.md 2a).
    release_on_exit_ = true;
  }
  if (start_denials_ >= kStartLoginFailLimit) {
    fault(LimitedReason::kDenied, now);
    return;
  }
  if (start_logins_ >= kStartLoginMax) {
    fault(LimitedReason::kDownloadFailed, now);
    return;
  }
  delay_loops_ = delay_loops;
  go(MasterStep::kInitialise);
  prev_step_ = MasterStep::kIdle;
  init_slept_ = false;
  pass_due_ = true;
}

void PanelMaster::limited(LimitedReason reason, ms_t now) {
  // Limited mode (boot-recovery.md section 3): upstream's Standard mode with no login sent.
  limited_decided_ = true;
  limited_ = reason;
  if (boot_known_ && !is_running(st_.mode())) {
    // Publish what the boot read (B4): the state the panel showed before any login.
    PartitionState &p = st_.partition_rw();
    p.status = boot_status_;
    st_.stamp_state(boot_at_);
    st_.touch();
  }
  retry_at_ = now + kStartupRetryMs;
  if (ever_downloaded_ && dec_.download_complete() && reason == LimitedReason::kNotDisarmed) {
    // A warm restart: the zones from the image kept, then ENROL (boot-recovery.md section 4).
    stats_.warm_restarts++;
    set_mode(MasterMode::kStandardPlus);
    (void) dec_.rebuild_from_kept(now);
    limited_ = LimitedReason::kNone;
    enrol_attempts_ = 0;
    go(MasterStep::kEnrolling);
    return;
  }
  set_mode(MasterMode::kStandard);
  force_standard_ = false;
  stop_trying_download_ = true;
  line_.set_panel_type_known(true);
  go(MasterStep::kDoingStandard);
}

void PanelMaster::fault(LimitedReason reason, ms_t now) {
  faulted_ = true;
  limited_decided_ = true;
  limited_ = reason;
  retry_at_ = now + (reason == LimitedReason::kDownloadFailed && !failed_once_ ? kStartFailedRetryMs : kStartFaultRetryMs);
  failed_once_ = true;
  if (reason == LimitedReason::kDownloadFailed)
    push(DecodeEventKind::kDownloadTimeout, now);
  go(MasterStep::kAimStandard);
}

void PanelMaster::report_problem(LinkProblem what, ms_t now) {
  // _report_problem: STOPPED, then the client's restart after its delay (R8, R9, R20).
  DecodeEvent ev;
  ev.kind = DecodeEventKind::kProblem;
  ev.problem = what;
  ev.at = now;
  st_.push(ev);
  if (mode_held_) {
    line_.release_master_download(now, false, LineRelease::kMasterProblem);
    mode_held_ = false;
  }
  withdraw_ask(now);
  ask_for_time_ = false;
  clear_queue(false, now);
  st_.set_up(false);
  if (step_ != MasterStep::kRestartWait)
    wait_mode_ = st_.mode();  // a second problem inside the wait keeps the first mode
  set_mode(MasterMode::kStopped);
  go(MasterStep::kRestartWait);
  restart_at_ = now + kMasterRestartDelayMs;
  line_.set_restart_wait(true, now);
  pass_due_ = false;
}

// ---------------------------------------------------------------------------- commands

MasterResult PanelMaster::command(Command command, Origin origin, uint8_t zone, uint8_t count, ms_t now) {
  now_ = now;
  if (parked_)
    return MasterResult::kParked;
  if (!running_)
    return MasterResult::kNoConnection;
  if (origin == Origin::kCloud)
    return MasterResult::kInvalidState;  // the cloud's frames come from the cloud role, with its own code (Phase 4)
  if (type_refused_)
    return MasterResult::kInvalidState;  // a panel type this firmware does not drive is only read (F4)
  if (line_.flood_silent())
    return MasterResult::kRecoveryInProgress;
  if (pm_download_mode_)
    return MasterResult::kDownloadInProgress;
  const MasterMode mode = st_.mode();
  // fixm (review 2, "Not done"): boot-recovery.md section 2b. A command is written in the
  // restart wait (ruling R-47), and from the boot's first decoded state when that state
  // forbids a download (armed, in a delay, in alarm): no stay can begin, so nothing waits on
  // the start. A disarmed panel at boot still waits for the start, as upstream refuses
  // there (MO-50).
  const bool in_wait = step_ == MasterStep::kRestartWait;
  const bool boot_unsafe = step_ != MasterStep::kProbe && boot_known_ && !mode_held_ && !asked_mode_ && st_.s3_known() &&
                           !st_.s3_disarmed_idle();
  const bool running = is_running(mode) || in_wait || boot_unsafe;
  const uint8_t *pin = cfg_.user_code;
  uint8_t body[24];
  size_t n = 0;
  Pending info;
  info.command = true;
  switch (command) {
    case Command::kArmHome:
    case Command::kArmAway:
    case Command::kArmHomeInstant:
    case Command::kArmAwayInstant:
    case Command::kDisarm:
    case Command::kMute: {
      if (!running)
        return MasterResult::kInvalidState;
      if (!cfg_.have_user_code)
        return MasterResult::kNoCode;
      uint8_t arm = 0x00;
      switch (command) {
        case Command::kArmHome:
          arm = 0x04;
          break;
        case Command::kArmAway:
          arm = 0x05;
          break;
        case Command::kArmHomeInstant:
          arm = 0x14;
          break;
        case Command::kArmAwayInstant:
          arm = 0x15;
          break;
        case Command::kMute:
          arm = 0x0B;
          break;
        case Command::kDisarm:
        case Command::kPanic:
        case Command::kSiren:
        case Command::kBypassOn:
        case Command::kBypassOff:
        case Command::kCaptureRequest:
          break;
      }
      const uint8_t a[12] = {0xA1, 0x00, 0x00, arm, pin[0], pin[1], static_cast<uint8_t>(command == Command::kMute ? 0x00 : 0x07), 0, 0, 0,
                             0, 0x43};
      std::memcpy(body, a, sizeof(a));
      n = sizeof(a);
      break;
    }
    case Command::kPanic: {
      if (!running)
        return MasterResult::kInvalidState;
      if (!cfg_.have_user_code)
        return MasterResult::kNoCode;
      // PM_SIREN_MODE with PANIC_PANEL (py_visonic.py:272-278).
      const uint8_t a[14] = {0xB0, 0x00, 0x47, 0x09, pin[0], pin[1], 0x00, 0xFF, 0x08, 0x0C, 0x02, kSirenModePanic, 0x07, 0x43};
      std::memcpy(body, a, sizeof(a));
      n = sizeof(a);
      break;
    }
    case Command::kSiren: {
      if (!running)
        return MasterResult::kInvalidState;
      if (!cfg_.have_user_code)
        return MasterResult::kNoCode;
      const uint8_t a[15] = {0xB0, 0x00, 0x3E, 0x0A, pin[0], pin[1], 0x05, 0xFF, 0x08, 0x02, 0x03, 0x00, 0x00, 0x01, 0x43};
      std::memcpy(body, a, sizeof(a));
      n = sizeof(a);
      break;
    }
    case Command::kBypassOn:
    case Command::kBypassOff: {
      // Bypass needs a panel that reads disarmed (client_visonic_client.py:74-88, G-H03).
      if (st_.status() != PartitionStatus::kDisarmed)
        return MasterResult::kInvalidState;
      if (!is_running(mode))
        return MasterResult::kPanelConfigPrevented;
      if (!dec_.eprom_done() || !dec_.panel_bypass_allowed())
        return MasterResult::kInvalidState;  // the panel's bypass setting is not known, or off
      if (zone < 1 || zone > kPanelZones || st_.zone(zone) == nullptr)
        return MasterResult::kEntityIncorrect;
      if (!cfg_.have_download_code)
        return MasterResult::kNoCode;
      // B0 00 19 (bypass) or B0 04 19 (clear) with the download code (py_visonic.py:386-428).
      uint8_t z[8] = {};
      z[(zone - 1) / 8] = static_cast<uint8_t>(1u << ((zone - 1) % 8));
      const uint8_t head[] = {0xB0, static_cast<uint8_t>(command == Command::kBypassOn ? 0x00 : 0x04), 0x19, 15, cfg_.download_code[0],
                              cfg_.download_code[1], 0x00, 0xFF, 0x01, 0x03, 0x08};
      std::memcpy(body, head, sizeof(head));
      n = sizeof(head);
      std::memcpy(body + n, z, sizeof(z));
      n += sizeof(z);
      body[n++] = 0x43;
      break;
    }
    case Command::kCaptureRequest: {
      if (!is_running(mode))
        return MasterResult::kInvalidState;
      if (zone < 1 || zone > kPanelZones || st_.zone(zone) == nullptr || count < 1)
        return MasterResult::kEntityIncorrect;
      const uint8_t a[12] = {0xAD, 0x0B, zone, count, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0x43};
      std::memcpy(body, a, sizeof(a));
      n = sizeof(a);
      info.image_zone = zone;
      break;
    }
  }
  const Want want = command == Command::kCaptureRequest ? Want::kAD : (body[0] == 0xA1 ? Want::kAck : Want::kNone);
  const Status s = send(body, n, Prio::kImmediate, LineKind::kMCmd, want == Want::kNone ? Want::kAck : want, now,
                        false, &info, LineOrigin::kHa);
  std::memset(body, 0, sizeof(body));
  if (s != Status::kOk)
    return s == Status::kLinkDown ? MasterResult::kInvalidState : MasterResult::kBusy;
  // fixm (review 2 F4): the ticket of the frame just queued, not a search of pend_ (a
  // capture's Pending waits for its AD after its ACK and has a lower ticket).
  cmd_frame_ticket_ = last_sent_ticket_;
  if (command == Command::kCaptureRequest)
    note_ha_capture(zone, now);  // camera: the capture that follows is Home Assistant's
  // The state read that follows the command (vis:258, 264, 269, 277), and for a bypass the
  // bypass read (vis:432-433).
  if (command == Command::kBypassOn || command == Command::kBypassOff) {
    // An explicit request at IMMEDIATE carries no tag list: it is neither coalesced nor
    // counted as pending (py_visonic_sequencer.py:1598-1600).
    const uint8_t tag = 0x19;
    Pending b;
    const uint8_t req[] = {0xB0, 0x01, 0x17, 0x06, 0x01, 0xFF, 0x08, 0xFF, 0x01, tag, 0x43};
    (void) send(req, sizeof(req), Prio::kImmediate, LineKind::kMCmd, Want::kNone, now, false, &b, LineOrigin::kHa);
  } else if (command != Command::kCaptureRequest) {
    Pending b;
    const uint8_t req[] = {0xB0, 0x01, 0x17, 0x06, 0x01, 0xFF, 0x08, 0xFF, 0x01, 0x24, 0x43};
    (void) send(req, sizeof(req), Prio::kImmediate, LineKind::kMCmd, Want::kNone, now, false, &b, LineOrigin::kHa);
  }
  return MasterResult::kSuccess;
}

}  // namespace vcore

namespace vcore {

void PanelMaster::finish_command(Outcome outcome) {
  if (!cmd_waiting_)
    return;
  cmd_waiting_ = false;
  if (outcome == Outcome::kOk && code_doubt_ == CodeDoubt::kUserCode) {
    // The panel accepted a command with the build's user code (boot-recovery.md section 3).
    code_mismatch_ = false;
    code_doubt_ = CodeDoubt::kNone;
  } else if (outcome == Outcome::kDenied && !denied_after_preempt_) {
    code_mismatch_ = true;
    code_doubt_ = CodeDoubt::kUserCode;
  }
  const CommandDone done = cmd_done_;
  cmd_done_ = CommandDone{};
  if (done.fn != nullptr)
    done.fn(done.ctx, cmd_public_, outcome);
}

Ticket PanelMaster::submit_command(const CommandRequest &request, CommandDone done, Outcome *refused) {
  if (cmd_waiting_) {
    if (refused != nullptr)
      *refused = Outcome::kBusy;  // one command at a time
    return 0;
  }
  // fixm (review 2 F7): a command whose frame the master could not track would have to
  // complete inside this call, before the caller holds its ticket. Refuse it instead: the
  // command frame and its state read each need a Pending.
  size_t free_slots = 0;
  for (const Pending &p : pend_)
    free_slots += p.used ? 0 : 1;
  if (free_slots < 2) {
    if (refused != nullptr)
      *refused = Outcome::kBusy;
    return 0;
  }
  uint8_t count = request.frames;
  if (request.command == Command::kCaptureRequest && count == 0)
    count = 1;
  // S7: the origin of the request is the origin of the frame. A cloud command is the
  // cloud role's own frame with the cloud's own code (Phase 4), never the master's.
  const MasterResult r = command(request.command, request.origin, request.zone, count, now_);
  if (r != MasterResult::kSuccess) {
    if (refused != nullptr)
      *refused = master_result_outcome(r);
    return 0;
  }
  // fixm (review 2 F4): the command frame's own ticket, as command() queued it.
  const uint16_t ticket = cmd_frame_ticket_;
  cmd_frame_ticket_ = 0;
  if (ticket == 0) {
    // Not tracked (cannot happen with the two free Pendings checked above): the caller is
    // told at once, never through `done` inside this call (core-contracts.md 1.6).
    if (refused != nullptr)
      *refused = Outcome::kBusy;
    return 0;
  }
  cmd_waiting_ = true;
  cmd_ticket_ = ticket;
  cmd_public_ = next_public_++;
  if (next_public_ == 0)
    next_public_ = 1;
  cmd_done_ = done;
  return cmd_public_;
}

}  // namespace vcore

namespace vcore {

// When a start that is waiting may begin (boot-recovery.md section 3, "When it retries", and
// section 6). The four reasons that wait for the panel or the budget start as soon as the
// state reads disarmed and idle, fresh, with two tokens. The two faults wait their delay
// (1 h, then 24 h) and then need the same.
bool PanelMaster::may_retry_start(ms_t now) const {
  if (!limited_decided_ || !cfg_.have_download_code || parked_ || type_refused_)
    return false;
  if (limited_ == LimitedReason::kNone && dec_.eprom_done())
    return false;  // a download ran: nothing to retry
  if (faulted_ && now < retry_at_)
    return false;
  const bool fresh = st_.s3_known() && now - st_.s3_at() <= kStateFreshMs;
  return fresh && st_.s3_disarmed_idle() && line_.tokens() >= kLoginReserveUser;
}

void PanelMaster::begin_start(ms_t now) {
  if (faulted_) {
    // A new start after a fault: its own four logins (section 6).
    faulted_ = false;
    start_logins_ = 0;
    start_denials_ = 0;
  }
  limited_ = LimitedReason::kNone;
  limited_decided_ = false;
  force_standard_ = false;
  stop_trying_download_ = false;
  blocks_kept_ = false;
  time_.wanted = false;  // fixm (review 2 F2): a start has no clock write in hand
  set_mode(MasterMode::kStarting);
  go(MasterStep::kInitialise);
  prev_step_ = MasterStep::kIdle;
  init_slept_ = false;
  pass_due_ = true;
  pass_at_ = now;
}

}  // namespace vcore

namespace vcore {

void PanelMaster::note_ha_capture(uint8_t zone, ms_t now) {
  // A second ask for the same zone renews its tag; otherwise a free or stale one, else the oldest.
  HaCapture *slot = nullptr;
  for (HaCapture &c : ha_captures_)
    if (c.used && c.zone == zone)
      slot = &c;
  for (HaCapture &c : ha_captures_)
    if (slot == nullptr && (!c.used || now - c.at > kHaCaptureExpectMs))
      slot = &c;
  if (slot == nullptr) {
    slot = &ha_captures_[0];
    for (HaCapture &c : ha_captures_)
      if (c.at < slot->at)
        slot = &c;
  }
  *slot = HaCapture{true, zone, now};
}

bool PanelMaster::take_ha_capture(uint8_t zone, ms_t now) {
  for (HaCapture &c : ha_captures_) {
    if (c.used && c.zone == zone && now - c.at <= kHaCaptureExpectMs) {
      c.used = false;
      return true;
    }
  }
  return false;
}

}  // namespace vcore
