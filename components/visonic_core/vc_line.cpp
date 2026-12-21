// The line scheduler (docs/design/line-scheduler.md). New design: no Python oracle. Where a
// rule copies upstream it cites the D1 row; py_recovery.py (pyvisonic 4.1.6) is the
// source of the flood test.
#include "vc_line.h"

#include <cstring>

#include "vc_records.h"

namespace vcore {

namespace {

bool is_session_class(uint8_t type) {
  // 3C, 3F, 33, 25, 08, 06, 0F and the panel's ACK (section 2, step 4a).
  return type == 0x3C || type == 0x3F || type == 0x33 || type == 0x25 || type == 0x08 || type == 0x06 || type == 0x0F ||
         type == 0x02;
}

bool is_control_reply(ByteView f) {
  if (f.size < 2)
    return false;
  const uint8_t t = f[1];
  if (t == 0x02 || t == 0x06 || t == 0x08 || t == 0x0F || t == 0x25)
    return true;
  return t == 0xB0 && f.size > 3 && f[3] == 0x06;  // B0 "invalid command"
}

bool owner_of_kind(LineKind kind, LineOwner owner) {
  switch (kind) {
    case LineKind::kAck:
      return owner == LineOwner::kLine;
    case LineKind::kImg:
      return owner == LineOwner::kImage;
    case LineKind::kMBaud:
    case LineKind::kMCmd:
    case LineKind::kMRst:
    case LineKind::kMEnr:
    case LineKind::kMProbe:
    case LineKind::kMUrg:
    case LineKind::kMPoll:
    case LineKind::kMKa:
    case LineKind::kMRest:
      return owner == LineOwner::kMaster;
    case LineKind::kCA2:
    case LineKind::kCB0:
    case LineKind::kCImg:
    case LineKind::kCArm:
    case LineKind::kCWr:
    case LineKind::kCDl:
      return owner == LineOwner::kCloud;
    case LineKind::kGRd:
    case LineKind::kGWr:
      return owner == LineOwner::kConfig;
    case LineKind::kCount:
      return false;
  }
  return false;
}

}  // namespace

void LineScheduler::set_user(LineOwner owner, LineUser *user) { users_[static_cast<size_t>(owner)] = user; }

void LineScheduler::rerate(uint32_t baud, ms_t now) {
  now = mono(now);
  (void) serial_.set_baud(baud);
  reader_.reset();
  baud_pending_ = false;
}

void LineScheduler::notify(LineOwner owner, LineNoteKind kind, uint16_t ticket, Status status, ByteView frame, bool after_preempt) {
  LineUser *user = users_[static_cast<size_t>(owner)];
  if (user == nullptr)
    return;
  LineNote note{kind, ticket, status, frame, after_preempt};
  user->on_line(note);
}

void LineScheduler::load_budget() {
  const Loaded<LoginBudgetRecord> budget = load_login_budget(store_);
  tokens_ = budget.value.left(kLoginBudgetCap);
  refill_at_ = now_ + kLoginRefillMs;
}

size_t LineScheduler::queued() const {
  size_t n = 0;
  for (const Req &q : queue_)
    n += q.used ? 1 : 0;
  return n;
}

size_t LineScheduler::count(LineOwner owner, bool commands) const {
  size_t n = 0;
  for (const Req &q : queue_) {
    if (!q.used || q.r.owner != owner)
      continue;
    const bool is_command = q.cls == TxClass::kVital || q.cls == TxClass::kImmediate;
    if (owner != LineOwner::kMaster || is_command == commands)
      n++;
  }
  return n;
}

// ---------------------------------------------------------------------------- columns

bool LineScheduler::image_stream(ms_t now) const {
  now = now < now_ ? now_ : now;
  return stream_ && now - last_f4_ < kImageStreamHoldMs;
}

bool LineScheduler::line_silent(ms_t now) const { return flood_ == Flood::kSilent || now < silent_until_ || baud_pending_; }

bool LineScheduler::column_active(LineColumn column, ms_t now) const {
  now = now < now_ ? now_ : now;  // the scheduler's clock never runs backwards (mono)
  const bool after = session_end_known_;
  const PartitionStatus status = state_.status();
  const bool installer = status == PartitionStatus::kInstaller || status == PartitionStatus::kDownloading;
  switch (column) {
    case LineColumn::kSCfg:
      return mode_ == Mode::kSession && holder_ == LineOwner::kConfig;
    case LineColumn::kSCld:
      return mode_ == Mode::kSession && holder_ == LineOwner::kCloud;
    case LineColumn::kImage:
      return image_stream(now);
    case LineColumn::kMDl:
      return mode_ == Mode::kMasterDownload;
    case LineColumn::kAfterGap:
      return after && now < session_end_ + kSessionGapMs;
    case LineColumn::kAfterHold:
      return hold_open_ && now < session_end_ + kPostSessionHoldMs;
    case LineColumn::kAfterSettle:
      return after && installer && now < session_end_ + kInstallerSettleMaxMs;
    case LineColumn::kFlood:
      return flood_ == Flood::kSilent;
    case LineColumn::kDelay:
      return now < silent_until_ || baud_pending_;
    case LineColumn::kWait:
      return restart_wait_;
    case LineColumn::kNoLink:
      return !line_up_ && !restart_wait_;
    case LineColumn::kStd:
      return state_.mode() == MasterMode::kStandard;
    case LineColumn::kCount:
      return false;
  }
  return false;
}

SlotColumn LineScheduler::slot_column() const {
  if (img_pending_ && img_f407_written_)
    return SlotColumn::kImagePair;
  switch (slot_.owner) {
    case LineOwner::kCloud:
      return SlotColumn::kCloud;
    case LineOwner::kConfig:
      return SlotColumn::kConfig;
    case LineOwner::kImage:
      return SlotColumn::kImagePair;
    case LineOwner::kMaster:
      return slot_.kind == LineKind::kMCmd ? SlotColumn::kCommand : SlotColumn::kMaster;
    case LineOwner::kLine:
      return SlotColumn::kMaster;
  }
  return SlotColumn::kMaster;
}

// The verdict for a request now: every cell that applies, most restrictive first.
Verdict LineScheduler::verdict_for(const Req &req, ms_t now) const {
  const LineKind kind = req.r.kind;
  if (parked_) {
    // Parked: Home Assistant and the config engine are refused; the cloud and the master's own
    // frames are dropped (section 11, "Parked").
    const bool refused = kind == LineKind::kMCmd || req.r.owner == LineOwner::kConfig;
    return refused ? Verdict::kRefuse : Verdict::kDrop;
  }
  if (req.r.session && mode_ != Mode::kNone && req.r.owner == holder_)
    return flood_ == Flood::kSilent ? Verdict::kDefer : Verdict::kSend;  // the holder's own frames
  Verdict best = Verdict::kSend;
  const bool cloud_session = column_active(LineColumn::kSCld, now);
  for (size_t c = 0; c < kLineColumns; c++) {
    const LineColumn column = static_cast<LineColumn>(c);
    if (!column_active(column, now))
      continue;
    if (column == LineColumn::kImage && kind == LineKind::kCDl && cloud_session)
      continue;  // the one exception: the cloud's cycle must be allowed to end
    if (column == LineColumn::kAfterSettle && kind == LineKind::kMRst && !req.r.kick)
      continue;  // only the kick waits out the settle time
    if (column == LineColumn::kAfterHold && hold_master_ && req.r.owner == LineOwner::kMaster && kind != LineKind::kMCmd)
      continue;  // Phase 3b: after the master's own download the hold is for everyone else (boot-recovery.md B9)
    if (column == LineColumn::kAfterSettle && (kind == LineKind::kGRd || kind == LineKind::kGWr) &&
        column_active(LineColumn::kAfterGap, now))
      continue;  // a config request waits out the gap first; the settle answer comes after it
    Verdict v = matrix_b(kind, column);
    if (column == LineColumn::kWait && kind == LineKind::kMUrg)
      v = req.r.after_command ? Verdict::kSend : Verdict::kNever;
    if (column == LineColumn::kImage && kind == LineKind::kMProbe && req.len > 1 && req.bytes[1] != 0xA2)
      v = Verdict::kDefer;  // no B0 request while F4 frames arrive: the A2 only
    if (verdict_rank(v) > verdict_rank(best))
      best = v;
  }
  const bool pair = img_pending_ && img_f407_written_;
  if ((slot_.used || pair) && best != Verdict::kRefuse && best != Verdict::kNever && best != Verdict::kDrop) {
    Verdict v = matrix_a(kind, slot_column());
    if (kind == LineKind::kMRst && slot_column() == SlotColumn::kMaster && !starting_)
      v = Verdict::kDefer;  // class 2 only while starting
    if (verdict_rank(v) > verdict_rank(best))
      best = v;
  }
  return best;
}

Status LineScheduler::refuse_status(const Req &req, ms_t now) const {
  if (parked_)
    return Status::kRefused;
  if (req.r.kind == LineKind::kMCmd) {
    if (column_active(LineColumn::kNoLink, now))
      return Status::kLinkDown;  // not_ready
    return Status::kBusy;        // master download or flood silence (G-H05)
  }
  if ((req.r.kind == LineKind::kGRd || req.r.kind == LineKind::kGWr) && column_active(LineColumn::kAfterSettle, now))
    return Status::kBusy;  // installer reading inside the settle time: retryable (S5)
  return Status::kRefused;
}

// S7: the owner and the origin belong together, and the kind belongs to the owner.
Status LineScheduler::check_origin(const LineRequest &r) const {
  if (!owner_of_kind(r.kind, r.owner))
    return Status::kRefused;
  switch (r.owner) {
    case LineOwner::kMaster:
      if (r.kind == LineKind::kMCmd)
        return r.origin == LineOrigin::kHa ? Status::kOk : Status::kRefused;
      return r.origin == LineOrigin::kInternal ? Status::kOk : Status::kRefused;
    case LineOwner::kCloud:
      return r.origin == LineOrigin::kCloud ? Status::kOk : Status::kRefused;
    case LineOwner::kConfig:
    case LineOwner::kImage:
    case LineOwner::kLine:
      return r.origin == LineOrigin::kInternal ? Status::kOk : Status::kRefused;
  }
  return Status::kRefused;
}

// The class follows from the kind, never from the caller (section 4.1).
TxClass LineScheduler::class_of(const LineRequest &r) const {
  switch (r.kind) {
    case LineKind::kMBaud:
      return TxClass::kVital;
    case LineKind::kMCmd:
    case LineKind::kMEnr:
      return TxClass::kImmediate;
    case LineKind::kAck:
      return TxClass::kAck;
    case LineKind::kImg:
      return TxClass::kImage;
    case LineKind::kMRst:
      return starting_ ? TxClass::kAck : TxClass::kUrgent;
    case LineKind::kMProbe:
    case LineKind::kMUrg:
      return TxClass::kUrgent;
    case LineKind::kMPoll:
    case LineKind::kMKa:
    case LineKind::kMRest:
    case LineKind::kCA2:
    case LineKind::kCB0:
    case LineKind::kCImg:
    case LineKind::kCArm:
    case LineKind::kCWr:
    case LineKind::kCDl:
    case LineKind::kGRd:
    case LineKind::kGWr:
    case LineKind::kCount:
      return TxClass::kNormal;
  }
  return TxClass::kNormal;
}

// S3 for the admit path: the decoded state is positively disarmed and idle and not older
// than `max_age` (G-K01f, G-K01g, G-K01j, G-N05).
bool LineScheduler::state_safe(ms_t now, ms_t max_age) const {
  // Phase 3b: the newer of pyvisonic's partition decode and the boot's own state read.
  if (!state_.s3_known() || now - state_.s3_at() > max_age)
    return false;
  return state_.s3_disarmed_idle();
}

// ---------------------------------------------------------------------------- submit

Result<uint16_t> LineScheduler::submit(const LineRequest &request, ms_t now) {
  now = mono(now);
  if (check_origin(request) != Status::kOk) {
    stats_.origin_rejects++;
    stats_.refused++;
    return Status::kRefused;
  }
  if (request.frame.size < 4 || request.frame.size > kLineFrameMax)
    return Status::kBadArgument;
  if (request.kind == LineKind::kAck || request.kind == LineKind::kImg)
    return Status::kBadArgument;  // the scheduler makes these itself
  Req tmp;
  tmp.r = request;
  std::memcpy(tmp.bytes, request.frame.data, request.frame.size);
  tmp.len = static_cast<uint8_t>(request.frame.size);
  tmp.cls = class_of(request);
  // S3 for session-less config requests (G-K01): a write needs a positively disarmed panel; a
  // read may run while armed, never in a delay, test, installer or download state.
  // ---- Phase 5: the frames of the holder's own session were judged at the grant (S3, made
  // for every login at its own grant). Inside the session the panel reads as installer
  // programming, and the state ages past kStateFreshMs, so judging them again here would
  // refuse the session's own command. S4 keeps everyone else out.
  const bool own_session = request.session && mode_ == Mode::kSession && request.owner == holder_;
  if ((request.kind == LineKind::kGWr || request.kind == LineKind::kGRd) && !own_session) {
    const MasterMode m = state_.mode();
    const PartitionStatus s = state_.status();
    bool safe = state_.state_known() && (m == MasterMode::kPowerlink || m == MasterMode::kStandardPlus) &&
                now - state_.state_at() <= (request.kind == LineKind::kGWr ? kStateFreshMs : kStateStaleMs);
    if (request.kind == LineKind::kGWr)
      safe = safe && state_safe(now, kStateFreshMs);
    else
      safe = safe && s != PartitionStatus::kEntryDelay && s != PartitionStatus::kEntryDelayInstant && s != PartitionStatus::kArmingAway &&
             s != PartitionStatus::kArmingHome && s != PartitionStatus::kUserTest && s != PartitionStatus::kUnknown &&
             !state_.partition().siren && state_.partition().alarm == AlarmType::kNone &&
             !(s == PartitionStatus::kInstaller || s == PartitionStatus::kDownloading);
    if (!safe && !column_active(LineColumn::kAfterSettle, now)) {
      stats_.refused++;
      return Status::kRefused;
    }
  }
  const Verdict v = verdict_for(tmp, now);
  if (v == Verdict::kNever) {
    stats_.never++;
    stats_.refused++;
    return Status::kBadArgument;
  }
  if (v == Verdict::kRefuse) {
    stats_.refused++;
    return refuse_status(tmp, now);
  }
  // A Home Assistant command ends a session held by the cloud at once (matrix B, M-CMD x S-CLD).
  if (request.kind == LineKind::kMCmd && column_active(LineColumn::kSCld, now)) {
    const uint16_t ticket = mode_ticket_;
    release_session(now, false, LineRelease::kCommand);
    notify(LineOwner::kCloud, LineNoteKind::kReleased, ticket, Status::kCancelled);
  }
  // Capacity (section 4.3).
  if (tmp.cls == TxClass::kVital || tmp.cls == TxClass::kImmediate) {
    if (request.owner == LineOwner::kMaster && count(LineOwner::kMaster, true) >= kLineCommandCap) {
      stats_.refused++;
      return Status::kBusy;
    }
  } else if (request.owner == LineOwner::kCloud && count(LineOwner::kCloud, false) >= kCloudQueueCap) {
    stats_.dropped++;
    return Status::kQueueFull;  // dropped unacknowledged: the cloud resends (G-C09)
  } else if (request.owner == LineOwner::kConfig && count(LineOwner::kConfig, false) >= kLineConfigCap) {
    stats_.refused++;
    return Status::kBusy;
  } else if (request.owner == LineOwner::kMaster && count(LineOwner::kMaster, false) >= kLineMasterCap) {
    if (tmp.cls == TxClass::kNormal) {
      stats_.dropped++;
      return Status::kQueueFull;
    }
    // A new URGENT frame replaces the oldest NORMAL one.
    Req *oldest = nullptr;
    for (Req &q : queue_) {
      if (q.used && q.r.owner == LineOwner::kMaster && q.cls == TxClass::kNormal && (oldest == nullptr || q.seq < oldest->seq))
        oldest = &q;
    }
    if (oldest == nullptr) {
      stats_.dropped++;
      return Status::kQueueFull;
    }
    const uint16_t evicted = oldest->ticket;
    forget_req(*oldest);  // the frame bytes are wiped too
    stats_.dropped++;
    notify(LineOwner::kMaster, LineNoteKind::kDone, evicted, Status::kCancelled);
  }
  Req *slot = nullptr;
  for (Req &q : queue_) {
    if (!q.used) {
      slot = &q;
      break;
    }
  }
  if (slot == nullptr)
    return Status::kQueueFull;
  *slot = tmp;
  slot->used = true;
  slot->ticket = next_ticket_++;
  if (next_ticket_ == 0)
    next_ticket_ = 1;
  slot->seq = seq_++;
  slot->at = now;
  slot->r.frame = ByteView(slot->bytes, slot->len);
  return slot->ticket;
}

void LineScheduler::cancel(uint16_t ticket, ms_t now) {
  now = mono(now);
  // ---- Phase 5: withdraw a mode ask that is not granted yet.
  for (ModeAsk &ask : asks_) {
    if (ask.used && ask.ticket == ticket) {
      ask.used = false;
      return;
    }
  }
  for (Req &q : queue_) {
    if (q.used && q.ticket == ticket) {
      forget_req(q);  // fixm (review 2 F7): the frame bytes are wiped too
      return;
    }
  }
  if (slot_.used && slot_.ticket == ticket)
    to_grace(now, false);
}

Status LineScheduler::submit_image_ack(uint8_t zone, uint8_t uid, uint8_t image_id, uint8_t status, bool last_file, ms_t now) {
  now = mono(now);
  if (img_pending_ && img_f407_written_) {
    // A new pair first flushes the F4-10 of the last one (arb:834).
    (void) write_bytes(ByteView(img_f410_, sizeof(img_f410_)), now);
    img_pending_ = false;
  }
  img_f410_due_set_ = false;
  // F4-07: 0D F4 07 00 01 04 <zone> <uid> <id> <status> <crc lo> <crc hi> 0A (py_visonic_message_handling.py:982-994).
  // The zone goes out in BCD: pyvisonic formats the zone number in decimal and reads it as hex.
  const uint8_t bcd = static_cast<uint8_t>(((zone / 10) << 4) | (zone % 10));
  const uint8_t body7[] = {0xF4, 0x07, 0x00, 0x01, 0x04, bcd, uid, image_id, status};
  const uint8_t body10[] = {0xF4, 0x10, 0x00, 0x01, 0x04, 0x00, bcd, uid, image_id};
  const auto build = [](const uint8_t *body, uint8_t *out) {
    uint16_t crc = 0;
    for (size_t i = 0; i < 9; i++) {
      crc = static_cast<uint16_t>(crc ^ (body[i] << 8));
      for (int k = 0; k < 8; k++)
        crc = (crc & 0x8000) != 0 ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
    out[0] = 0x0D;
    std::memcpy(out + 1, body, 9);
    out[10] = static_cast<uint8_t>(crc & 0xFF);
    out[11] = static_cast<uint8_t>(crc >> 8);
    out[12] = 0x0A;
  };
  build(body7, img_f407_);
  build(body10, img_f410_);
  img_pending_ = true;
  img_f407_written_ = false;
  img_due_ = now + kImageAckDelayMs;
  img_last_file_ = last_file;
  return Status::kOk;
}

// ---------------------------------------------------------------------------- modes

Result<uint16_t> LineScheduler::request_session(LineOwner holder, LoginSpender spender, ms_t now) {
  now = mono(now);
  if (holder != LineOwner::kConfig && holder != LineOwner::kCloud)
    return Status::kBadArgument;
  if (mode_ == Mode::kSession && holder_ == holder && holder == LineOwner::kConfig) {
    stats_.never++;  // one engine operation at a time (matrix C)
    return Status::kBadArgument;
  }
  for (ModeAsk &ask : asks_) {
    if (ask.used)
      continue;
    ask = ModeAsk();
    ask.used = true;
    ask.ticket = next_ticket_++;
    if (next_ticket_ == 0)
      next_ticket_ = 1;
    ask.holder = holder;
    ask.spender = spender;
    ask.at = now;
    return ask.ticket;
  }
  return Status::kBusy;
}

Result<uint16_t> LineScheduler::request_master_download(ms_t now) {
  now = mono(now);
  if (mode_ == Mode::kMasterDownload) {
    stats_.never++;  // one master, one login per stay (matrix C)
    return Status::kBadArgument;
  }
  for (ModeAsk &ask : asks_) {
    if (ask.used)
      continue;
    ask = ModeAsk();
    ask.used = true;
    ask.ticket = next_ticket_++;
    if (next_ticket_ == 0)
      next_ticket_ = 1;
    ask.holder = LineOwner::kMaster;
    ask.spender = LoginSpender::kMaster;
    ask.master = true;
    ask.at = now;
    return ask.ticket;
  }
  return Status::kBusy;
}

// The release (section 6.1): four steps, nothing awaited, nothing that can be full.
const char *line_release_name(LineRelease why) {
  switch (why) {
    case LineRelease::kNone: return "none";
    case LineRelease::kHolderDone: return "holder done";
    case LineRelease::kCommand: return "command";
    case LineRelease::kPark: return "park";
    case LineRelease::kWatchdogIdle: return "idle watchdog";
    case LineRelease::kWatchdogHold: return "hold watchdog";
    case LineRelease::kMasterStopped: return "master stopped";
    case LineRelease::kMasterProblem: return "master problem";
    case LineRelease::kStaleGrant: return "stale grant";
    case LineRelease::kCloudDown: return "cloud down";
    case LineRelease::kCloudPaused: return "cloud paused";
    case LineRelease::kCount: break;
  }
  return "?";
}

void LineScheduler::release_session(ms_t now, bool exit_written, LineRelease why) {
  now = mono(now);
  if (mode_ == Mode::kNone)
    return;
  last_release_.why = why;
  last_release_.holder = holder_;
  last_release_.ticket = mode_ticket_;
  last_release_.at = now;
  last_release_.held_ms = now - mode_at_;
  releases_++;
  // integration: a session or download ended. Not the cloud's own session: its download frames
  // only read (its writes are counted where they are written), and counting its end expired the
  // download cache at the end of the very cycle that had just filled it.
  if (holder_ != LineOwner::kCloud)
    panel_changes_++;
  hold_master_ = mode_ == Mode::kMasterDownload;
  mode_ = Mode::kNone;
  holder_ = LineOwner::kLine;
  session_end_known_ = true;
  session_end_ = now;
  hold_open_ = true;
  next_settle_poll_ = now + kSettlePollFirstMs;
  exit_owed_ = !exit_written;
  if (slot_.used)
    to_grace(now, false);
}

// ---- Phase 5
void LineScheduler::request_state(ms_t now) {
  now = mono(now);
  if (now < next_state_ask_)
    return;
  next_state_ask_ = now + kSettlePollMs;
  notify(LineOwner::kMaster, LineNoteKind::kSettlePoll, 0, Status::kOk);
}

void LineScheduler::stamp_session_end(ms_t now) {
  now = mono(now);
  session_end_known_ = true;
  session_end_ = now;
}

void LineScheduler::set_restart_wait(bool waiting, ms_t now) {
  (void) now;
  restart_wait_ = waiting;
  command_in_wait_ = false;
  if (waiting)
    clear_queue(false, now);
}

void LineScheduler::park(ms_t now) {
  now = mono(now);
  if (parked_)
    return;
  const uint16_t ticket = mode_ticket_;
  const LineOwner holder = holder_;
  const bool held = mode_ != Mode::kNone;
  release_session(now, false, LineRelease::kPark);
  if (held)
    notify(holder, LineNoteKind::kReleased, ticket, Status::kCancelled);
  parked_ = true;
  park_until_ = now + kParkWaitMs;
  clear_queue(false, now);
}

void LineScheduler::clear_queue(bool keep_master, ms_t now) {
  (void) now;
  for (Req &q : queue_) {
    if (!q.used || (keep_master && q.r.owner == LineOwner::kMaster))
      continue;
    forget_req(q);  // fixm (review 2 F7): the frame bytes are wiped too
    notify(q.r.owner, LineNoteKind::kDone, q.ticket, Status::kCancelled);
  }
}

bool LineScheduler::spend_token(LoginSpender spender) {
  uint8_t need = 1;
  if (spender == LoginSpender::kUser)
    need = kLoginReserveUser + 1;
  else if (spender == LoginSpender::kAuto || spender == LoginSpender::kCloud)
    need = kLoginReserveAuto + 1;
  if (tokens_ < need)
    return false;
  // Written before the spend (section 8): a write that fails means no login.
  if (save_login_budget(store_, LoginBudgetRecord{static_cast<uint8_t>(tokens_ - 1)}) != Status::kOk)
    return false;
  tokens_--;
  stats_.logins++;
  return true;
}

void LineScheduler::refill(ms_t now) {
  if (now < refill_at_)
    return;
  if (mode_ != Mode::kNone || image_stream(now))
    return;  // a refill write is put off while a mode is held or an image streams
  refill_at_ = now + kLoginRefillMs;
  if (tokens_ < kLoginBudgetCap && save_login_budget(store_, LoginBudgetRecord{static_cast<uint8_t>(tokens_ + 1)}) == Status::kOk) {
    tokens_++;
    notify(LineOwner::kMaster, LineNoteKind::kRefill, 0, Status::kOk);
  }
}

// The grant conditions of section 6.1 (and 6.3 for the master), with matrix C.
bool LineScheduler::grant_conditions(const ModeAsk &ask, ms_t now, Status *why) const {
  *why = Status::kBusy;
  const ModeKind kind = ask.master ? ModeKind::kMasterDownload : ask.holder == LineOwner::kCloud ? ModeKind::kCloudSession : ModeKind::kConfigSession;
  // Condition 1 (S3): positively disarmed, idle and fresh. Not safe is final.
  const bool fresh = state_.s3_known() && now - state_.s3_at() <= grant_age_;
  if (state_.s3_known() && !state_safe(now, ~static_cast<ms_t>(0)) && state_.s3_status() != PartitionStatus::kInstaller &&
      state_.s3_status() != PartitionStatus::kDownloading) {
    *why = matrix_c(kind, ModeColumn::kNotSafe) == ModeVerdict::kDrop ? Status::kCancelled : Status::kRefused;
    return false;
  }
  if (!state_.s3_known()) {
    *why = Status::kRefused;
    return false;
  }
  // Condition 2: the master's mode.
  const MasterMode m = state_.mode();
  if (!ask.master && m != MasterMode::kPowerlink && m != MasterMode::kStandardPlus) {
    *why = kind == ModeKind::kCloudSession ? Status::kCancelled : Status::kRefused;
    return false;
  }
  if (parked_) {
    *why = Status::kRefused;
    return false;
  }
  // Matrix C on what is active now.
  const auto column_verdict = [&]() {
    if (flood_ == Flood::kSilent)
      return matrix_c(kind, ModeColumn::kFlood);
    if (restart_wait_ || !line_up_)
      return matrix_c(kind, ModeColumn::kWaitOrNoLink);
    if (mode_ == Mode::kMasterDownload)
      return matrix_c(kind, ModeColumn::kMDl);
    if (mode_ == Mode::kSession)
      return matrix_c(kind, holder_ == LineOwner::kCloud ? ModeColumn::kSCld : ModeColumn::kSCfg);
    if (image_stream(now))
      return matrix_c(kind, ModeColumn::kImage);
    if (session_end_known_ && now < session_end_ + kSessionGapMs)
      return matrix_c(kind, ModeColumn::kAfter);
    if (!ask.master && m == MasterMode::kStandard)
      return matrix_c(kind, ModeColumn::kStd);
    return matrix_c(kind, ModeColumn::kIdle);
  };
  const ModeVerdict v = column_verdict();
  if (v == ModeVerdict::kRefuse || v == ModeVerdict::kNever) {
    *why = Status::kRefused;
    return false;
  }
  if (v == ModeVerdict::kDrop) {
    *why = Status::kCancelled;
    return false;
  }
  if (v == ModeVerdict::kDefer)
    return false;
  // Condition 1 again: the state must be fresh, else the master is asked for one.
  if (!fresh) {
    *why = Status::kTimeout;  // only stale: ask for a state
    return false;
  }
  // Condition 7: the settle time. An installer reading waits.
  if (state_.s3_status() == PartitionStatus::kInstaller || state_.s3_status() == PartitionStatus::kDownloading)
    return false;
  // Conditions 3 and 4: no silence, the slot empty, nothing owed, no command queued.
  if (line_silent(now) || slot_.used || ack_count_ != 0 || exit_owed_ || img_pending_)
    return false;
  if (count(LineOwner::kMaster, true) != 0)
    return false;
  // A request queued before the grant goes first (NORMAL order).
  for (const Req &q : queue_) {
    if (q.used && q.cls == TxClass::kNormal && q.at <= ask.at)
      return false;
  }
  // Condition 5: a quiet line.
  if (now - last_rx_ < kSessionQuietMs || reader_.pending() != 0)
    return false;
  // Condition 6: the gap.
  if (session_end_known_ && now < session_end_ + kSessionGapMs)
    return false;
  // Condition 8: a token (spent at the grant).
  uint8_t need = 1;
  if (ask.spender == LoginSpender::kUser)
    need = kLoginReserveUser + 1;
  else if (ask.spender == LoginSpender::kAuto || ask.spender == LoginSpender::kCloud)
    need = kLoginReserveAuto + 1;
  if (tokens_ < need)
    return false;
  return true;
}

void LineScheduler::check_modes(ms_t now) {
  // Asks waiting for a grant.
  for (ModeAsk &ask : asks_) {
    if (!ask.used)
      continue;
    Status why = Status::kBusy;
    if (grant_conditions(ask, now, &why)) {
      // fixc (review 2, M3b): the cloud's token is spent when its login is written
      // (write_request), so a grant that ends with no login on the wire costs nothing.
      // grant_conditions has checked that the token is there.
      if (ask.spender != LoginSpender::kCloud && !spend_token(ask.spender)) {
        if (now - ask.at >= kSessionGrantWaitMs) {
          ask.used = false;
          notify(ask.holder, LineNoteKind::kGrantFailed, ask.ticket, Status::kBusy);
        }
        continue;
      }
      ask.used = false;
      mode_ = ask.master ? Mode::kMasterDownload : Mode::kSession;
      mode_logins_ = 0;
      holder_ = ask.holder;
      mode_ticket_ = ask.ticket;
      mode_at_ = now;
      mode_last_activity_ = now;
      notify(ask.holder, LineNoteKind::kGranted, ask.ticket, Status::kOk);
      continue;
    }
    if (why == Status::kTimeout && now >= next_state_ask_) {
      next_state_ask_ = now + kSettlePollMs;
      notify(LineOwner::kMaster, LineNoteKind::kSettlePoll, 0, Status::kOk);
    }
    if (why == Status::kRefused || why == Status::kCancelled) {
      ask.used = false;
      notify(ask.holder, LineNoteKind::kGrantFailed, ask.ticket, why == Status::kCancelled ? Status::kCancelled : Status::kRefused);
      continue;
    }
    const ms_t limit = ask.holder == LineOwner::kCloud ? kCloudMaxDeferMs : ask.master ? kMasterDownloadMaxHoldMs : kSessionGrantWaitMs;
    if (now - ask.at >= limit) {
      ask.used = false;
      notify(ask.holder, LineNoteKind::kGrantFailed, ask.ticket, ask.holder == LineOwner::kCloud ? Status::kCancelled : Status::kBusy);
    }
  }
  // Watchdogs of a held mode.
  if (mode_ != Mode::kNone) {
    const LineOwner holder = holder_;
    const uint16_t ticket = mode_ticket_;
    bool release = false;
    LineRelease why = LineRelease::kWatchdogHold;
    if (mode_ == Mode::kMasterDownload) {
      release = now - mode_at_ >= kMasterDownloadMaxHoldMs;
    } else if (holder_ == LineOwner::kConfig) {
      release = now - mode_at_ >= kSessionMaxHoldMs;
    } else {
      release = now - mode_last_activity_ >= kCloudSessionIdleMs || now - mode_at_ >= kCloudSessionMaxHoldMs;
      if (now - mode_at_ < kCloudSessionMaxHoldMs)
        why = LineRelease::kWatchdogIdle;
    }
    if (release) {
      const bool had_slot = slot_.used && slot_.owner == holder;
      release_session(now, false, why);
      if (had_slot)
        notify(holder, LineNoteKind::kDone, ticket, Status::kTimeout);
      notify(holder, LineNoteKind::kReleased, ticket, Status::kTimeout);
    }
  }
}

void LineScheduler::end_hold_if_normal(ms_t now) {
  if (!hold_open_)
    return;
  if (now >= session_end_ + kPostSessionHoldMs || parked_) {
    hold_open_ = false;
    return;
  }
  const PartitionStatus s = state_.status();
  if (state_.state_known() && state_.state_at() >= session_end_ + kInstallerLateMs && s != PartitionStatus::kInstaller &&
      s != PartitionStatus::kDownloading) {
    hold_open_ = false;
    return;
  }
  if (now >= next_settle_poll_ && !hold_master_) {
    // Phase 3b: after its own download the master asks for the state itself (B9), as
    // pyvisonic does; the scheduler adds no poll of its own there.
    next_settle_poll_ = now + kSettlePollMs;
    notify(LineOwner::kMaster, LineNoteKind::kSettlePoll, 0, Status::kOk);
  }
}

// ---------------------------------------------------------------------------- receive

void LineScheduler::on_bytes(ByteView bytes, ms_t now) {
  now = mono(now);
  last_rx_ = now;
  reader_.feed(bytes, now, *this);
  pump(now);
}

void LineScheduler::on_read(const PanelReadEvent &event) {
  const ms_t now = now_;
  if (event.what == PanelRead::kOverlong)
    return;
  if (event.what == PanelRead::kDamaged) {
    if (event.counts_as_fault)
      stats_.checksum_faults++;
  }
  // Step 2: the acknowledgement, owed before any handler runs. Never in flood silence (S11).
  if (event.ack_owed && flood_ != Flood::kSilent && !(restart_wait_ && !command_in_wait_)) {
    if (ack_count_ == kAckRingCap) {
      ack_head_ = (ack_head_ + 1) % kAckRingCap;
      ack_count_--;
      stats_.acks_dropped++;
    }
    OwedAck &a = acks_[(ack_head_ + ack_count_) % kAckRingCap];
    const MasterMode m = state_.mode();
    const bool plink = m == MasterMode::kStandardPlus || m == MasterMode::kPowerlink;
    a.plain = event.ack_plain || !plink || mode_ == Mode::kMasterDownload || event.frame.size < 2 || event.frame[1] < 0x40;
    a.at = now;
    ack_count_++;
  }
  if (event.what == PanelRead::kFrame || event.what == PanelRead::kUnknownFrame)
    dispatch(event.frame, now);
  else if (event.what == PanelRead::kDamaged)
    notify(LineOwner::kMaster, LineNoteKind::kFrame, 0, Status::kMalformed, event.frame);  // for the master's fault count
}

void LineScheduler::dispatch(ByteView frame, ms_t now) {
  const uint8_t type = frame[1];
  // Step 1: the flood counter, in 100 ms slots of the last 30 s.
  flood_roll(now);
  uint8_t &all = flood_all_[flood_slot_ % kFloodAllSlots];
  if (all != 0xFF)
    all++;
  if (type == 0xA5 || (type == 0xB0 && frame.size > 3 && (frame[3] == 0x24 || frame[3] == 0x39))) {
    uint8_t &target = flood_target_[flood_slot_ % kFloodSlots];
    if (target != 0xFF)
      target++;
  }
  if (type == 0xF4) {
    last_f4_ = now;
    if (frame.size > 2 && frame[2] == 0x03 && !stream_) {
      stream_ = true;
      stream_start_ = now;
    }
  }
  if (type == 0x02 && img_pending_ && img_f407_written_) {
    // The ACK that releases F4-10 (section 2, "what still cannot be told apart"). It leaves
    // at the next 10 ms poll after the answer (parity.md T18b), from pump().
    if (!img_f410_due_set_) {
      img_f410_due_set_ = true;
      img_f410_due_ = poll_at(now);
      // Integration: and never inside the minimum gap after F4-07 (D1-3.1.1, MO-22: 150 ms).
      const ms_t gap = type_known_ ? kMinGapMs : kMinGapUnknownMs;
      if (img_f410_due_ < img_f407_at_ + gap)
        img_f410_due_ = img_f407_at_ + gap;
    }
    return;
  }
  // Step 4a: the mode holder.
  if (mode_ != Mode::kNone && is_session_class(type)) {
    mode_last_activity_ = now;
    // Phase 3b: the holder's own request in the slot is answered here too (the master's
    // block read waits for its 3F, a command for its ACK).
    if (slot_.used && slot_.owner == holder_) {
      if (type == 0x02) {
        slot_.panel_acked = true;
        if (slot_.matcher == nullptr)
          close_slot(now, Status::kOk);
      } else if (slot_.matcher != nullptr && slot_.matcher(slot_.ctx, frame)) {
        close_slot(now, Status::kOk);
      }
    }
    notify(holder_, LineNoteKind::kReply, mode_ticket_, Status::kOk, frame);
    return;
  }
  bool claimed = false;
  LineOwner claimed_by = LineOwner::kLine;
  if (type == 0x02) {
    // A panel ACK belongs to the last non-ACK frame written.
    if (slot_.used && slot_.ticket == last_nonack_ticket_) {
      slot_.panel_acked = true;
      notify(slot_.owner, LineNoteKind::kPanelAck, slot_.ticket, Status::kOk);
      if (slot_.matcher == nullptr)
        close_slot(now, Status::kOk);
    } else if (last_nonack_ticket_ != 0) {
      notify(last_nonack_owner_, LineNoteKind::kPanelAck, last_nonack_ticket_, Status::kOk);
    }
    claimed = true;
    claimed_by = last_nonack_owner_;
  } else if (type == 0x08 && last_nonack_ticket_ != 0 && !(slot_.used && slot_.matcher != nullptr && slot_.matcher(slot_.ctx, frame))) {
    // Access denied belongs to the last non-ACK frame written (mh:238-239). Within the grace
    // of a pre-emption it may answer the request that was pre-empted (section 2).
    const bool late = preempted_any_ && now - last_preempt_ <= kLateReplyGraceMs;
    claimed = true;
    claimed_by = last_nonack_owner_;
    notify(last_nonack_owner_, LineNoteKind::kReply, last_nonack_ticket_, Status::kRefused, frame, late);
    if (slot_.used && slot_.ticket == last_nonack_ticket_)
      close_slot(now, Status::kRefused);
  } else if (slot_.used && slot_.matcher != nullptr && slot_.matcher(slot_.ctx, frame)) {
    // Step 4b: the slot's owner.
    claimed = true;
    claimed_by = slot_.owner;
    slot_.replied = true;
    notify(slot_.owner, LineNoteKind::kReply, slot_.ticket, Status::kOk, frame);
    if (slot_.owner == LineOwner::kCloud) {
      const ms_t tail = type == 0xB0 ? kB0ReplyTailMs : kReplyTailMs;
      slot_.deadline = now + tail < slot_.hard ? now + tail : slot_.hard;
    } else {
      close_slot(now, Status::kOk);
    }
  } else {
    // Step 4c: a grace entry claims a late reply, and gives it to its owner only while it
    // is still deliverable.
    for (Grace &g : grace_) {
      if (!g.used || now > g.claim_until || g.matcher == nullptr || !g.matcher(g.ctx, frame))
        continue;
      claimed = true;
      claimed_by = g.owner;
      stats_.late_claimed++;
      if (now <= g.deliver_until)
        notify(g.owner, LineNoteKind::kReply, g.ticket, Status::kOk, frame);
      g.used = false;
      break;
    }
  }
  // Step 5: the master's decoder gets every data frame, and the control replies that are not
  // another owner's (section 2, step 5).
  if (!(claimed && claimed_by != LineOwner::kMaster && is_control_reply(frame)))
    notify(LineOwner::kMaster, LineNoteKind::kFrame, 0, Status::kOk, frame);
  // Step 6: the cloud gets a frame only as the owner of the slot or a grace entry (done above).
}

// ---------------------------------------------------------------------------- transmit

bool LineScheduler::write_bytes(ByteView frame, ms_t now) {
#if VCORE_OBSERVER
  (void) frame;
  (void) now;
  return false;
#else
  if (serial_.transmit(frame) != Status::kOk)
    return false;
  last_write_ = now;
  ack_check_at_ = now;
  poll_base_ = now;
  wrote_any_ = true;
  stats_.written++;
  return true;
#endif
}

bool LineScheduler::write_ack(ms_t now) {
  static const uint8_t kPlain[] = {0x0D, 0x02, 0xFD, 0x0A};
  static const uint8_t kPlink[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
  const OwedAck &a = acks_[ack_head_];
  const bool ok = a.plain ? write_bytes(ByteView(kPlain, sizeof(kPlain)), now) : write_bytes(ByteView(kPlink, sizeof(kPlink)), now);
  if (!ok)
    return false;
  ack_head_ = (ack_head_ + 1) % kAckRingCap;
  ack_count_--;
  last_ack_write_ = now;
  stats_.acks_written++;
  return true;
}

void LineScheduler::write_request(Req &req, ms_t now) {
  // S4 at the write: inside a mode nothing but the holder's frames.
  if (mode_ != Mode::kNone && req.r.owner != holder_) {
    stats_.s4_blocked++;
    return;
  }
  // ---- Phase 5: a frame of a session is never written once its session is over (a
  // release from a cancel, the watchdog, park). A login would open a session nobody holds.
  // ---- Integration: except an EXIT, and the master's own frames that are not a login. An
  // EXIT takes the panel out of its download mode (boot-recovery.md B5): the master queues it
  // just before it releases its download, and losing it leaves the panel in that mode. The
  // master's reset sequence (EXIT, STOP, INIT) is queued the same way and the master waits
  // for it. A login is still dropped, whoever wrote it. An EXIT written outside the session
  // settles the owed one.
  const bool exit_frame = req.r.frame.size > 1 && req.r.frame[1] == 0x0F;
  const bool keep = exit_frame || (req.r.owner == LineOwner::kMaster && !req.r.login);
  if (exit_frame && mode_ == Mode::kNone)
    exit_owed_ = false;
  if (req.r.session && mode_ == Mode::kNone && !keep) {
    forget_req(req);  // fixm (review 2 F7): the frame bytes are wiped too
    stats_.dropped++;
    notify(req.r.owner, LineNoteKind::kDone, req.ticket, Status::kCancelled);
    return;
  }
  // ---- fixh (config-ha review F11): the login and the writes of the config engine's own
  // session were judged at the grant. A decode since then that reads armed, arming, a delay,
  // a test, an alarm or the siren stops them here, at the wire. Installer and downloading are
  // what the session itself looks like, and an aged state is expected inside it: neither
  // stops them.
  if ((req.r.kind == LineKind::kGWr || req.r.login) && req.r.session && mode_ == Mode::kSession && req.r.owner == LineOwner::kConfig &&
      req.r.owner == holder_) {
    const PartitionStatus st = state_.status();
    const bool ours = st == PartitionStatus::kDisarmed || st == PartitionStatus::kInstaller || st == PartitionStatus::kDownloading;
    if (!state_.state_known() || !ours || state_.partition().siren || state_.partition().alarm != AlarmType::kNone) {
      req.used = false;
      stats_.refused++;
      notify(req.r.owner, LineNoteKind::kDone, req.ticket, Status::kRefused);
      return;
    }
  }
  // S3 again at the write: a config request that waited behind the slot or a delay is
  // written only if the state still allows it.
  if ((req.r.kind == LineKind::kGWr || req.r.kind == LineKind::kGRd) && !(req.r.session && mode_ == Mode::kSession)) {
    const PartitionStatus st = state_.status();
    const bool ok = req.r.kind == LineKind::kGWr
                        ? state_safe(now, kStateFreshMs)
                        : state_.state_known() && st != PartitionStatus::kEntryDelay && st != PartitionStatus::kEntryDelayInstant &&
                              st != PartitionStatus::kArmingAway && st != PartitionStatus::kArmingHome && st != PartitionStatus::kUserTest &&
                              st != PartitionStatus::kInstaller && st != PartitionStatus::kDownloading && !state_.partition().siren &&
                              state_.partition().alarm == AlarmType::kNone;
    if (!ok) {
      forget_req(req);  // fixm (review 2 F7): the frame bytes are wiped too
      stats_.refused++;
      notify(req.r.owner, LineNoteKind::kDone, req.ticket, Status::kRefused);
      return;
    }
  }
  if (req.r.login && !req.r.session) {
    stats_.refused++;
    return;  // a login outside a granted mode is never written
  }
  // Phase 3b: every login frame takes a token. The grant took one for the first of its
  // stay; a second inside the same stay (pyvisonic's DOWNLOAD_DL after PANEL_DETAILS) takes
  // its own, written before it, or it is not written.
  if (req.r.login && mode_ == Mode::kMasterDownload && mode_logins_++ > 0 && !spend_token(LoginSpender::kMaster)) {
    forget_req(req);  // fixm (review 2 F7): the frame bytes are wiped too
    stats_.refused++;
    notify(req.r.owner, LineNoteKind::kDone, req.ticket, Status::kBusy);
    return;
  }
  // fixc (review 2, M3b): the cloud's login takes its token here, written before it.
  if (req.r.login && mode_ == Mode::kSession && holder_ == LineOwner::kCloud && !spend_token(LoginSpender::kCloud)) {
    req.used = false;
    stats_.refused++;
    notify(req.r.owner, LineNoteKind::kDone, req.ticket, Status::kBusy);
    return;
  }
  if (!write_bytes(req.r.frame, now))
    return;
  if (req.r.kind == LineKind::kMCmd || req.r.kind == LineKind::kGWr || req.r.kind == LineKind::kCArm || req.r.kind == LineKind::kCWr)
    panel_changes_++;  // integration: a command or a write reached the panel
  forget_req(req);  // fixm (review 2 F7): the frame bytes are wiped too
  const bool expects = req.r.matcher != nullptr || req.r.wait_ack;
  if (slot_.used) {
    to_grace(now, true);  // pre-emption (section 5.3), or the master's own sequence while it starts
    stats_.preempted++;
    preempted_any_ = true;
    last_preempt_ = now;
  }
  slot_ = Slot();
  slot_.used = true;
  slot_.ticket = req.ticket;
  slot_.owner = req.r.owner;
  slot_.kind = req.r.kind;
  slot_.matcher = req.r.matcher;
  slot_.ctx = req.r.matcher_ctx;
  slot_.wait_ack = req.r.wait_ack && req.r.matcher == nullptr;
  slot_.written_at = now;
  ms_t timeout = kMasterReplyTimeoutMs;
  if (req.r.owner == LineOwner::kCloud)
    timeout = kCloudReplyTimeoutMs;
  else if (req.r.owner == LineOwner::kConfig)
    timeout = req.r.session ? kSessionReplyTimeoutMs : kConfigB0ReplyTimeoutMs;
  slot_.deadline = now + (expects ? timeout : (type_known_ ? kMinGapMs : kMinGapUnknownMs));
  slot_.hard = now + kCloudSlotHardMs;
  last_nonack_ticket_ = req.ticket;
  last_nonack_owner_ = req.r.owner;
  if (mode_ != Mode::kNone && req.r.owner == holder_)
    mode_last_activity_ = now;
  if (req.r.post_delay_ms != 0) {
    silent_until_ = now + req.r.post_delay_ms;
    ack_check_at_ = silent_until_;
    poll_base_ = silent_until_;
  }
  if (req.r.kind == LineKind::kMBaud && req.r.baud_to_38400) {
    baud_pending_ = true;
    baud_at_ = now + kBaudRerateMs;
    silent_until_ = now + kPostSendBaudMs;
    ack_check_at_ = silent_until_;
    poll_base_ = silent_until_;
  }
  if (restart_wait_ && req.r.kind == LineKind::kMCmd)
    command_in_wait_ = true;
  notify(req.r.owner, LineNoteKind::kWritten, req.ticket, Status::kOk);
}

void LineScheduler::to_grace(ms_t now, bool preempted) {
  if (!slot_.used)
    return;
  if (slot_.matcher != nullptr) {
    Grace *g = &grace_[0];
    for (Grace &e : grace_) {
      if (!e.used) {
        g = &e;
        break;
      }
      if (e.claim_until < g->claim_until)
        g = &e;
    }
    g->used = true;
    g->ticket = slot_.ticket;
    g->owner = slot_.owner;
    g->matcher = slot_.matcher;
    g->ctx = slot_.ctx;
    g->claim_until = now + kLateReplyGraceMs;
    g->deliver_until = preempted ? slot_.deadline : 0;
  }
  slot_ = Slot();
}

void LineScheduler::close_slot(ms_t now, Status status) {
  if (!slot_.used)
    return;
  // Phase 3b: the despatcher sees its awaited replies all in, and looks at its queue now.
  if ((slot_.matcher != nullptr || slot_.wait_ack) && now > ack_check_at_)
    ack_check_at_ = poll_at(now);
  const LineOwner owner = slot_.owner;
  const uint16_t ticket = slot_.ticket;
  if (status != Status::kOk)
    to_grace(now, false);
  else
    slot_ = Slot();
  notify(owner, LineNoteKind::kDone, ticket, status);
}

void LineScheduler::check_slot(ms_t now) {
  if (!slot_.used || now < slot_.deadline)
    return;
  if (slot_.matcher == nullptr && !slot_.wait_ack) {
    slot_ = Slot();  // no reply expected: the slot is free once the minimum gap has passed
    return;
  }
  close_slot(now, slot_.replied ? Status::kOk : Status::kTimeout);
}

// Phase 3b: when the acknowledgement at the head of the ring may leave under the spaced
// policy, as pyvisonic's despatcher sends it (py_visonic_despatcher.py:284-329):
//  * 150 ms after the last acknowledgement (its waittime, the "ACK recovery");
//  * while it waits for replies it polls its queue every 10 ms from the write (or from the
//    end of the write's post-send delay): an acknowledgement owed then leaves at the next poll,
//    and skips the minimum gap (a PowerMaster's only);
//  * otherwise it looked at its queue once after the write and then sleeps out the gap: an
//    acknowledgement owed by then leaves at that look, a later one when the gap is over.
ms_t LineScheduler::poll_at(ms_t t) const {
  if (t <= poll_base_)
    return poll_base_;
  return poll_base_ + ((t - poll_base_ + 9) / 10) * 10;
}

ms_t LineScheduler::spaced_ack_due() const {
  const ms_t owed = acks_[ack_head_].at;
  ms_t due = owed;
  if (wrote_any_) {
    const ms_t gap = type_known_ ? kMinGapMs : kMinGapUnknownMs;
    const bool awaiting = slot_.used && (slot_.matcher != nullptr || slot_.wait_ack);
    if (type_known_ && awaiting)
      due = poll_at(owed);
    else if (type_known_ && owed <= ack_check_at_)
      due = owed > poll_base_ ? poll_at(owed) : poll_base_;
    else if (owed < last_write_ + gap)
      due = last_write_ + gap;
  }
  if (stats_.acks_written != 0 && due < last_ack_write_ + kAckSpacingMs)
    due = last_ack_write_ + kAckSpacingMs;
  return due;
}

bool LineScheduler::image_ack_due(ms_t now) const {
  return img_pending_ && !img_f407_written_ && now >= img_due_;
}

// F6: F4-07 is owed, the line would let it go (the same conditions as its write in
// pump()), and it falls due inside one minimum gap from now.
bool LineScheduler::f407_imminent(ms_t now) const {
  const ms_t gap = type_known_ ? kMinGapMs : kMinGapUnknownMs;
  return img_pending_ && !img_f407_written_ && img_due_ < now + gap && !slot_.used && mode_ != Mode::kMasterDownload &&
         mode_ != Mode::kSession && !restart_wait_ && line_up_ && !parked_ && now >= silent_until_ && !baud_pending_;
}

bool LineScheduler::may_write_now(const Req &req, Verdict verdict, ms_t now) const {
  const ms_t gap = type_known_ ? kMinGapMs : kMinGapUnknownMs;
  if (wrote_any_ && now - last_write_ < gap)
    return false;
  // Phase 3b: after the replies a write waited for are in, the despatcher writes at its next
  // 10 ms poll, not at the instant the reply arrived (py_visonic_despatcher.py:305-380).
  if (wrote_any_ && now < ack_check_at_)
    return false;
  // Integration: an owed F4-07 that falls due inside one gap from now goes first. A request
  // written now would push it past T-A06 (seen end to end: an arm 98 ms after the last image
  // byte, F4-07 at 264 ms, image_ack_late).
  if (img_pending_ && !img_f407_written_ && img_due_ < now + gap)
    return false;
  if (reader_.pending() != 0 && now - last_rx_ < kPartialFrameMs)
    return false;
  if ((req.r.owner == LineOwner::kCloud || req.r.owner == LineOwner::kConfig) && !req.r.session && now - last_rx_ < kQuietRxMs)
    return false;
  if (slot_.used) {
    // The master's own reset sequence while it starts is class 2 and does not wait (matrix A).
    if (req.r.kind == LineKind::kMRst && starting_ && slot_.owner == LineOwner::kMaster && slot_.kind != LineKind::kMCmd)
      return true;
    if (verdict != Verdict::kPreempt)
      return false;
    // Pre-emption: wait for the panel's ACK of the request in the slot, at most 500 ms.
    return slot_.panel_acked || now - slot_.written_at >= kPreemptAckWaitMs;
  }
  if (img_pending_ && img_f407_written_)
    return false;  // between F4-07 and F4-10 only acknowledgements
  return true;
}

void LineScheduler::pump(ms_t now) {
  now = mono(now);
  // Requests whose verdict has become a drop, or that waited past their limit.
  for (Req &q : queue_) {
    if (!q.used)
      continue;
    const Verdict v = verdict_for(q, now);
    bool drop = v == Verdict::kDrop || v == Verdict::kRefuse || v == Verdict::kNever;
    Status why = v == Verdict::kRefuse ? refuse_status(q, now) : Status::kCancelled;
    if (!drop && q.r.owner == LineOwner::kCloud && !q.r.session && now - q.at >= kCloudMaxDeferMs)
      drop = true;  // the cloud limit: dropped unacknowledged (G-C10)
    if (!drop && q.r.owner == LineOwner::kConfig && !q.r.session && now - q.at >= kConfigAdmitWaitMs) {
      drop = true;
      why = Status::kBusy;
    }
    if (drop) {
      forget_req(q);  // fixm (review 2 F7): the frame bytes are wiped too
      stats_.dropped++;
      notify(q.r.owner, LineNoteKind::kDone, q.ticket, why);
    }
  }
  for (int guard = 0; guard < 8; guard++) {
    if (flood_ == Flood::kSilent)
      return;  // S11: nothing at all
    const bool delay = now < silent_until_ || baud_pending_;
    // Acknowledgements first under the prompt policy; with the spaced policy they wait their
    // turn at class 2 and keep 150 ms between them, and a delay holds them.
    bool ack_ready = ack_count_ != 0 && (!restart_wait_ || command_in_wait_) && (line_up_ || wrote_any_ || restart_wait_);
    if (ack_ready && ack_policy_ == AckPolicy::kSpaced)
      ack_ready = !delay && now >= spaced_ack_due();
    // F6: an owed F4-07 that could go and falls due inside one gap from now goes
    // first; the ACK follows it one gap later. Otherwise the ACK would push F4-07 a whole gap
    // past T-A06 (seen: 224 ms and 541 ms against the panel's 250).
    if (ack_ready && f407_imminent(now))
      ack_ready = false;
    if (ack_ready && ack_policy_ == AckPolicy::kPrompt) {
      if (write_ack(now))
        continue;
    }
    if (delay)
      return;
    // The best request whose verdict is SEND or PRE-EMPT.
    Req *best = nullptr;
    Verdict best_v = Verdict::kSend;
    for (Req &q : queue_) {
      if (!q.used)
        continue;
      const Verdict v = verdict_for(q, now);
      if (v != Verdict::kSend && v != Verdict::kPreempt)
        continue;
      if (best == nullptr || q.cls < best->cls || (q.cls == best->cls && q.seq < best->seq)) {
        best = &q;
        best_v = v;
      }
    }
    bool before_ack = best != nullptr && (best->cls == TxClass::kVital || best->cls == TxClass::kImmediate);
    // fixm (MO-35): pyvisonic's queue is strictly by priority, IMMEDIATE before ACK. Its
    // despatcher writes an IMMEDIATE frame one gap after the last write even while it waits
    // for a reply, and the ACK goes after it (py_visonic_despatcher.py:305-334). Here the
    // slot defers that frame until the reply; inside the gap after our last write the ACK
    // waits behind it as upstream's does. After the gap it goes: an owed ACK is never held
    // for a reply that may take seconds.
    if (!before_ack && wrote_any_ && now - last_write_ < (type_known_ ? kMinGapMs : kMinGapUnknownMs))
      for (const Req &q : queue_)
        if (q.used && q.r.owner == LineOwner::kMaster && (q.cls == TxClass::kVital || q.cls == TxClass::kImmediate) &&
            verdict_for(q, now) == Verdict::kDefer) {
          before_ack = true;
          break;
        }
    if (ack_ready && !before_ack) {
      if (write_ack(now))
        continue;
    }
    if (exit_owed_ && (!wrote_any_ || now - last_write_ >= (type_known_ ? kMinGapMs : kMinGapUnknownMs))) {
      static const uint8_t kExit[] = {0x0D, 0x0F, 0xF0, 0x0A};
      if (write_bytes(ByteView(kExit, sizeof(kExit)), now))
        exit_owed_ = false;
      continue;
    }
    if (parked_)
      return;
    // The line is not ours: the image acknowledgement is dropped, not deferred (G-C21).
    if (img_pending_ && !img_f407_written_ && (mode_ == Mode::kMasterDownload || restart_wait_ || !line_up_))
      img_pending_ = false;
    // Integration: F4-10 keeps the minimum gap after whatever frame of ours went last (an
    // ACK owed just before it falls due).
    if (img_pending_ && img_f407_written_ && img_f410_due_set_ && now >= img_f410_due_ &&
        (!wrote_any_ || now - last_write_ >= (type_known_ ? kMinGapMs : kMinGapUnknownMs))) {
      if (write_bytes(ByteView(img_f410_, sizeof(img_f410_)), now)) {
        img_pending_ = false;
        img_f410_due_set_ = false;
        if (img_last_file_)
          stream_ = false;
      }
      continue;
    }
    if (image_ack_due(now) && !slot_.used && (!wrote_any_ || now - last_write_ >= kMinGapMs) && mode_ != Mode::kMasterDownload &&
        !restart_wait_ && line_up_) {
      if (mode_ == Mode::kSession)
        return;  // deferred to the release (matrix B, IMG x S-CFG and S-CLD)
      if (write_bytes(ByteView(img_f407_, sizeof(img_f407_)), now)) {
        img_f407_written_ = true;
        img_f407_at_ = now;
        img_f410_due_set_ = false;
      }
      continue;
    }
    if (best == nullptr || !may_write_now(*best, best_v, now))
      return;
    write_request(*best, now);
    if (best->used)
      return;  // held back at the write
  }
}

// ---------------------------------------------------------------------------- flood

// fixm (MO-20): the slots that time has passed are emptied.
void LineScheduler::flood_roll(ms_t now) {
  const ms_t slot = now / kFloodSlotMs;
  if (slot == flood_slot_)
    return;
  for (ms_t s = flood_slot_ + 1; s <= slot && s <= flood_slot_ + kFloodSlots; s++) {
    flood_target_[s % kFloodSlots] = 0;
    flood_all_[s % kFloodAllSlots] = 0;
  }
  flood_slot_ = slot;
}

void LineScheduler::check_flood(ms_t now, bool may_start) {
  const bool eligible = state_.mode() == MasterMode::kPowerlink && mode_ == Mode::kNone;
  if (!eligible && flood_ == Flood::kIdle) {
    flood_eligible_ = false;
    return;
  }
  if (!flood_eligible_ && eligible) {
    flood_eligible_ = true;
    flood_eligible_since_ = now;
  }
  flood_roll(now);
  const ms_t slot = flood_slot_;
  if (flood_ == Flood::kIdle) {
    if (!may_start || !flood_eligible_ || now - flood_eligible_since_ < kFloodWindowMs || count(LineOwner::kMaster, true) != 0 ||
        (slot_.used && slot_.kind == LineKind::kMCmd))
      return;
    // Each third of the window holds a third of the count (py_recovery.py:53-67).
    const ms_t per_part = kFloodSlots / 3;
    for (ms_t part = 0; part < 3; part++) {
      unsigned n = 0;
      for (ms_t s = 0; s < per_part; s++)
        n += flood_target_[(slot + kFloodSlots - part * per_part - s) % kFloodSlots];
      if (n < kFloodCount / 3)
        return;
    }
    flood_ = Flood::kSilent;
    flood_start_ = now;
    clear_queue(false, now);
    if (slot_.used)
      to_grace(now, false);
    ack_count_ = 0;
    img_pending_ = false;
    return;
  }
  const ms_t elapsed = now - flood_start_;
  unsigned recent = 0;
  for (ms_t s = 0; s < kFloodAllSlots; s++)
    recent += flood_all_[(slot + kFloodAllSlots - s) % kFloodAllSlots];
  if (elapsed >= kFloodSilenceMaxMs) {
    flood_ = Flood::kIdle;
    flood_eligible_ = false;
    notify(LineOwner::kMaster, LineNoteKind::kFloodEnd, 0, Status::kTimeout);
  } else if (elapsed >= kFloodSilenceMinMs && recent <= kFloodSettledCount) {
    flood_ = Flood::kIdle;
    flood_eligible_ = false;
    notify(LineOwner::kMaster, LineNoteKind::kFloodEnd, 0, Status::kOk);
  }
}

// ---------------------------------------------------------------------------- tick

void LineScheduler::tick(ms_t now) {
  now = mono(now);
  if (baud_pending_ && now >= baud_at_) {
    // Re-rate only when the transmitter is idle (core-contracts.md section 7).
    if (serial_.tx_idle() && serial_.set_baud(38400) == Status::kOk)
      baud_pending_ = false;
  }
  if (img_pending_ && img_f407_written_ && now - img_f407_at_ >= kImageAckStep2FallbackMs) {
    (void) write_bytes(ByteView(img_f410_, sizeof(img_f410_)), now);
    img_pending_ = false;
    img_f410_due_set_ = false;
    if (img_last_file_)
      stream_ = false;
  }
  if (stream_ && (now - last_f4_ >= kCaptureIdleMs || now - stream_start_ >= kCaptureCapMs))
    stream_ = false;
  if (parked_ && now >= park_until_)
    ack_count_ = 0;
  if (parked_ || flood_ == Flood::kSilent)
    img_pending_ = img_pending_ && img_f407_written_;  // no new image acknowledgement (G-C21)  // acknowledgements are written for at most the park wait
  check_slot(now);
  for (Grace &g : grace_) {
    if (g.used && now > g.claim_until)
      g.used = false;
  }
  check_flood(now, !flood_start_on_master_);
  end_hold_if_normal(now);
  check_modes(now);
  refill(now);
  pump(now);
}

bool LineScheduler::next_wake(ms_t *out) const {
  ms_t best = 0;
  bool any = false;
  const auto take = [&](ms_t at) {
    if (!any || at < best)
      best = at;
    any = true;
  };
  if (queued() != 0 || exit_owed_ || img_pending_) {
    // The moment the next frame may be written, if nothing but the pacing holds it; a
    // request held for another reason is looked at again 10 ms on.
    ms_t at = now_ + 10;
    if (wrote_any_) {
      ms_t earliest = last_write_ + (type_known_ ? kMinGapMs : kMinGapUnknownMs);
      if (ack_check_at_ > earliest)
        earliest = ack_check_at_;
      if (silent_until_ > earliest)
        earliest = silent_until_;
      if (earliest > now_)
        at = earliest;
    }
    take(at);
  }
  if (ack_count_ != 0)
    take(ack_policy_ == AckPolicy::kSpaced ? (spaced_ack_due() > now_ ? spaced_ack_due() : now_ + 1) : now_ + 1);
  for (const ModeAsk &ask : asks_) {
    if (ask.used)
      take(now_ + 10);
  }
  if (slot_.used)
    take(slot_.deadline);
  if (img_pending_ && img_f407_written_)
    take(img_f410_due_set_ ? img_f410_due_ : img_f407_at_ + kImageAckStep2FallbackMs);
  if (baud_pending_)
    take(baud_at_);
  if (mode_ != Mode::kNone || hold_open_)
    take(now_ + 100);
  if (flood_ == Flood::kSilent || flood_eligible_)
    take(now_ + 1000);
  // fixm (MO-48): a refill that is due but put off (a mode held, an image streaming) is
  // looked at again when that can have ended, not at a time already past: a wake in the
  // past that the tick does not clear has the caller tick again at once, without end.
  ms_t refill = refill_at_;
  if (refill <= now_ && mode_ != Mode::kNone)
    refill = now_ + 100;
  else if (refill <= now_ && image_stream(now_))
    refill = last_f4_ + kImageStreamHoldMs;
  take(refill);
  *out = best;
  return any;
}

}  // namespace vcore
