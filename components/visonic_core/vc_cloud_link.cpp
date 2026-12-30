// Mirrors the reference tree's pl31 session module.
#include "vc_cloud_link.h"

#include <cstring>

#include "vc_cloud_gate.h"
#include "vc_dc09.h"
#include "vc_records.h"

namespace vcore {

namespace {

const uint8_t kHello[] = {0x0D, 0x06, 0xF9, 0x0A};  // HELLO_PAYLOAD
const uint8_t kAckPlain[] = {0x0D, 0x02, 0xFD, 0x0A};

uint16_t id_after(uint16_t id, uint32_t steps) {
  // Ids run 1 to 9999 and wrap.
  const uint32_t base = id >= 1 && id <= 9999 ? id - 1u : 9998u;
  return static_cast<uint16_t>((base + steps) % 9999u + 1u);
}

// Steps forward from `from` to `to` on the circle 1..9999 (0 when equal).
uint32_t steps_to(uint16_t from, uint16_t to) { return (static_cast<uint32_t>(to) + 9999u - from) % 9999u; }

bool type_in(const CloudFrame &f, const char *a, const char *b = nullptr) { return f.type_is(a) || (b != nullptr && f.type_is(b)); }

}  // namespace

const char *cloud_close_name(CloudClose why) {
  switch (why) {
    case CloudClose::kNone:
      return "none";
    case CloudClose::kHangup:
      return "disconnect requested by cloud";
    case CloudClose::kClosedByPeer:
      return "closed by cloud";
    case CloudClose::kNoAck:
      return "no ACK";
    case CloudClose::kNak:
      return "NAK";
    case CloudClose::kWatchdog:
      return "rx watchdog";
    case CloudClose::kPaused:
      return "paused";
    case CloudClose::kStopped:
      return "stopped";
    case CloudClose::kMoved:
      return "moved to the other network";
  }
  return "?";
}

// robust: the disconnect line names its reason. Literals, so that the log port needs no
// formatting: "cloud: disconnected (<name>), reason: <number>".
static const char *disconnect_line(CloudClose why) {
  switch (why) {
    case CloudClose::kNone:
      return "cloud: disconnected (none), reason";
    case CloudClose::kHangup:
      return "cloud: disconnected (disconnect requested by cloud), reason";
    case CloudClose::kClosedByPeer:
      return "cloud: disconnected (closed by cloud), reason";
    case CloudClose::kNoAck:
      return "cloud: disconnected (no ACK), reason";
    case CloudClose::kNak:
      return "cloud: disconnected (NAK), reason";
    case CloudClose::kWatchdog:
      return "cloud: disconnected (rx watchdog), reason";
    case CloudClose::kPaused:
      return "cloud: disconnected (paused), reason";
    case CloudClose::kStopped:
      return "cloud: disconnected (stopped), reason";
    case CloudClose::kMoved:
      return "cloud: disconnected (moved to the other network), reason";
  }
  return "cloud: disconnected, reason";
}

const char *cloud_link_state_name(CloudLinkState state) {
  switch (state) {
    case CloudLinkState::kOff:
      return "off";
    case CloudLinkState::kPaused:
      return "paused";
    case CloudLinkState::kWaiting:
      return "backing_off";
    case CloudLinkState::kConnecting:
      return "connecting";
    case CloudLinkState::kUp:
      return "connected";
    case CloudLinkState::kClosing:
      return "closing";
  }
  return "?";
}

class CloudLink::Sink final : public FrameSink {
 public:
  Sink(CloudLink &link, ms_t now) : link_(link), now_(now) {}
  void on_frame(ByteView frame) override { link_.on_frame(frame, now_); }

