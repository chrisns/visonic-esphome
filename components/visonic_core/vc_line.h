#pragma once
// LineScheduler: the single owner of the panel UART (docs/design/line-scheduler.md).
//
// One frame reader feeds it (ruling R-33). It owes one acknowledgement per frame that wants
// one, keeps one transmit queue ordered by priority class and then by a shared sequence
// number, lets one request be in flight, hands every reply to the owner whose matcher takes
// it (late replies too, for a grace time), runs the three exclusive modes with a release that
// cannot fail, and keeps the line-global states: the session gap, the hold and the settle time
// after any session, flood silence, post-send delays, the baud switch, the restart wait and
// the login budget. Which request may go when is the contention matrix (vc_line_matrix.h).
//
// Four safety invariants are enforced here, at the admit path (safety-gates.md):
//   S3  no session-less config request and no session or master download unless the decoded
//       state is positively disarmed and idle and fresh enough;
//   S4  inside a session nothing is written but the holder's frames and acknowledgements;
//   S5  after any session: the gap, the hold (an arm waits at most 10 s after the session end)
//       and the settle time;
//   S7  every request carries its origin, set by the entry point. A cloud request can never
//       take the class or the owner of a Home Assistant command, and the reverse.
//
// It is a state machine. Nothing completes inside the call that asked for it: what a request
// comes to is told to its owner through LineUser::on_line, from pump(), on_frame() or tick().
// Transmit exists only in builds that are not observers; an observer build keeps the reader
// path and writes nothing.
//
// New design: no Python oracle (line-scheduler.md, first paragraph).

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_line_matrix.h"
#include "vc_panel_reader.h"
#include "vc_panel_state.h"
#include "vc_ports.h"
#include "vc_result.h"
#include "vc_time.h"

