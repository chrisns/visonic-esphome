#pragma once
// Mirrors the reference tree's pl31 session module.
//
// CloudLink: the TCP session to the cloud on port 5001, as the panel's PowerLink 3.1 module
// would hold it. One VIS frame in flight at a time, each acknowledged by the cloud or sent
// again after kCloudAckTimeoutMs, the link closed after the last resend. The cloud's own
// requests (VIS-BBA) go to the user of the link, who acknowledges them itself: the link never
// acknowledges a request on its own (gate G-C08 lives in the cloud role). The cloud's VIS-ACKs
// are consumed here and never reach the panel line (G-C16). The cloud's hang-up (AD 0A) is
// acknowledged, the link is closed once that acknowledgement has left, and it never reaches
// the panel line (G-C17). With a DC-09 key every frame is sealed, and a frame that does not
// open, has a stamp outside the window, was seen on an earlier connection, or comes in clear
// when it must be sealed, is dropped unacknowledged (G-C12).
//
// It is a state machine, driven by on_tcp() and tick(). The message id is one counter for
// both directions, kept across connections and restarts by the store record `msgid`, a
// reserved high-water mark (options-and-state.md section 5).
//
// Redial: after the cloud's routine hang-up of a session in which it polled, the link dials
// again after kCloudRedialAfterHangupMs, which is 1 s (the
// reference waits 10 s). "Polled" means the user acknowledged at least one of its requests
// (fixc, review 2 m1): a session of refused requests does not count. Every other close takes
// the growing backoff of the reference.

#include <cstddef>
#include <cstdint>

#include "vc_aes.h"
#include "vc_bytes.h"
#include "vc_cloud_frame.h"
#include "vc_panel_frame.h"
#include "vc_ports.h"
#include "vc_result.h"
#include "vc_time.h"

namespace vcore {

// ---------------------------------------------------------------------------- timing contract
inline constexpr ms_t kCloudConnectTimeoutMs = 10000;    // T-S04
inline constexpr ms_t kCloudAckTimeoutMs = 5000;         // T-S05
inline constexpr unsigned kCloudMaxResends = 2;          // T-S06
inline constexpr ms_t kCloudRxWatchdogMs = 120000;       // T-S08
inline constexpr ms_t kCloudBackoffInitialMs = 5000;     // T-S10
inline constexpr ms_t kCloudBackoffMaxMs = 300000;       // T-S11
inline constexpr ms_t kCloudStableAfterMs = 60000;       // T-S12
inline constexpr ms_t kCloudResumeDelayMs = 2000;        // T-S13
// T-S01. 10000 in the reference and in the timing contract until 18 Dec 2026, when it was
// set to 1 s: proven live (link up 76% of the time instead of 33%, 6 of 6 cloud commands
// accepted). Only after a hang-up of a session in which the cloud made a request.
inline constexpr ms_t kCloudRedialAfterHangupMs = 1000;
inline constexpr size_t kCloudAckedRing = 32;            // T-S17
inline constexpr ms_t kReplayWindowMs = 60000;           // T-S02
inline constexpr int64_t kMaxClockOffsetS = 3600;        // T-S03
inline constexpr uint16_t kMsgIdReserve = 100;           // T-U01
inline constexpr uint16_t kCloudStartId = 6000;          // T-U04
// New in Phase 4, no Python counterpart (the reference's queues are unbounded).
inline constexpr size_t kCloudOutBytes = 4096;           // frames of ours waiting for their turn
inline constexpr size_t kCloudTxBytes = 2048;            // bytes handed to the TCP client, not yet taken
inline constexpr size_t kCloudRxBytes = 2048;            // the frame reassembler
inline constexpr size_t kCloudFrameMax = kCloudMaxLen;   // one built frame, sealed or clear
inline constexpr ms_t kCloudHangupFlushMs = 1000;        // how long the ACK of a hang-up may take to leave
inline constexpr size_t kCloudReplayCap = 32;            // DC-09 frames remembered for the replay check
inline constexpr ms_t kCloudMarkRetryMs = 5000;          // a failed write of the id mark is tried again
// fixc (review 2, M1). New, no Python counterpart: writes of the id mark that are not the one at
// start are limited, so that ids the peer picks cannot make a flash write per frame.
inline constexpr uint8_t kCloudMarkBurst = 4;            // mark writes allowed back to back
inline constexpr ms_t kCloudMarkRefillMs = 60000;        // one more mark write allowed per minute

// Why a link ended. The two "keep the backoff growing" reasons of the reference are kNoAck
// and kNak (KEEP_BACKOFF_REASONS).
enum class CloudClose : uint8_t {
  kNone,
  kHangup,       // the cloud's disconnect request, acknowledged
  kClosedByPeer, // the TCP connection ended
  kNoAck,        // our frame was not acknowledged after the last resend
  kNak,          // DC-09: a NAK for our frame after the last resend
  kWatchdog,     // nothing received for kCloudRxWatchdogMs
  kPaused,       // the role paused the link
  kStopped,
  kMoved,        // the bearer changed (Wi-Fi to LTE or back): dialled again at once on the other
};
const char *cloud_close_name(CloudClose why);

enum class CloudLinkState : uint8_t { kOff, kPaused, kWaiting, kConnecting, kUp, kClosing };
const char *cloud_link_state_name(CloudLinkState state);

struct CloudLinkConfig {
  const char *host = nullptr;   // from the build configuration
  uint16_t port = 0;
  const char *panel_id = "";    // six hex digits; frames carry it in upper case
  const char *account = "000000";
  uint16_t start_id = kCloudStartId;
  ms_t idle_hello_ms = 0;       // T-S09, `cloud.session_keepalive`. 0: off
  ms_t backoff_initial_ms = kCloudBackoffInitialMs;
  ms_t backoff_max_ms = kCloudBackoffMaxMs;
  AesCbc *cipher = nullptr;     // DC-09 when set (`cloud.encryption_key`). Needs the wall clock
};

class CloudLinkUser {
 public:
  // A request of the cloud (VIS-BBA), its disconnect excepted. Not acknowledged yet: the user
  // decides. `payload` is valid during the call.
  virtual void on_cloud_request(ByteView payload, uint16_t msg_id, ms_t now) = 0;
  virtual void on_cloud_up(ms_t now) = 0;
  virtual void on_cloud_down(CloudClose why, ms_t now) = 0;