 private:
  CloudLink &link_;
  ms_t now_;
};

// ---------------------------------------------------------------------------- start, stop, pause

void CloudLink::start(const CloudLinkConfig &config, CloudLinkUser *user, ms_t now) {
  cfg_ = config;
  user_ = user;
  now_ = now;
  size_t n = 0;
  for (; n < 6 && config.panel_id != nullptr && config.panel_id[n] != '\0'; n++) {
    const char c = config.panel_id[n];
    panel_id_[n] = c >= 'a' && c <= 'f' ? static_cast<char>(c - 'a' + 'A') : c;
  }
  panel_id_[n] = '\0';
  backoff_ = cfg_.backoff_initial_ms;
  started_ = true;
  // Rule 3 and 5: the first id is the mark, or start_id; the next mark is written before the
  // link opens.
  const Loaded<MsgIdRecord> rec = load<MsgIdRecord>(store_);
  const uint16_t first = rec.value.first_id(cfg_.start_id >= 1 && cfg_.start_id <= 9999 ? cfg_.start_id : kCloudStartId);
  last_id_ = id_after(first, 9998);  // the id before `first`
  mark_ = first;
  mark_landed_ = false;
  (void) ensure_mark(first, true);
  state_ = paused_ ? CloudLinkState::kPaused : CloudLinkState::kWaiting;
  not_before_ = now;
}

void CloudLink::stop(ms_t now) {
  if (state_ == CloudLinkState::kUp || state_ == CloudLinkState::kClosing || state_ == CloudLinkState::kConnecting)
    end_session(CloudClose::kStopped, now);
  state_ = CloudLinkState::kOff;
  started_ = false;
}

void CloudLink::moved(ms_t now) {
  if (!started_)
    return;
  if (state_ == CloudLinkState::kUp || state_ == CloudLinkState::kClosing || state_ == CloudLinkState::kConnecting)
    end_session(CloudClose::kMoved, now);
  // What the old network did says nothing about this one.
  backoff_ = cfg_.backoff_initial_ms;
  fast_redial_ = false;
  dial_failed_ = false;
  not_before_ = now;
}

void CloudLink::set_paused(bool paused, ms_t now) {
  if (paused == paused_)
    return;
  paused_ = paused;
  if (!started_)
    return;
  if (paused) {
    if (state_ == CloudLinkState::kUp || state_ == CloudLinkState::kClosing || state_ == CloudLinkState::kConnecting)
      end_session(CloudClose::kPaused, now);
    state_ = CloudLinkState::kPaused;
  } else {
    state_ = CloudLinkState::kWaiting;
    const ms_t at = now + kCloudResumeDelayMs;
    if (at > not_before_)
      not_before_ = at;
  }
}

void CloudLink::set_wall(WallTime wall, ms_t now) {
  if (!wall.valid)
    return;
  wall_known_ = true;
  wall_base_s_ = wall.unix_s;
  wall_base_ms_ = now;
}

int64_t CloudLink::wall_s(ms_t now) const {
  return wall_base_s_ + static_cast<int64_t>((now - wall_base_ms_) / 1000) + clock_offset_s_;
}

// ---------------------------------------------------------------------------- message ids

// The id mark (options-and-state.md section 5): ids are originated only behind the mark. When
// the next id comes within a quarter of kMsgIdReserve of it, a new mark is written. `must`:
// the id itself is the mark, so nothing may go until the write lands.
bool CloudLink::ensure_mark(uint16_t id, bool must) {
  const bool behind = mark_landed_ && id != mark_ && cloud_msg_id_ahead(mark_, id);
  if (behind && !must && (steps_to(id, mark_) > kMsgIdReserve / 4 || now_ < mark_retry_at_))
    return true;
  // fixc (review 2, M1): the peer picks the ids we adopt, so without a limit it could make
  // every frame a flash write and sync on the loop thread. A write other than the one that
  // opens the link takes a token; without one the write waits (rule 4: the store may delay
  // it), and so do ids that are not behind the mark.
  if (!must) {
    while (mark_tokens_ < kCloudMarkBurst && now_ >= mark_refill_at_) {
      mark_tokens_++;
      mark_refill_at_ += kCloudMarkRefillMs;
    }
    if (mark_tokens_ == 0) {
      mark_owed_ = true;
      return behind;
    }
  }
  const uint16_t next = id_after(id, kMsgIdReserve);
  if (save(store_, MsgIdRecord{next}) == Status::kOk) {
    if (!must) {
      if (mark_tokens_ == kCloudMarkBurst)
        mark_refill_at_ = now_ + kCloudMarkRefillMs;
      mark_tokens_--;
    }
    mark_owed_ = false;
    mark_ = next;
    mark_landed_ = true;
    stats_.mark_writes++;
    return true;
  }
  stats_.mark_failures++;
  mark_retry_at_ = now_ + kCloudMarkRetryMs;
  // A failed write leaves the old mark. Ids behind it may still go.
  return behind;
}

uint16_t CloudLink::take_id() {
  const uint16_t id = id_after(last_id_, 1);
  if (!ensure_mark(id, false))
    return 0;
  last_id_ = id;
  return id;
}

void CloudLink::adopt_id(uint16_t id) {
  if (last_id_ != 0 && !cloud_msg_id_ahead(id, last_id_))
    return;
  last_id_ = id;
  (void) ensure_mark(id, false);  // an adopted id moves the mark by the same rule (rule 4)
}

// ---------------------------------------------------------------------------- dial and session

void CloudLink::dial(ms_t now) {
  if (cfg_.cipher != nullptr && !wall_known_)
    return;  // a sealed frame needs a stamp: nothing goes until the time is known (R17)
  stats_.dials++;
  if (fast_redial_) {
    stats_.redials_fast++;
    fast_redial_ = false;
  }
  const Status s = tcp_.connect(cfg_.host, cfg_.port);
  if (s != Status::kOk) {
    stats_.connect_failures++;
    dial_failed_ = true;
    not_before_ = now + backoff_;
    backoff_ = backoff_ * 2 < cfg_.backoff_max_ms ? backoff_ * 2 : cfg_.backoff_max_ms;
    return;
  }
  state_ = CloudLinkState::kConnecting;
  connect_deadline_ = now + kCloudConnectTimeoutMs;
}

void CloudLink::begin_session(ms_t now) {
  state_ = CloudLinkState::kUp;
  stats_.sessions++;
  connection_++;
  session_start_ = now;
  last_rx_ = last_tx_ = now;
  session_requests_ = 0;
  clock_offset_s_ = 0;  // fixc (M2): nothing learnt on one connection carries to the next
  out_len_ = 0;
  tx_len_ = 0;
  pending_.used = false;
  acked_count_ = 0;
  last_acked_ = 0;
  reader_.reset();
  log_.text(LogLevel::kInfo, "cloud: connected");
  if (send_bba(ByteView(kHello, sizeof(kHello)), now))
    stats_.hellos++;
  if (user_ != nullptr)
    user_->on_cloud_up(now);
}

void CloudLink::end_session(CloudClose why, ms_t now) {
  const bool was_up = state_ == CloudLinkState::kUp || state_ == CloudLinkState::kClosing;
  tcp_.close();
  last_close_ = why;
  out_len_ = 0;
  tx_len_ = 0;
  pending_.used = false;
  reader_.reset();
  if (!was_up) {
    // A connect that never came up: the reference's "connect failed" path.
    stats_.connect_failures++;
    dial_failed_ = true;
    state_ = paused_ ? CloudLinkState::kPaused : CloudLinkState::kWaiting;
    not_before_ = now + backoff_;
    backoff_ = backoff_ * 2 < cfg_.backoff_max_ms ? backoff_ * 2 : cfg_.backoff_max_ms;
    return;
  }
  log_.number(LogLevel::kInfo, disconnect_line(why), static_cast<int64_t>(why));
  state_ = paused_ ? CloudLinkState::kPaused : CloudLinkState::kWaiting;
  if (user_ != nullptr)
    user_->on_cloud_down(why, now);
  if (why == CloudClose::kStopped)
    return;
  const bool stable = now - session_start_ >= kCloudStableAfterMs;
  if (why == CloudClose::kHangup && session_requests_ > 0) {
    // The cloud polls, then hangs up, all day: a session in which a request of it was served
    // proves the link. Redial soon and start the backoff again.
    not_before_ = now + kCloudRedialAfterHangupMs;
    backoff_ = cfg_.backoff_initial_ms;
    fast_redial_ = true;
    return;
  }
  const char *reason = cloud_close_name(why);
  const int64_t base = backoff_base_ms(static_cast<int64_t>(cfg_.backoff_initial_ms), static_cast<int64_t>(backoff_), reason, stable);
  not_before_ = now + static_cast<ms_t>(base);
  backoff_ = static_cast<ms_t>(backoff_next_ms(static_cast<int64_t>(cfg_.backoff_initial_ms), static_cast<int64_t>(cfg_.backoff_max_ms),
                                               static_cast<int64_t>(backoff_), reason, stable));
}

void CloudLink::on_tcp(TcpEvent event, ByteView bytes, ms_t now) {
  now_ = now;
  switch (event) {
    case TcpEvent::kConnected:
      if (state_ == CloudLinkState::kConnecting)
        begin_session(now);
      else
        tcp_.close();  // nobody asked for it any more
      return;
    case TcpEvent::kClosed:
      if (state_ == CloudLinkState::kConnecting || state_ == CloudLinkState::kUp)
        end_session(CloudClose::kClosedByPeer, now);
      else if (state_ == CloudLinkState::kClosing)
        end_session(closing_why_, now);
      return;
    case TcpEvent::kData:
      break;
  }
  if (state_ != CloudLinkState::kUp && state_ != CloudLinkState::kClosing)
    return;
  last_rx_ = now;
  Sink sink(*this, now);
  // Feed in pieces the reassembler has room for. A buffer that is full of bytes that are not
  // a frame is given up.
  size_t at = 0;
  while (at < bytes.size && (state_ == CloudLinkState::kUp || state_ == CloudLinkState::kClosing)) {
    size_t room = kCloudRxBytes - reader_.pending();
    if (room == 0) {
      reader_.reset();
      room = kCloudRxBytes;
    }
    const size_t piece = bytes.size - at < room ? bytes.size - at : room;
    (void) reader_.feed(ByteView(bytes.data + at, piece), sink);
    at += piece;
  }
  flush(now);
}

// ---------------------------------------------------------------------------- receive

bool CloudLink::open_frame(const CloudFrame &frame, CloudFrame *clear, ms_t now) {
  const bool sealed = frame.type.size > 0 && frame.type[0] == '*';
  if (!sealed) {
    // Frames that must arrive sealed while a key is set. A NAK is clear by design.
    if (cfg_.cipher != nullptr && (type_in(frame, "VIS-BBA", "VIS-ACK") || type_in(frame, "ACK", "DUH")))
      return false;
    *clear = frame;
    return true;
  }
  if (cfg_.cipher == nullptr)
    return false;
  if (cloud_unseal(frame, *cfg_.cipher, work_, sizeof(work_), clear) != Status::kOk)
    return false;  // DC-09 5.6.2.4: what does not open is discarded, nothing goes back
  const Result<int64_t> stamp = dc09_parse_stamp(clear->trailer);
  if (!stamp.ok() || !dc09_skew_ok(stamp.value, wall_s(now)))
    return false;  // DC-09 5.5.1.9
  if (clear->trailer.size != 20)
    return false;
  // Replay: the same id and stamp on a later connection is a playback. On the same link it is
  // a resend, which goes on (the role re-acknowledges a remembered request).
  Seen *free_slot = nullptr;
  Seen *oldest = &seen_[0];
  for (Seen &s : seen_) {
    if (s.used && now - s.at > kReplayWindowMs)
      s.used = false;
    if (!s.used) {
      if (free_slot == nullptr)
        free_slot = &s;
      continue;
    }
    if (s.at < oldest->at)
      oldest = &s;
    if (s.id == clear->msg_id && std::memcmp(s.stamp, clear->trailer.data, 20) == 0) {
      if (s.connection != connection_) {
        stats_.replays++;
        return false;
      }
      return true;
    }
  }
  Seen &slot = free_slot != nullptr ? *free_slot : *oldest;
  slot.used = true;
  slot.id = static_cast<uint16_t>(clear->msg_id);
  std::memcpy(slot.stamp, clear->trailer.data, 20);
  slot.at = now;
  slot.connection = connection_;
  return true;
}

void CloudLink::note_acked(uint16_t id) {
  acked_[(acked_head_ + acked_count_) % kCloudAckedRing] = id;
  if (acked_count_ < kCloudAckedRing)
    acked_count_++;
  else
    acked_head_ = (acked_head_ + 1) % kCloudAckedRing;
  if (last_acked_ == 0 || cloud_msg_id_ahead(id, last_acked_))
    last_acked_ = id;
}

bool CloudLink::in_acked(uint16_t id) const {
  for (size_t i = 0; i < acked_count_; i++) {
    if (acked_[(acked_head_ + i) % kCloudAckedRing] == id)
      return true;
  }
  return false;
}

void CloudLink::on_frame(ByteView raw, ms_t now) {
  const CloudFrame parsed = cloud_parse(raw);
  if (!parsed.ok()) {
    stats_.dropped_in++;
    return;
  }
  CloudFrame f;
  if (!open_frame(parsed, &f, now)) {
    stats_.dropped_in++;
    log_.text(LogLevel::kWarn, "cloud: a frame was dropped by the DC-09 rules");
    return;
  }
  const uint16_t id = static_cast<uint16_t>(f.msg_id);
  // haent: a frame of the cloud that parsed and opened proves the session works.
  have_good_ = true;
  good_at_ = now;
  dial_failed_ = false;
  if (type_in(f, "VIS-ACK", "ACK")) {
    // G-C16: consumed here.
    stats_.acks_in++;
    if (pending_.used && pending_.id == id) {
      pending_.used = false;
      note_acked(id);
    } else if (in_acked(id)) {
      // a duplicate
    } else if (pending_.used && (last_acked_ == 0 || cloud_msg_id_ahead(id, last_acked_))) {
      // An ACK that matches nothing clears the oldest frame waiting (session.py:600-604).
      note_acked(pending_.id);
      pending_.used = false;
    }
    pump(now);
    return;
  }
  if (f.type_is("VIS-BBA")) {
    adopt_id(id);
    if (is_disconnect(f.payload)) {
      // G-C17: acknowledged with the short form, closed once that has left, never on the line.
      stats_.hangups++;
      // fixc (m1): written here and not by send_ack, so the hang-up is not counted as a poll.
      if (write_frame("VIS-ACK", id, ByteView(kAckPlain, sizeof(kAckPlain)), now))
        stats_.acks_out++;
      if (state_ == CloudLinkState::kUp) {
        state_ = CloudLinkState::kClosing;
        closing_why_ = CloudClose::kHangup;
        closing_until_ = now + kCloudHangupFlushMs;
      }
      return;
    }
    if (state_ != CloudLinkState::kUp)
      return;
    stats_.requests_in++;
    if (user_ != nullptr)
      user_->on_cloud_request(f.payload, id, now);
    return;
  }
  if (f.type_is("DUH")) {
    stats_.duh_in++;
    if (pending_.used && pending_.id == id) {
      pending_.used = false;
      note_acked(id);
      pump(now);
    }
    return;
  }
  if (f.type_is("NAK")) {
    on_nak(f, now);
    return;
  }
  stats_.dropped_in++;
}

void CloudLink::on_nak(const CloudFrame &frame, ms_t now) {
  // DC-09 5.5.3.2: a NAK carries the receiver's time; resync and resend at once.
  // fixc (review 2, M2): with a key the NAK is the one frame that comes in clear, so anyone on
  // the path can write one. Its time is not taken: a moved clock would let the skew check
  // accept old sealed frames the replay memory no longer holds. The resend still goes.
  const Result<int64_t> stamp = dc09_parse_stamp(frame.trailer);
  if (cfg_.cipher == nullptr && stamp.ok() && pending_.used && wall_known_) {
    const int64_t ours = wall_base_s_ + static_cast<int64_t>((now - wall_base_ms_) / 1000);
    const int64_t offset = stamp.value - ours;
    if (offset < kMaxClockOffsetS && offset > -kMaxClockOffsetS)
      clock_offset_s_ = offset;
  }
  if (cfg_.cipher == nullptr || !pending_.used)
    return;
  if (pending_.tries > kCloudMaxResends) {
    state_ = CloudLinkState::kClosing;
    closing_why_ = CloudClose::kNak;
    closing_until_ = now;
    return;
  }
  if (write_frame("VIS-BBA", pending_.id, ByteView(pending_.payload, pending_.len), now)) {
    pending_.sent_at = now;
    pending_.tries++;
    stats_.resends++;
  }
}

// ---------------------------------------------------------------------------- send

bool CloudLink::write_frame(const char *type, uint16_t id, ByteView payload, ms_t now) {
  Result<size_t> built = Status::kBadArgument;
  if (cfg_.cipher != nullptr) {
    char stamp[kDc09StampLen + 1];
    if (!wall_known_ || dc09_format_stamp(wall_s(now), stamp) != Status::kOk)
      return false;
    built = cloud_build_sealed(type, id, cfg_.account, panel_id_, payload, *cfg_.cipher,
                               ByteView(reinterpret_cast<const uint8_t *>(stamp), kDc09StampLen), nullptr, random_, true,
                               build_, sizeof(build_));
  } else {
    built = cloud_build(type, id, cfg_.account, panel_id_, payload, nullptr, build_, sizeof(build_));
  }
  if (!built.ok() || built.value > sizeof(tx_) - tx_len_)
    return false;
  std::memcpy(tx_ + tx_len_, build_, built.value);
  tx_len_ += built.value;
  last_tx_ = now;
  flush(now);
  return true;
}

void CloudLink::flush(ms_t) {
  while (tx_len_ > 0 && (state_ == CloudLinkState::kUp || state_ == CloudLinkState::kClosing)) {
    const Result<size_t> taken = tcp_.send(ByteView(tx_, tx_len_));
    if (!taken.ok() || taken.value == 0)
      return;
    const size_t n = taken.value < tx_len_ ? taken.value : tx_len_;
    std::memmove(tx_, tx_ + n, tx_len_ - n);
    tx_len_ -= n;
  }
}

bool CloudLink::send_ack(uint16_t msg_id, ByteView payload, ms_t now) {
  if (state_ != CloudLinkState::kUp && state_ != CloudLinkState::kClosing)
    return false;
  if (!write_frame("VIS-ACK", msg_id, payload, now))
    return false;
  stats_.acks_out++;
  session_requests_++;  // fixc (m1): the cloud polled and was served
  return true;
}

bool CloudLink::send_bba(ByteView payload, ms_t now) {
  if (state_ != CloudLinkState::kUp || payload.size == 0 || payload.size > kPanelMaxFrame)
    return false;
  if (out_len_ + 2 + payload.size > sizeof(out_)) {
    stats_.out_full++;
    return false;
  }
  out_[out_len_] = static_cast<uint8_t>(payload.size & 0xFF);
  out_[out_len_ + 1] = static_cast<uint8_t>(payload.size >> 8);
  std::memcpy(out_ + out_len_ + 2, payload.data, payload.size);
  out_len_ += 2 + payload.size;
  pump(now);
  return true;
}

void CloudLink::pump(ms_t now) {
  while (!pending_.used && out_len_ > 0 && state_ == CloudLinkState::kUp) {
    const size_t len = static_cast<size_t>(out_[0] | out_[1] << 8);
    const uint16_t id = take_id();
    if (id == 0)
      return;  // the id mark has not landed: hold, as when paused (rule 4)
    if (!write_frame("VIS-BBA", id, ByteView(out_ + 2, len), now)) {
      last_id_ = id_after(id, 9998);  // the id was not used
      return;
    }
    pending_.used = true;
    pending_.id = id;
    pending_.sent_at = now;
    pending_.tries = 1;
    pending_.len = static_cast<uint16_t>(len);
    std::memcpy(pending_.payload, out_ + 2, len);
    stats_.bba_out++;
    std::memmove(out_, out_ + 2 + len, out_len_ - 2 - len);
    out_len_ -= 2 + len;
  }
}

// ---------------------------------------------------------------------------- timers

void CloudLink::tick(ms_t now) {
  now_ = now;
  if (!started_)
    return;
  if (!mark_landed_ && now >= mark_retry_at_)
    (void) ensure_mark(id_after(last_id_, 1), true);
  switch (state_) {
    case CloudLinkState::kOff:
    case CloudLinkState::kPaused:
      return;
    case CloudLinkState::kWaiting:
      if (now >= not_before_ && mark_landed_)
        dial(now);
      return;
    case CloudLinkState::kConnecting:
      if (now >= connect_deadline_)
        end_session(CloudClose::kClosedByPeer, now);
      return;
    case CloudLinkState::kClosing:
      flush(now);
      if (tx_len_ == 0 || now >= closing_until_)
        end_session(closing_why_, now);
      return;
    case CloudLinkState::kUp:
      break;
  }
  flush(now);
  if (now - last_rx_ > kCloudRxWatchdogMs) {
    end_session(CloudClose::kWatchdog, now);
    return;
  }
  if (pending_.used && now - pending_.sent_at >= kCloudAckTimeoutMs) {
    if (pending_.tries > kCloudMaxResends) {
      end_session(CloudClose::kNoAck, now);
      return;
    }
    if (write_frame("VIS-BBA", pending_.id, ByteView(pending_.payload, pending_.len), now)) {
      pending_.sent_at = now;
      pending_.tries++;
      stats_.resends++;
    }
  }
  if (cfg_.idle_hello_ms > 0 && !pending_.used && out_len_ == 0 && now - last_tx_ >= cfg_.idle_hello_ms)
    (void) send_bba(ByteView(kHello, sizeof(kHello)), now);
  pump(now);
}

bool CloudLink::next_wake(ms_t *out) const {
  ms_t at = 0;
  bool any = false;
  const auto take = [&](ms_t t) {
    if (!any || t < at)
      at = t;
    any = true;
  };
  if (!started_)
    return false;
  if (!mark_landed_)
    take(mark_retry_at_);
  if (mark_owed_ && mark_tokens_ == 0)
    take(mark_refill_at_);  // fixc (M1): a held frame goes once the next write is allowed
  switch (state_) {
    case CloudLinkState::kWaiting:
      take(not_before_);
      break;
    case CloudLinkState::kConnecting:
      take(connect_deadline_);
      break;
    case CloudLinkState::kClosing:
      take(tx_len_ == 0 ? now_ : closing_until_);
      break;
    case CloudLinkState::kUp:
      take(last_rx_ + kCloudRxWatchdogMs + 1);
      if (pending_.used)
        take(pending_.sent_at + kCloudAckTimeoutMs);
      if (cfg_.idle_hello_ms > 0)
        take(last_tx_ + cfg_.idle_hello_ms);
      if (tx_len_ > 0)
        take(now_ + 10);
      break;
    case CloudLinkState::kOff:
    case CloudLinkState::kPaused:
      break;
  }
  if (any)
    *out = at;
  return any;
}

}  // namespace vcore