namespace vcore {

// ---------------------------------------------------------------------------- timing contract
// Each value is a row of docs/design/timing-contract.md.
inline constexpr ms_t kMinGapMs = 150;                  // D1-3.1.1
inline constexpr ms_t kMinGapUnknownMs = 190;           // D1-3.1.2
inline constexpr ms_t kAckSpacingMs = 150;              // D1-3.1.4
inline constexpr ms_t kMasterReplyTimeoutMs = 5000;     // D1-3.1.8
inline constexpr ms_t kQuietRxMs = 300;                 // T-A17
inline constexpr ms_t kPreemptAckWaitMs = 500;          // T-N19
inline constexpr ms_t kLateReplyGraceMs = 3000;         // T-A01
inline constexpr size_t kLateGraceCap = 2;              // T-N14
inline constexpr size_t kAckRingCap = 32;               // T-N25
inline constexpr size_t kCloudQueueCap = 2;             // T-A16
inline constexpr ms_t kCloudReplyTimeoutMs = 2000;      // T-A11
inline constexpr ms_t kReplyTailMs = 500;               // T-A10
inline constexpr ms_t kB0ReplyTailMs = 1500;            // T-A07
inline constexpr ms_t kCloudSlotHardMs = 30000;         // T-A12, the live 30 s (fixt, test-owner ruling 19 Dec 2026)
inline constexpr ms_t kCloudSynthAckMs = 500;           // T-A13
inline constexpr ms_t kCloudMaxDeferMs = 10000;         // T-A20
inline constexpr ms_t kConfigB0ReplyTimeoutMs = 3000;   // T-E11
inline constexpr ms_t kConfigAdmitWaitMs = 5000;        // T-E10
inline constexpr ms_t kSessionLoginTimeoutMs = 2000;    // T-E06
inline constexpr ms_t kSessionReplyTimeoutMs = 2000;    // T-E07
inline constexpr ms_t kSessionQuietMs = 1000;           // T-E02
inline constexpr ms_t kSessionGapMs = 10000;            // T-E03
inline constexpr ms_t kSessionGrantWaitMs = 15000;      // T-E05
inline constexpr ms_t kSessionMaxHoldMs = 8000;         // T-E15
inline constexpr ms_t kCloudSessionIdleMs = 3000;       // T-A08
inline constexpr ms_t kCloudSessionMaxHoldMs = 30000;   // T-N15
inline constexpr ms_t kPostSessionHoldMs = 10000;       // T-M05
inline constexpr ms_t kInstallerSettleMaxMs = 30000;    // T-M03
inline constexpr ms_t kSettlePollFirstMs = 500;         // T-N05
inline constexpr ms_t kSettlePollMs = 3000;             // T-N05
// Integration: a normal reading this soon after a session end does not end the hold. The
// panel can read disarmed for a moment and report installer programming after it (D09,
// mock-panel.md N9, seen live; the mock's firmware profile models the moment as 1 s).
inline constexpr ms_t kInstallerLateMs = 1500;
inline constexpr ms_t kStateFreshMs = 5000;             // T-N03
inline constexpr ms_t kStateStaleMs = 120000;           // T-N04
inline constexpr ms_t kParkWaitMs = 2000;               // T-N16
inline constexpr ms_t kImageAckDelayMs = 100;           // T-A06
inline constexpr ms_t kImageAckStep2FallbackMs = 1500;  // T-A05
inline constexpr ms_t kImageStreamHoldMs = 15000;       // D1-3.5.15: B0 polls wait this long after an F4
inline constexpr ms_t kCaptureIdleMs = 45000;           // T-A03
inline constexpr ms_t kCaptureCapMs = 1500000;          // T-A04
inline constexpr ms_t kMasterDownloadMaxHoldMs = 90000; // T-N24
inline constexpr ms_t kMasterRestartDelayMs = 90000;    // T-N18
inline constexpr ms_t kPanelQuietMs = 60000;            // T-H08
inline constexpr ms_t kPostSendExitMs = 1500;           // D1-3.1.11
inline constexpr ms_t kPostSendInitMs = 3000;           // D1-3.1.12
inline constexpr ms_t kPostSendEnrolMs = 2500;          // D1-3.1.13
inline constexpr ms_t kPostSendDetailsMs = 500;         // D1-3.1.14
inline constexpr ms_t kPostSendBaudMs = 2500;           // D1-3.1.15
inline constexpr ms_t kBaudRerateMs = 650;              // parity.md T17
inline constexpr uint8_t kLoginBudgetCap = 30;          // T-N01
inline constexpr ms_t kLoginRefillMs = 120000;          // T-N01
inline constexpr uint8_t kLoginReserveUser = 2;         // T-N02
inline constexpr uint8_t kLoginReserveAuto = 4;         // T-N02
// Flood recovery (D1 4.11, py_recovery.py:10-17).
inline constexpr ms_t kFloodWindowMs = 30000;
inline constexpr unsigned kFloodCount = 90;
inline constexpr ms_t kFloodSilenceMinMs = 120000;
inline constexpr ms_t kFloodSilenceMaxMs = 180000;
inline constexpr ms_t kFloodSettledWindowMs = 15000;
inline constexpr unsigned kFloodSettledCount = 15;

// Capacities (line-scheduler.md section 4.3).
inline constexpr size_t kLineCommandCap = 2;
inline constexpr size_t kLineMasterCap = 16;
inline constexpr size_t kLineConfigCap = 1;
inline constexpr size_t kLineQueueCap = kLineCommandCap + kLineMasterCap + kCloudQueueCap + kLineConfigCap + 2;
// The longest frame an owner submits: the panel's own limit (pyvisonic PACKET_MAX_SIZE,
// kPanelMaxFrame), so that a B0 table write of the config engine with a whole 0xB0 byte
// block (vc_panel_msg.h kMsgMaxBlock) fits. Phase 3b widened it from 64.
inline constexpr size_t kLineFrameMax = 0xF0;

enum class LineOwner : uint8_t { kMaster, kCloud, kConfig, kImage, kLine };
enum class LineOrigin : uint8_t { kHa, kCloud, kInternal };
enum class AckPolicy : uint8_t { kSpaced, kPrompt };
// Priority classes (section 4.1). Lower is first.
enum class TxClass : uint8_t { kVital = 0, kImmediate = 1, kAck = 2, kImage = 3, kUrgent = 4, kNormal = 5 };

// What an owner is told.
enum class LineNoteKind : uint8_t {
  kWritten,      // the request's frame was written
  kPanelAck,     // the panel acknowledged it
  kReply,        // a frame its matcher accepted
  kDone,         // the request is over: status kOk, kTimeout, kCancelled, kBusy, kRefused ...
  kGranted,      // a mode it asked for is granted
  kGrantFailed,  // a mode it asked for will not be granted: kBusy (try again) or kRefused (final)
  kReleased,     // its mode was released by the scheduler (watchdog, a command, park)
  kSettlePoll,   // master: ask the panel for its state now (after a session, or for a grant that needs a fresh one)
  kRefill,       // the login budget changed
  kFrame,        // master: a panel frame for its decoder (section 2, step 5)
  kFloodEnd,     // master: flood silence is over: kOk settled, kTimeout not settled
};

// Why a held mode ended (for logs and tests; never sent anywhere). Every caller of
// release_session names one, so no release is silent.
enum class LineRelease : uint8_t {
  kNone,
  kHolderDone,      // the holder ended its own mode (its EXIT, or the operation finished)
  kCommand,         // a Home Assistant command ended the cloud's session (matrix B, M-CMD x S-CLD)
  kPark,            // the scheduler parked
  kWatchdogIdle,    // kCloudSessionIdleMs without activity
  kWatchdogHold,    // the hold limit of the mode (kSessionMaxHoldMs, kCloudSessionMaxHoldMs, kMasterDownloadMaxHoldMs)
  kMasterStopped,   // the master stopped
  kMasterProblem,   // the master reported a link problem
  kStaleGrant,      // a grant for an ask its owner no longer wanted
  kCloudDown,       // the cloud connection closed
  kCloudPaused,     // the cloud pause (line-scheduler.md section 7.4)
  kCount,
};
const char *line_release_name(LineRelease why);

struct LineNote {
  LineNoteKind kind;
  uint16_t ticket;
  Status status;
  ByteView frame;  // kReply and kFrame only; valid during the call
  // An access denied that may answer a request this one pre-empted (section 2): it ends the
  // command, and must not be read as a wrong code.
  bool after_preempt = false;
};

class LineUser {
 public:
  virtual void on_line(const LineNote &note) = 0;

