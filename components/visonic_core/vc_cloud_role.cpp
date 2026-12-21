// Mirrors the reference tree's pl31 arbiter module. The download cache
// and the code-read gate are new (vc_dl_cache.h, safety-gates.md G-C24).
#include "vc_cloud_role.h"

#include <cstring>

namespace vcore {

namespace {

const CloudMuteBody *const kNoBodies = nullptr;

uint16_t u16le(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

LineKind kind_of(ByteView payload) {
  switch (payload[1]) {
    case 0xA2:
      return LineKind::kCA2;
    case 0xAD:
      return LineKind::kCImg;
    case 0xA1:
      return LineKind::kCArm;
    case 0xB0:
      return payload[2] == 0x01 ? LineKind::kCB0 : LineKind::kCWr;
    default:
      return LineKind::kCDl;
  }
}

bool arm_mode_allowed(uint8_t mode) {
  // 00 disarm, 04 home, 05 away, 14 home instant, 15 away instant (py_visonic.py:77-79).
  return mode == 0x00 || mode == 0x04 || mode == 0x05 || mode == 0x14 || mode == 0x15;
}

}  // namespace

const CloudMuteList kCloudMuteBodies{kNoBodies, 0};

// ---------------------------------------------------------------------------- the gates

uint64_t CloudRole::hash_of(ByteView payload) {
  uint64_t h = 1469598103934665603ull;  // FNV-1a, 64 bits
  for (size_t i = 0; i < payload.size; i++) {
    h ^= payload[i];
    h *= 1099511628211ull;
  }
  return h;
}

bool CloudRole::mute_body_listed(ByteView payload) const {
  if (payload.size < 8 || payload[2] != 0x00 || payload[3] != 0x3E)
    return false;
  const size_t len = payload[4];
  if (payload.size < 5 + len)
    return false;
  for (size_t b = 0; b < flags_.mute_bodies.count; b++) {
    const CloudMuteBody &body = flags_.mute_bodies.bodies[b];
    if (body.len != len)
      continue;
    bool same = true;
    for (size_t i = 0; i < len && same; i++)
      same = body.care[i] == 0 || body.bytes[i] == payload[5 + i];
    if (same)
      return true;
  }
  return false;
}

bool CloudRole::flag_allows(const CloudVerdict &v, ByteView payload) const {
  switch (v.kind) {
    case CloudKind::kRead:
      return true;
    case CloudKind::kArm: {
      const uint8_t mode = payload[4];
      if (mode == 0x0B)
        return flags_.allow_mute;  // G-C25: never on the arm flag
      return arm_mode_allowed(mode) && flags_.allow_arm;  // G-C05 (and G-N24: for the cloud both flags are this one)
    }
    case CloudKind::kWrite:
      if (mute_body_listed(payload))
        return flags_.allow_mute;  // G-C25: a listed mute body only
      return flags_.allow_write;   // G-C06, every other 3E body included
    case CloudKind::kDownload:
      return flags_.allow_download;  // G-C07
    case CloudKind::kNone:
      return false;
  }
  return false;
}

// 0: holds no code. 1: some of the answer would hold a code. 2: all of it would.
int CloudRole::code_read(ByteView payload) const {
  const auto index_secret = [this](uint32_t index) {
    return map_gate_index(index) || (map_ != nullptr && map_->valid() && map_->is_secret_index(index));
  };
  if (payload[1] == 0xB0 && payload.size > 4 && payload[2] == 0x01 && (payload[3] == 0x35 || payload[3] == 0x42)) {
    const B0Items items = b0_request_items(payload);
    if (items.shape == B0Shape::kRange)
      return index_secret(items.items[0]) ? 2 : 0;
    // Integration (review 2, B1): items the gate cannot read are taken as codes (the total
    // gate fails closed).
    if (items.shape != B0Shape::kIndexes && items.shape != B0Shape::kTables)
      return 2;
    size_t secret = 0;
    for (size_t i = 0; i < items.count; i++)
      secret += index_secret(items.items[i]) ? 1 : 0;
    return secret == 0 ? 0 : secret == items.count ? 2 : 1;
  }
  // Integration (review 2, B1): an ask list (B0 01 17) that names a code-bearing sub-command
  // (35, 42) is a mixed read: its replies are judged record by record.
  if (payload[1] == 0xB0 && payload.size > 4 && payload[2] == 0x01 && payload[3] == 0x17) {
    for (size_t i = 4; i + 1 < payload.size; i++)
      if (payload[i] == 0x35 || payload[i] == 0x42)
        return 1;
    return 0;
  }
  if (payload[1] == 0x3E && payload.size >= 6) {
    const uint32_t addr = u16le(payload.data + 2);
    // fixc (review 2, M3c): the length is two bytes. The gate refuses 0 and a high byte; this
    // reads the whole field so that nothing rests on that alone.
    const uint32_t len = u16le(payload.data + 4);
    const uint32_t count = len != 0 ? len : 0x10000;
    // Addresses need the map. Without one nothing is known, so nothing may leave.
    const bool secret = map_ == nullptr || !map_->valid() || map_->is_secret_address(addr, count);
    return secret ? 2 : 0;
  }
  return 0;
}

bool CloudRole::sensitive_record(ByteView frame) const {
  if (frame.size < 6 || frame[1] != 0xB0 || (frame[3] != 0x35 && frame[3] != 0x42))
    return false;
  ByteView records[64];
  size_t count = 0;
  if (!b0_reply_records(frame, records, 64, &count))
    return false;
  if (count > 64)
    return true;  // more records than we can look at: treat as code-bearing
  for (size_t i = 0; i < count; i++) {
    if (records[i].size < 2)
      return true;
    const uint16_t index = u16le(records[i].data);
    if (map_gate_index(index) || (map_ != nullptr && map_->valid() && map_->is_secret_index(index)))
      return true;
  }
  return false;
}

// fixc (review 2, M3 and M3b): what a cloud login (09 or 24) that opens a real cycle must pass
// on top of S3 and the shared budget, which the scheduler checks at its grant.
//   * A 24 carries the build's own download code, both bytes, or it is not written. Without a
//     code in the build no 24 is written. So the cloud cannot walk the code (G-N07, S9).
//   * After a cloud login was denied (08), no cloud login for kCloudLoginDeniedHoldMs.
//   * Real cycles have an allowance of their own: kCloudCycleBurst, one more per
//     kCloudCycleRefillMs. It is spent when the login is written.
// A login refused here is dropped unacknowledged, as G-C08 has it.
bool CloudRole::login_allowed(ByteView payload, ms_t now) {
  if (payload[1] == 0x24) {
    const uint8_t *code = flags_.download_code;
    if (code == nullptr || payload.size < 6 || payload[4] != code[0] || payload[5] != code[1]) {
      drop(CloudDrop::kWrongCode);
      log_.text(LogLevel::kWarn, "cloud: a login without the build's download code was refused");
      return false;
    }
  }
  if (login_held_ && now < held_until_) {
    drop(CloudDrop::kLoginHeld);
    return false;
  }
  login_held_ = false;
  while (cycle_tokens_ < kCloudCycleBurst && now >= cycle_refill_at_) {
    cycle_tokens_++;
    cycle_refill_at_ += kCloudCycleRefillMs;
  }
  if (cycle_tokens_ == 0) {
    drop(CloudDrop::kCycleLimit);
    return false;
  }
  return true;
}

void CloudRole::drop(CloudDrop why) {
  last_drop_ = why;
  stats_.drops[static_cast<size_t>(why)]++;
}

// G-C11: a request the cloud sends again.
bool CloudRole::resend_check(ByteView payload, uint16_t msg_id, ms_t now) {
  for (Txn &t : txns_) {
    if (t.state == TxnState::kFree || t.msg_id != msg_id || !t.payload().equals(payload))
      continue;
    if (!t.written)
      return true;  // still waiting: the acknowledgement follows the write
    if (t.acked) {
      static const uint8_t plain[] = {0x0D, 0x02, 0xFD, 0x0A};
      static const uint8_t plink[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
      (void) link_.send_ack(msg_id, t.ack_form != 0 ? ByteView(plink, 5) : ByteView(plain, 4), now);
      stats_.acks_again++;
    } else {
      ack_synth(t, now);
    }
    return true;
  }
  const uint64_t h = hash_of(payload);
  for (const Recent &r : recent_) {
    if (!r.used || r.msg_id != msg_id || r.len != payload.size || r.hash != h)
      continue;
    if (r.kind != CloudKind::kRead || (r.answered && now - r.at < kCloudDedupeMs)) {
      static const uint8_t plain[] = {0x0D, 0x02, 0xFD, 0x0A};
      static const uint8_t plink[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
      (void) link_.send_ack(msg_id, r.ack_form != 0 ? ByteView(plink, 5) : ByteView(plain, 4), now);
      stats_.acks_again++;
      return true;
    }
    return false;  // a read never answered, or older than kCloudDedupeMs: written again
  }
  return false;
}

void CloudRole::remember(uint16_t msg_id, ByteView payload, CloudKind kind, bool answered, uint8_t ack_form, ms_t now) {
  Recent *slot = nullptr;
  for (Recent &r : recent_) {
    if (r.used && r.msg_id == msg_id) {
      slot = &r;
      break;
    }
  }
  if (slot == nullptr) {
    slot = &recent_[recent_next_];
    recent_next_ = (recent_next_ + 1) % kCloudRecentCap;
  }
  slot->used = true;
  slot->msg_id = msg_id;
  slot->len = static_cast<uint8_t>(payload.size);
  slot->hash = hash_of(payload);
  slot->kind = kind;
  slot->answered = answered;
  slot->ack_form = ack_form;
  slot->at = now;
}

// ---------------------------------------------------------------------------- the admit path

void CloudRole::on_cloud_request(ByteView payload, uint16_t msg_id, ms_t now) {
  now_ = now;
  stats_.requests++;
  log_.frame(LogLevel::kDebug, "cloud request", Redactor::cloud_payload(payload));
  if (resend_check(payload, msg_id, now))
    return;
  // G-C01 to G-C04: both readers must take it as exactly one frame (R-33, option D).
  const CloudVerdict v = cloud_classify(payload);
  if (!v.allowed() || !cloud_line_single(payload)) {
    drop(CloudDrop::kNotAllowed);
    log_.text(LogLevel::kWarn, "cloud: a request was refused and not acknowledged");
    return;
  }
  // G-C20: a cycle the cache answers stays off the panel.
  if (v.kind == CloudKind::kDownload && flags_.allow_download) {
    ByteView reply;
    const CacheAnswer answer = cache_.decide(payload, now, &reply);
    if (answer != CacheAnswer::kReal) {
      if (paused_) {
        drop(CloudDrop::kPaused);
        return;
      }
      if (flags_.dry_run) {
        drop(CloudDrop::kDryRun);
        return;
      }
      if (answer == CacheAnswer::kDrop) {
        drop(CloudDrop::kCacheMiss);
        return;
      }
      static const uint8_t plain[] = {0x0D, 0x02, 0xFD, 0x0A};
      if (!link_.send_ack(msg_id, ByteView(plain, 4), now))
        return;
      stats_.cache_answers++;
      remember(msg_id, payload, CloudKind::kDownload, true, 0, now);
      if (answer == CacheAnswer::kReply) {
        delayed_ = true;
        delayed_at_ = now + kCachedReplyDelayMs;
        delayed_len_ = static_cast<uint8_t>(reply.size);
        std::memcpy(delayed_frame_, reply.data, reply.size);
      }
      return;
    }
  }
  // G-C05, G-C06, G-C07, G-C25.
  if (!flag_allows(v, payload)) {
    drop(CloudDrop::kFlag);
    log_.text(LogLevel::kWarn, "cloud: a request its flag does not allow was refused and not acknowledged");
    return;
  }
  // G-C24.
  const int code = flags_.allow_code_reads ? 0 : code_read(payload);
  // G-C22, G-C14.
  if (paused_) {
    drop(CloudDrop::kPaused);
    return;
  }
  if (flags_.dry_run) {
    drop(CloudDrop::kDryRun);
    log_.frame(LogLevel::kWarn, "cloud dry run: would write", Redactor::cloud_payload(payload));
    return;
  }
  if (code == 2) {
    // Acknowledged, and no code-bearing data: it is not written (the one acknowledged case).
    const ByteView form = synth_ack(payload);
    if (link_.send_ack(msg_id, form, now)) {
      stats_.acks_no_data++;
      remember(msg_id, payload, v.kind, true, form.size == 5 ? 1 : 0, now);
    }
    return;
  }
  // fixc (M3, M3b): a login that would open a real cycle.
  if (v.kind == CloudKind::kDownload && (payload[1] == 0x09 || payload[1] == 0x24) && session_ticket_ == 0 &&
      !login_allowed(payload, now))
    return;
  Txn *t = new_txn(payload, msg_id, v.kind, now);
  if (t == nullptr) {
    drop(CloudDrop::kQueueFull);  // G-C09: dropped unacknowledged, the cloud resends
    return;
  }
  t->withhold = code == 1;
  stats_.admitted++;
  if (v.kind != CloudKind::kDownload) {
    submit(*t, now);
    return;
  }
  const uint8_t cls = payload[1];
  if (cls == 0x09 || cls == 0x24) {
    if (session_ticket_ != 0) {
      drop(CloudDrop::kSecondLogin);  // G-N10: one login per session
      finish(*t, now);
      return;
    }
    const Result<uint16_t> asked = line_.request_session(LineOwner::kCloud, LoginSpender::kCloud, now);
    if (!asked.ok()) {
      drop(CloudDrop::kScheduler);
      finish(*t, now);
      return;
    }
    session_ticket_ = asked.value;
    session_granted_ = false;
    t->state = TxnState::kAsking;
    return;
  }
  if (!session_held()) {
    drop(CloudDrop::kNoSession);  // matrix B: C-DL outside the cloud's session is dropped (G-C20)
    finish(*t, now);
    return;
  }
  submit_session_frame(*t, now);
}

CloudRole::Txn *CloudRole::new_txn(ByteView payload, uint16_t msg_id, CloudKind kind, ms_t now) {
  Txn *t = nullptr;
  for (Txn &x : txns_) {
    if (x.state == TxnState::kFree) {
      t = &x;
      break;
    }
  }
  Match *m = nullptr;
  for (Match &x : matches_) {
    if (!x.in_use && now >= x.free_at) {
      m = &x;
      break;
    }
  }
  if (t == nullptr || m == nullptr || payload.size > sizeof(m->bytes))
    return nullptr;
  *t = Txn();
  t->state = TxnState::kQueued;
  t->msg_id = msg_id;
  t->kind = kind;
  m->in_use = true;
  m->len = static_cast<uint8_t>(payload.size);
  std::memcpy(m->bytes, payload.data, payload.size);
  t->match = m;
  return t;
}

CloudRole::Txn *CloudRole::find(uint16_t ticket) {
  if (ticket == 0)
    return nullptr;
  for (Txn &t : txns_) {
    if (t.state != TxnState::kFree && t.state != TxnState::kAsking && t.ticket == ticket)
      return &t;
  }
  return nullptr;
}

// The session frame that the panel's next answer belongs to: the last one written.
CloudRole::Txn *CloudRole::session_txn() {
  Txn *best = nullptr;
  for (Txn &t : txns_) {
    if (t.state == TxnState::kSession && t.written && (best == nullptr || t.written_at >= best->written_at))
      best = &t;
  }
  return best;
}

bool CloudRole::cloud_matcher(const void *ctx, ByteView frame) {
  const Match *m = static_cast<const Match *>(ctx);
  return m != nullptr && cloud_is_reply(ByteView(m->bytes, m->len), frame);
}

void CloudRole::submit(Txn &t, ms_t now) {
  LineRequest r;
  r.owner = LineOwner::kCloud;
  r.origin = LineOrigin::kCloud;
  r.kind = kind_of(t.payload());
  r.frame = t.payload();
  r.matcher = &CloudRole::cloud_matcher;
  r.matcher_ctx = t.match;
  const Result<uint16_t> ticket = line_.submit(r, now);
  if (!ticket.ok()) {
    drop(ticket.status == Status::kQueueFull ? CloudDrop::kQueueFull : CloudDrop::kScheduler);
    finish(t, now);
    return;
  }
  t.ticket = ticket.value;
  t.state = TxnState::kQueued;
}

void CloudRole::submit_session_frame(Txn &t, ms_t now) {
  const uint8_t cls = t.payload()[1];
  LineRequest r;
  r.owner = LineOwner::kCloud;
  r.origin = LineOrigin::kCloud;
  r.kind = LineKind::kCDl;
  r.frame = t.payload();
  r.session = true;
  r.login = cls == 0x09 || cls == 0x24;
  // Session frames have no slot matcher: the panel's answers come to the mode holder (step 4a)
  // and the role keeps the reply window itself.
  const Result<uint16_t> ticket = line_.submit(r, now);
  if (!ticket.ok()) {
    drop(ticket.status == Status::kQueueFull ? CloudDrop::kQueueFull : CloudDrop::kScheduler);
    finish(t, now);
    return;
  }
  t.ticket = ticket.value;
  t.state = TxnState::kSession;
}

// ---------------------------------------------------------------------------- acknowledgements and replies

void CloudRole::ack(Txn &t, ByteView form, bool relayed, ms_t now) {
  if (t.acked || !t.written)
    return;  // S1: never before the write
  if (!link_.send_ack(t.msg_id, form, now))
    return;
  t.acked = true;
  t.ack_form = form.size == 5 ? 1 : 0;
  if (relayed)
    stats_.acks_relayed++;
  else
    stats_.acks_synth++;
}

void CloudRole::ack_synth(Txn &t, ms_t now) { ack(t, synth_ack(t.payload()), false, now); }

void CloudRole::forward(Txn &t, ByteView frame, ms_t now) {
  if (frame.size < 2)
    return;
  const uint8_t cls = frame[1];
  // G-C15: never these, but the download classes when the cloud may download.
  if (never_forward_class(cls) && !(flags_.allow_download && download_class(cls))) {
    stats_.replies_blocked++;
    return;
  }
  // Integration (review 2, B1): with code reads off every B0 reply is judged, not only the
  // replies of a read already known to be mixed.
  if ((t.withhold || !flags_.allow_code_reads) && sensitive_record(frame)) {
    stats_.replies_withheld++;  // G-C24: a mixed read, this frame holds a code
    ack_synth(t, now);
    return;
  }
  ack_synth(t, now);  // the acknowledgement goes before the first reply
  if (link_.send_bba(frame, now)) {
    t.replied = true;
    if (t.frames_up < 255)
      t.frames_up++;
    stats_.replies_up++;
  }
}

void CloudRole::finish(Txn &t, ms_t now) {
  if (t.state == TxnState::kFree)
    return;
  if (t.written && !t.acked && link_.up())
    ack_synth(t, now);
  if (t.written)
    remember(t.msg_id, t.payload(), t.kind, t.replied, t.ack_form, now);
  if (t.match != nullptr) {
    t.match->in_use = false;
    // The scheduler may still hold the matcher in a grace entry: keep the bytes that long.
    t.match->free_at = now + kLateReplyGraceMs + 100;
  }
  t = Txn();
}

void CloudRole::end_session(ms_t now, bool exit_written, LineRelease why) {
  if (session_ticket_ != 0 && session_granted_) {
    // Every end the cloud did not ask for itself is logged with its reason.
    if (why == LineRelease::kCloudDown)
      log_.number(LogLevel::kInfo, "cloud session ended: the cloud connection closed, held ms", static_cast<int64_t>(now - granted_at_));
    else if (why == LineRelease::kCloudPaused)
      log_.number(LogLevel::kInfo, "cloud session ended: the cloud pause, held ms", static_cast<int64_t>(now - granted_at_));
    line_.release_session(now, exit_written, why);
  }
  else if (session_ticket_ != 0)
    line_.cancel(session_ticket_, now);  // fixc (M3b): an ask not granted yet is withdrawn
  session_ticket_ = 0;
  session_granted_ = false;
  login_open_ = false;
}

void CloudRole::on_line(const LineNote &note) {
  if (clock_.now() > now_)
    now_ = clock_.now();
  const ms_t now = now_;
  switch (note.kind) {
    case LineNoteKind::kGranted: {
      if (note.ticket != session_ticket_) {
        // Asked for by a request that is gone: nothing was written, nothing is open.
        log_.text(LogLevel::kInfo, "cloud session ended: granted for a login that is gone");
        line_.release_session(now, true, LineRelease::kStaleGrant);
        return;
      }
      session_granted_ = true;
      granted_at_ = now;
      stats_.sessions++;
      for (Txn &t : txns_) {
        if (t.state == TxnState::kAsking) {
          submit_session_frame(t, now);
          return;
        }
      }
      log_.text(LogLevel::kInfo, "cloud session ended: granted with no login waiting");
      end_session(now, true, LineRelease::kStaleGrant);
      return;
    }
    case LineNoteKind::kGrantFailed:
      if (note.ticket != session_ticket_)
        return;
      session_ticket_ = 0;
      session_granted_ = false;
      for (Txn &t : txns_) {
        if (t.state == TxnState::kAsking) {
          drop(CloudDrop::kScheduler);  // not acknowledged: the cloud resends its 09
          finish(t, now);
        }
      }
      return;
    case LineNoteKind::kReleased:
      if (note.ticket != session_ticket_)
        return;
      // The scheduler ended the cloud's session (idle, its hard limit, a command). It owes the
      // EXIT itself.
      log_.number(LogLevel::kInfo, "cloud session ended by the scheduler, reason", static_cast<int64_t>(line_.last_release().why));
      session_ticket_ = 0;
      session_granted_ = false;
      cache_.real_cycle_lost();
      for (Txn &t : txns_) {
        if (t.state == TxnState::kSession)
          finish(t, now);
      }
      return;
    case LineNoteKind::kWritten: {
      Txn *t = find(note.ticket);
      if (t == nullptr)
        return;
      t->written = true;
      t->written_at = now;
      stats_.written++;
      const ByteView p = t->payload();
      if (t->state == TxnState::kSession) {
        t->deadline = now + kCloudReplyTimeoutMs;
        login_open_ = p[1] == 0x09 || p[1] == 0x24;  // fixc (M3): an 08 now answers the login
        if (login_open_) {
          // fixc (M3b): a real cycle is charged to the cloud's allowance when its login is written.
          if (cycle_tokens_ == kCloudCycleBurst)
            cycle_refill_at_ = now + kCloudCycleRefillMs;
          if (cycle_tokens_ > 0)
            cycle_tokens_--;
        }
        if (p[1] == 0x09 || p[1] == 0x24)
          cache_.real_login_written(now);
        if (p[1] == 0x0F)
          cache_.real_exit_written(now);
      }
      if (t->kind == CloudKind::kWrite)
        cache_.expire();
      if (p[1] == 0xA1 && p.size > 4) {
        switch (p[4]) {
          case 0x00:
            note_written_(Command::kDisarm, 0);
            break;
          case 0x04:
            note_written_(Command::kArmHome, 0);
            break;
          case 0x05:
            note_written_(Command::kArmAway, 0);
            break;
          case 0x14:
            note_written_(Command::kArmHomeInstant, 0);
            break;
          case 0x15:
            note_written_(Command::kArmAwayInstant, 0);
            break;
          default:
            break;  // the mute (0B) is no arm or disarm
        }
      }
      if (p[1] == 0xAD && p.size > 3 && p[2] == 0x0B) {
        note_written_(Command::kCaptureRequest, p[3]);
        Tag *slot = &tags_[0];
        for (Tag &g : tags_) {
          if (!g.used) {
            slot = &g;
            break;
          }
          if (g.at < slot->at)
            slot = &g;
        }
        *slot = Tag{true, p[3], now};
      }
      return;
    }
    case LineNoteKind::kPanelAck: {
      Txn *t = find(note.ticket);
      if (t == nullptr)
        return;
      // The panel's ACK, relayed in the form the class takes (the frame itself is not in the note).
      ack(*t, synth_ack(t->payload()), true, now);
      if (t->state == TxnState::kSession && no_reply_request_class(t->payload()[1]))
        t->deadline = now + kReplyTailMs;
      return;
    }
    case LineNoteKind::kReply: {
      if (note.frame.size < 2)
        return;
      if (note.ticket == session_ticket_ && session_ticket_ != 0) {
        if (note.frame[1] == 0x08 && login_open_) {
          // fixc (M3): the panel denied the cloud's login, also after the login's reply window.
          login_held_ = true;
          held_until_ = now + kCloudLoginDeniedHoldMs;
          log_.text(LogLevel::kWarn, "cloud: the panel denied a cloud login; no cloud login for an hour");
        }
        Txn *t = session_txn();
        if (t == nullptr)
          return;
        const ByteView p = t->payload();
        if (note.frame[1] == 0x02) {
          ByteView form;
          if (canonical_panel_ack(note.frame, &form))
            ack(*t, form, true, now);
          if (no_reply_request_class(p[1]))
            t->deadline = now + kReplyTailMs;
          return;
        }
        if (!cloud_is_reply(p, note.frame))
          return;
        if ((p[1] == 0x09 || p[1] == 0x24) && note.frame[1] == 0x3C && t->replied)
          return;  // only the first 3C: a second one answers somebody else's 09
        cache_.real_answer(p, note.frame);
        forward(*t, note.frame, now);
        t->deadline = now + kReplyTailMs;
        return;
      }
      Txn *t = find(note.ticket);
      if (t == nullptr || note.after_preempt)
        return;
      forward(*t, note.frame, now);
      return;
    }
    case LineNoteKind::kDone: {
      Txn *t = find(note.ticket);
      if (t == nullptr)
        return;
      if (t->state == TxnState::kSession) {
        // The role keeps the window of a session frame. The cloud's own EXIT ends the session
        // once it is on the wire.
        if (t->payload()[1] == 0x0F && t->written)
          end_session(now, true, LineRelease::kHolderDone);
        if (!t->written)
          finish(*t, now);
        return;
      }
      finish(*t, now);
      return;
    }
    case LineNoteKind::kSettlePoll:
    case LineNoteKind::kRefill:
    case LineNoteKind::kFrame:
    case LineNoteKind::kFloodEnd:
      return;
  }
}

// ---------------------------------------------------------------------------- link, pause, timers

void CloudRole::clear_all(ms_t now, LineRelease why) {
  for (Txn &t : txns_) {
    if (t.state == TxnState::kQueued && t.ticket != 0)
      line_.cancel(t.ticket, now);
    finish(t, now);  // a request that was written is acknowledged, as the reference does; one that was not never is
  }
  end_session(now, false, why);
  for (Recent &r : recent_)
    r.used = false;
  delayed_ = false;
}

void CloudRole::on_cloud_up(ms_t now) { now_ = now; }

void CloudRole::on_cloud_down(CloudClose, ms_t now) {
  now_ = now;
  // The queue is cleared and never acknowledged (CL-03). The capture tags stay.
  clear_all(now, LineRelease::kCloudDown);
}

void CloudRole::set_paused(bool paused, ms_t now) {
  now_ = now;
  if (paused == paused_)
    return;
  paused_ = paused;
  if (paused)
    clear_all(now, LineRelease::kCloudPaused);
  link_.set_paused(paused, now);
}

bool CloudRole::take_capture_tag(uint8_t zone, ms_t now) {
  for (Tag &g : tags_) {
    if (g.used && g.zone == zone && now - g.at <= kCaptureExpectMs) {
      g.used = false;
      return true;
    }
  }
  return false;
}

void CloudRole::note_written_(Command command, uint8_t zone) {
  if (written_count_ == kWrittenCap) {  // the oldest goes: nobody took it
    written_head_ = (written_head_ + 1) % kWrittenCap;
    written_count_--;
  }
  written_[(written_head_ + written_count_) % kWrittenCap] = Written{command, zone};
  written_count_++;
}

bool CloudRole::take_written_command(Command *command, uint8_t *zone) {
  if (written_count_ == 0)
    return false;
  *command = written_[written_head_].command;
  *zone = written_[written_head_].zone;
  written_head_ = (written_head_ + 1) % kWrittenCap;
  written_count_--;
  return true;
}

void CloudRole::tick(ms_t now) {
  now_ = now;
  cache_.tick(now);
  if (delayed_ && now >= delayed_at_) {
    delayed_ = false;
    (void) link_.send_bba(ByteView(delayed_frame_, delayed_len_), now);
  }
  for (Txn &t : txns_) {
    if (t.state == TxnState::kFree || !t.written)
      continue;
    if (!t.acked && now - t.written_at >= kCloudSynthAckMs)
      ack_synth(t, now);  // T-A13
    if (t.state == TxnState::kSession && now >= t.deadline && t.payload()[1] != 0x0F)
      finish(t, now);
    else if (t.state == TxnState::kSession && t.payload()[1] == 0x0F && now >= t.deadline && session_ticket_ == 0)
      finish(t, now);
  }
}

bool CloudRole::next_wake(ms_t *out) const {
  bool any = false;
  ms_t at = 0;
  const auto take = [&](ms_t t) {
    if (!any || t < at)
      at = t;
    any = true;
  };
  if (delayed_)
    take(delayed_at_);
  if (cache_.local())
    take(now_ + 500);
  for (const Txn &t : txns_) {
    if (t.state == TxnState::kFree || !t.written)
      continue;
    if (!t.acked)
      take(t.written_at + kCloudSynthAckMs);
    if (t.state == TxnState::kSession)
      take(t.deadline);
  }
  if (any)
    *out = at;
  return any;
}

}  // namespace vcore