 protected:
  ~CloudLinkUser() = default;
};

class CloudLink {
 public:
  struct Stats {
    uint32_t dials = 0;
    uint32_t connect_failures = 0;
    uint32_t sessions = 0;        // connections that came up
    uint32_t hellos = 0;
    uint32_t hangups = 0;
    uint32_t redials_fast = 0;    // dials after kCloudRedialAfterHangupMs
    uint32_t bba_out = 0;         // our VIS-BBA frames, resends excluded
    uint32_t resends = 0;
    uint32_t acks_out = 0;
    uint32_t requests_in = 0;
    uint32_t acks_in = 0;
    uint32_t duh_in = 0;
    uint32_t dropped_in = 0;      // frames that did not parse, or were dropped by the DC-09 rules
    uint32_t replays = 0;         // G-C12: frames seen on an earlier connection
    uint32_t out_full = 0;        // send_bba refused: the queue was full
    uint32_t mark_writes = 0;
    uint32_t mark_failures = 0;
  };

  CloudLink(TcpClient &tcp, Store &store, Random &random, Log &log) : tcp_(tcp), store_(store), random_(random), log_(log) {}
  CloudLink(const CloudLink &) = delete;
  CloudLink &operator=(const CloudLink &) = delete;

  // Reads the id mark and writes the next one. The link dials only once that write landed.
  void start(const CloudLinkConfig &config, CloudLinkUser *user, ms_t now);
  void stop(ms_t now);
  // Paused: no link (gate G-C22, the cloud pause of line-scheduler.md section 7.4). On resume
  // the link waits kCloudResumeDelayMs before it dials.
  void set_paused(bool paused, ms_t now);
  bool paused() const { return paused_; }
  // The network underneath changed (vc_bearer.h): the session, or the dial being made, belongs
  // to the old one. It ends here and the next dial goes at once, with the backoff started again.
  void moved(ms_t now);

  // The wall clock, for DC-09 stamps. The core never reads the clock itself: the adapter
  // tells the link the time once it is known, and again whenever it likes.
  void set_wall(WallTime wall, ms_t now);

  void on_tcp(TcpEvent event, ByteView bytes, ms_t now);
  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  // Acknowledge a request of the cloud: VIS-ACK with its id and `payload` (a panel ACK form).
  // Written ahead of our own queue. False when there is no link or no room. An acknowledged
  // request makes the session one in which the cloud polled (the fast redial).
  bool send_ack(uint16_t msg_id, ByteView payload, ms_t now);
  // Queue one of our frames (VIS-BBA). The id is given when it goes on the wire. False when
  // there is no link or no room: the frame is not sent.
  bool send_bba(ByteView payload, ms_t now);