 protected:
  ~LineUser() = default;
};

// Says whether a received frame answers a request. Supplied by the owner.
using LineMatcher = bool (*)(const void *ctx, ByteView frame);

struct LineRequest {
  LineOwner owner = LineOwner::kMaster;
  LineOrigin origin = LineOrigin::kInternal;
  LineKind kind = LineKind::kMPoll;
  ByteView frame;
  LineMatcher matcher = nullptr;  // null: no reply expected
  const void *matcher_ctx = nullptr;
  ms_t post_delay_ms = 0;         // master only: the line is silent this long after the write
  bool session = false;           // a frame of the mode holder's own session or download
  bool kick = false;              // M-RST that ends a session nobody owns
  bool after_command = false;     // M-URG: the state request that follows a command
  bool login = false;             // the frame opens a download session (spends a token)
  bool baud_to_38400 = false;     // M-BAUD: the port is re-rated after the write
  // Phase 3b: the request waits for the panel's ACK and nothing else (pyvisonic's
  // waitforack with no reply type): the slot is held until the ACK or the reply timeout.
  bool wait_ack = false;
};

enum class LoginSpender : uint8_t { kMaster, kUser, kAuto, kCloud };

class LineScheduler final : private PanelReadSink {
 public:
  LineScheduler(SerialPort &serial, Store &store, const PanelState &state) : serial_(serial), store_(store), state_(state) {}

  void set_user(LineOwner owner, LineUser *user);
  // Phase 3b. How old the decoded state may be at a grant (S3, T-N03). Only the replay of
  // an oracle trace widens it: a replay cannot answer the state request the firmware would
  // send there. The firmware never calls it.
  void set_grant_state_age(ms_t age) { grant_age_ = age; }
  // Phase 3b. The master's baud probe and the panel's fall-back to 9600: change the rate
  // now and forget a partial frame read at the old one.
  void rerate(uint32_t baud, ms_t now);
  void set_ack_policy(AckPolicy policy) { ack_policy_ = policy; }
  // Reads the stored login budget (line-scheduler.md section 8). Call once at boot.
  void load_budget();

  // ---- input
  void on_bytes(ByteView bytes, ms_t now);
  // Timers: replies, modes, silence states, the queue.
  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  // ---- requests
  // A ticket (from 1), or why the request was refused at once.
  Result<uint16_t> submit(const LineRequest &request, ms_t now);
  // A pending mode ask under that ticket is withdrawn too (Phase 5: a cancelled config
  // operation must not be granted a session later).
  void cancel(uint16_t ticket, ms_t now);
  // ---- Phase 5: the config engine asks the master for a fresh state (G-N05), at most once
  // every kSettlePollMs. The master gets a kSettlePoll note.
  void request_state(ms_t now);
  // Image acknowledgement pair for a file that is complete (status 0 good, 1 bad). `zone` is
  // the zone number; the frames carry it in BCD, as the panel's header does.
  Status submit_image_ack(uint8_t zone, uint8_t uid, uint8_t image_id, uint8_t status, bool last_file, ms_t now);

  // ---- modes
  Result<uint16_t> request_session(LineOwner holder, LoginSpender spender, ms_t now);
  // Synchronous and cannot fail (section 6.1). `exit_written`: the holder has already written
  // the frame that closes it (the master's EXIT of its download, the cloud's own 0F), so the
  // scheduler owes none; the session end is stamped all the same.
  void release_session(ms_t now, bool exit_written = false, LineRelease why = LineRelease::kHolderDone);
  Result<uint16_t> request_master_download(ms_t now);
  // Only the master's own download mode: a stale flag in the master never ends a session
  // another owner holds.
  void release_master_download(ms_t now, bool exit_written = true, LineRelease why = LineRelease::kHolderDone) {
    if (mode_ == Mode::kMasterDownload)
      release_session(now, exit_written, why);
  }
  // The last release: why, whose mode, when. For logs and tests.
  struct LastRelease {
    LineRelease why = LineRelease::kNone;
    LineOwner holder = LineOwner::kLine;
    uint16_t ticket = 0;
    ms_t at = 0;
    ms_t held_ms = 0;
  };
  const LastRelease &last_release() const { return last_release_; }
  uint32_t releases() const { return releases_; }
  bool session_held() const { return mode_ == Mode::kSession; }
  bool master_download_held() const { return mode_ == Mode::kMasterDownload; }
  LineOwner mode_holder() const { return holder_; }

  // ---- line states the master reports
  void set_line_up(bool up) { line_up_ = up; }
  void set_master_starting(bool starting) { starting_ = starting; }
  void set_restart_wait(bool waiting, ms_t now);
  void park(ms_t now);
  bool parked() const { return parked_; }
  void set_panel_type_known(bool known) { type_known_ = known; }
  // An EXIT the firmware wrote for another reason than a release, or a decoded return of the
  // panel from installer or downloading to normal: both stamp the session end (section 7.1).
  void stamp_session_end(ms_t now);

  // ---- what the matrix sees
  bool column_active(LineColumn column, ms_t now) const;
  bool slot_busy() const { return slot_.used; }
  SlotColumn slot_column() const;
  bool flood_silent() const { return flood_ == Flood::kSilent; }
  // fixm (MO-20): pyvisonic decides to enter the flood silence only at its sequencer's 1 s
  // tick (py_visonic_sequencer.py:822), not at any packet. With a master attached the
  // scheduler keeps counting at every tick and the master asks at its own tick.
  void set_flood_start_on_master_tick(bool on) { flood_start_on_master_ = on; }
  void flood_master_tick(ms_t now) { check_flood(mono(now), true); }
  bool image_stream(ms_t now) const;
  uint8_t tokens() const { return tokens_; }

  struct Stats {
    uint32_t written = 0;
    uint32_t acks_written = 0;
    uint32_t acks_dropped = 0;       // the ring was full (kAckRingCap)
    uint32_t refused = 0;
    uint32_t dropped = 0;
    uint32_t never = 0;              // a request the matrix says cannot happen
    uint32_t origin_rejects = 0;     // S7: an owner and an origin that do not belong together
    uint32_t s4_blocked = 0;         // S4: a frame of another owner held back at the write
    uint32_t preempted = 0;
    uint32_t late_claimed = 0;
    uint32_t logins = 0;
    uint32_t checksum_faults = 0;
  };
  const Stats &stats() const { return stats_; }
  size_t acks_owed() const { return ack_count_; }
  size_t queued() const;
  // ---- Integration: "the panel may have changed" (line-scheduler.md section 13, MG-18,
  // CL-04). Bumped at the end of every session or download, and by every command or config
  // write written. The cloud's download cache is forgotten when it moves.
  uint32_t panel_changes() const { return panel_changes_; }