  CloudLinkState state() const { return state_; }
  bool up() const { return state_ == CloudLinkState::kUp; }
  uint16_t last_msg_id() const { return last_id_; }
  uint16_t mark() const { return mark_; }
  const Stats &stats() const { return stats_; }
  CloudClose last_close() const { return last_close_; }
  ms_t not_before() const { return not_before_; }
  ms_t backoff_ms() const { return backoff_; }
  size_t queued_bytes() const { return out_len_; }
  bool pending() const { return pending_.used; }
  // haent: when a frame of the cloud last arrived that parsed and opened (the session works).
  // False until one has. And whether the last dial failed with no good frame since.
  bool last_good(ms_t *at) const {
    if (have_good_)
      *at = good_at_;
    return have_good_;
  }
  bool dial_failed() const { return dial_failed_; }

 private:
  struct Pending {
    bool used = false;
    uint16_t id = 0;
    ms_t sent_at = 0;
    unsigned tries = 0;
    uint16_t len = 0;
    uint8_t payload[kPanelMaxFrame] = {};
  };
  struct Seen {
    bool used = false;
    uint16_t id = 0;
    uint8_t stamp[20] = {};
    ms_t at = 0;
    uint32_t connection = 0;
  };
  class Sink;
  friend class Sink;

  void dial(ms_t now);
  void begin_session(ms_t now);
  void end_session(CloudClose why, ms_t now);
  void on_frame(ByteView raw, ms_t now);
  bool open_frame(const CloudFrame &frame, CloudFrame *clear, ms_t now);
  void on_nak(const CloudFrame &frame, ms_t now);
  void note_acked(uint16_t id);
  bool in_acked(uint16_t id) const;
  void pump(ms_t now);
  bool write_frame(const char *type, uint16_t id, ByteView payload, ms_t now);
  void flush(ms_t now);
  uint16_t take_id();
  void adopt_id(uint16_t id);
  bool ensure_mark(uint16_t id, bool must);
  int64_t wall_s(ms_t now) const;

  TcpClient &tcp_;
  Store &store_;
  Random &random_;
  Log &log_;
  CloudLinkConfig cfg_;
  CloudLinkUser *user_ = nullptr;
  char panel_id_[8] = "";
  Stats stats_;

  CloudLinkState state_ = CloudLinkState::kOff;
  bool paused_ = false;
  bool started_ = false;
  ms_t now_ = 0;
  ms_t not_before_ = 0;
  ms_t backoff_ = kCloudBackoffInitialMs;
  ms_t connect_deadline_ = 0;
  ms_t session_start_ = 0;
  ms_t last_rx_ = 0;
  ms_t last_tx_ = 0;
  ms_t closing_until_ = 0;
  CloudClose closing_why_ = CloudClose::kNone;
  CloudClose last_close_ = CloudClose::kNone;
  uint32_t session_requests_ = 0;  // fixc (m1): requests of this session the user acknowledged
  uint32_t connection_ = 0;
  bool fast_redial_ = false;
  bool have_good_ = false;
  ms_t good_at_ = 0;
  bool dial_failed_ = false;

  // Message ids (options-and-state.md section 5).
  uint16_t last_id_ = 0;
  uint16_t mark_ = 0;
  bool mark_landed_ = false;
  ms_t mark_retry_at_ = 0;
  // fixc (M1): a write not made at start takes one of these; one comes back per
  // kCloudMarkRefillMs. A write that finds none waits, and ids past the mark wait with it.
  uint8_t mark_tokens_ = kCloudMarkBurst;
  ms_t mark_refill_at_ = 0;
  bool mark_owed_ = false;

  Pending pending_;
  uint16_t acked_[kCloudAckedRing] = {};
  size_t acked_head_ = 0, acked_count_ = 0;
  uint16_t last_acked_ = 0;

  uint8_t out_[kCloudOutBytes] = {};  // [len lo, len hi, payload...] one after the other
  size_t out_len_ = 0;
  uint8_t tx_[kCloudTxBytes] = {};
  size_t tx_len_ = 0;
  uint8_t rx_[kCloudRxBytes] = {};
  CloudReader reader_{rx_, sizeof(rx_), sizeof(rx_)};
  uint8_t build_[kCloudFrameMax] = {};
  uint8_t work_[kCloudFrameMax] = {};

  // DC-09.
  bool wall_known_ = false;
  int64_t wall_base_s_ = 0;
  ms_t wall_base_ms_ = 0;
  int64_t clock_offset_s_ = 0;
  Seen seen_[kCloudReplayCap];
};

}  // namespace vcore