 private:
  enum class Mode : uint8_t { kNone, kSession, kMasterDownload };
  enum class Flood : uint8_t { kIdle, kSilent };
  struct Req {
    bool used = false;
    uint16_t ticket = 0;
    uint32_t seq = 0;
    LineRequest r;
    uint8_t bytes[kLineFrameMax] = {};
    uint8_t len = 0;
    TxClass cls = TxClass::kNormal;
    ms_t at = 0;  // submitted
  };
  // fixm (review 2 F7): a request leaves the queue with its bytes wiped, so a frame that
  // carried a code (a command, a login) is not left in RAM after it is written or dropped.
  static void forget_req(Req &q) {
    q.used = false;
    q.r.frame = ByteView();
    for (uint8_t &b : q.bytes)
      b = 0;
    q.len = 0;
  }
  struct Slot {
    bool used = false;
    uint16_t ticket = 0;
    LineOwner owner = LineOwner::kMaster;
    LineKind kind = LineKind::kMPoll;
    LineMatcher matcher = nullptr;
    const void *ctx = nullptr;
    ms_t written_at = 0;
    ms_t deadline = 0;
    ms_t hard = 0;
    bool panel_acked = false;
    bool replied = false;
    bool wait_ack = false;
  };
  struct Grace {
    bool used = false;
    uint16_t ticket = 0;
    LineOwner owner = LineOwner::kMaster;
    LineMatcher matcher = nullptr;
    const void *ctx = nullptr;
    ms_t deliver_until = 0;
    ms_t claim_until = 0;
  };
  struct ModeAsk {
    bool used = false;
    uint16_t ticket = 0;
    LineOwner holder = LineOwner::kConfig;
    LoginSpender spender = LoginSpender::kAuto;
    bool master = false;
    ms_t at = 0;
  };
  struct OwedAck {
    bool plain = false;
    ms_t at = 0;
  };

  void on_read(const PanelReadEvent &event) override;
  void dispatch(ByteView frame, ms_t now);
  void notify(LineOwner owner, LineNoteKind kind, uint16_t ticket, Status status, ByteView frame = ByteView(), bool after_preempt = false);
  Verdict verdict_for(const Req &req, ms_t now) const;
  bool may_write_now(const Req &req, Verdict verdict, ms_t now) const;
  void pump(ms_t now);
  bool write_ack(ms_t now);
  void write_request(Req &req, ms_t now);
  bool write_bytes(ByteView frame, ms_t now);
  void to_grace(ms_t now, bool preempted);
  void close_slot(ms_t now, Status status);
  void check_slot(ms_t now);
  void check_modes(ms_t now);
  void check_flood(ms_t now, bool may_start);
  bool flood_start_on_master_ = false;  // fixm (MO-20)
  void refill(ms_t now);
  bool spend_token(LoginSpender spender);
  bool grant_conditions(const ModeAsk &ask, ms_t now, Status *why) const;
  bool state_safe(ms_t now, ms_t max_age) const;
  bool line_silent(ms_t now) const;
  bool image_ack_due(ms_t now) const;
  bool f407_imminent(ms_t now) const;
  TxClass class_of(const LineRequest &r) const;
  Status check_origin(const LineRequest &r) const;
  size_t count(LineOwner owner, bool commands) const;
  void end_hold_if_normal(ms_t now);
  void clear_queue(bool keep_master, ms_t now);
  Status refuse_status(const Req &req, ms_t now) const;

  SerialPort &serial_;
  Store &store_;
  const PanelState &state_;
  LineUser *users_[5] = {};
  PanelReader reader_;
  ms_t now_ = 0;
  // The scheduler's own clock: the newest reading any caller has given. Callers read the
  // clock at different moments (the loop's reading for tick, the cloud role's fresh one for
  // its submit), so a later call can carry an older reading than a stamp already taken.
  // Every entry point runs on max(now, now_), so `now - stamp` never wraps (p4_strict race,
  // 19 Dec 2026: a wrapped idle time released the cloud's session 52 ms after its grant).
  ms_t mono(ms_t now) {
    if (now > now_)
      now_ = now;
    return now_;
  }
  AckPolicy ack_policy_ = AckPolicy::kSpaced;
  Stats stats_;

  Req queue_[kLineQueueCap];
  uint32_t seq_ = 0;
  uint16_t next_ticket_ = 1;
  Slot slot_;
  Grace grace_[kLateGraceCap];
  OwedAck acks_[kAckRingCap];
  size_t ack_head_ = 0, ack_count_ = 0;
  ms_t last_write_ = 0;
  ms_t ack_check_at_ = 0;  // when the despatcher looks at its queue after the last write
  ms_t poll_base_ = 0;     // its 10 ms polls run from here while it waits for replies
  ms_t poll_at(ms_t t) const;
  ms_t spaced_ack_due() const;
  bool wrote_any_ = false;
  ms_t last_ack_write_ = 0;
  ms_t last_rx_ = 0;
  bool type_known_ = false;
  uint16_t last_nonack_ticket_ = 0;
  LineOwner last_nonack_owner_ = LineOwner::kLine;
  ms_t last_preempt_ = 0;
  bool preempted_any_ = false;
  ms_t silent_until_ = 0;   // post-send delay
  bool baud_pending_ = false;
  ms_t baud_at_ = 0;

  // Modes.
  Mode mode_ = Mode::kNone;
  LineOwner holder_ = LineOwner::kLine;
  uint16_t mode_ticket_ = 0;
  ms_t mode_at_ = 0;
  ms_t mode_last_activity_ = 0;
  bool exit_owed_ = false;  // the reserved session-exit entry
  uint32_t panel_changes_ = 0;  // integration: see panel_changes()
  ModeAsk asks_[2];
  LastRelease last_release_;
  uint32_t releases_ = 0;
  bool session_end_known_ = false;
  ms_t session_end_ = 0;
  bool hold_open_ = false;
  bool hold_master_ = false;
  uint8_t mode_logins_ = 0;   // login frames written in this stay  // the hold follows the master's own download
  ms_t next_settle_poll_ = 0;
  ms_t next_state_ask_ = 0;  // a grant waits for a fresh state: the master is asked

  // Image.
  bool stream_ = false;
  ms_t stream_start_ = 0;
  ms_t last_f4_ = 0;
  bool img_pending_ = false;
  uint8_t img_f407_[13] = {};
  uint8_t img_f410_[13] = {};
  bool img_f407_written_ = false;
  bool img_f410_due_set_ = false;
  ms_t img_f410_due_ = 0;
  ms_t img_f407_at_ = 0;
  ms_t img_due_ = 0;
  bool img_last_file_ = false;

  // Line-global states.
  bool line_up_ = false;
  bool starting_ = false;
  bool restart_wait_ = false;
  bool parked_ = false;
  ms_t park_until_ = 0;
  bool command_in_wait_ = false;
  Flood flood_ = Flood::kIdle;
  ms_t flood_start_ = 0;
  ms_t flood_eligible_since_ = 0;
  bool flood_eligible_ = false;
  // fixm (MO-20): the counts in 100 ms slots, so that the three 10 s windows end where
  // pyvisonic's do, at the moment of the check (py_recovery.py:53-67), to within 100 ms
  // at their far edge. One-second slots moved the start of the silence by up to a second.
  static constexpr ms_t kFloodSlotMs = 100;
  static constexpr size_t kFloodSlots = kFloodWindowMs / kFloodSlotMs;             // 300
  static constexpr size_t kFloodAllSlots = kFloodSettledWindowMs / kFloodSlotMs;   // 150
  uint8_t flood_target_[kFloodSlots] = {};  // target frames per slot of the window
  uint8_t flood_all_[kFloodAllSlots] = {};  // all frames per slot
  ms_t flood_slot_ = 0;
  void flood_roll(ms_t now);

  ms_t grant_age_ = kStateFreshMs;

  // Login budget.
  uint8_t tokens_ = 0;
  ms_t refill_at_ = 0;
};

}  // namespace vcore
