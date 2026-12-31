#pragma once
// Derived from pyvisonic 4.1.6: the sequencer (py_visonic_sequencer.py:284-1539), the
// parts of the despatcher that are not pacing (py_visonic_despatcher.py:146-171, 252-273,
// 342-354), the public commands (py_visonic.py:188-460), the baud probe
// (client_connection_test.py:111-193) and the sends that live in the receive handlers
// (py_visonic_message_handling.py:209-222, 319-354, 486-492, 724-779, 902-916, 982-994,
// py_visonic_message_b0_chunk.py:844-861, py_visonic_message_base.py:102-135).
//
// PanelMaster: Phase 3b, the active PowerLink master. A state machine on the line scheduler
// (vc_line.h), which owns every byte on the UART, paces it and enforces S3, S4, S5 and S7
// at its admit path. The master decides what to send and when, on pyvisonic's 1 s tick, and
// feeds every panel frame the scheduler hands it to the decoder (vc_decode.h).
//
// Where it is not pyvisonic (each is a design of docs/design/boot-recovery.md, reviewed by
// hand, with no oracle):
//   * the boot reads the panel state before any login and decides S3 (B4 to B7); an armed
//     panel gets no login and the master runs in limited mode (section 3);
//   * one stay in the master download mode per try, EXIT and the session gap between tries,
//     at most kStartLoginMax logins in a start, never another code (section 2a, row R13);
//   * the failure ladder ends in Standard mode with a reason and a retry rule (section 6);
//   * a restart inside one firmware run is warm when S3 forbids the download (section 4);
//   * the enrol limit is real (kEnrolMaxAttempts, row R16);
//   * the clock write is behind a flag, needs a trusted wall clock, and is a download-class
//     write: S3, the gap, a token;
//   * park() for the shutdown and OTA hook (section 7).
//
// The two codes are build data (MasterConfig). They go into frames and nowhere else: the
// master logs no frame and no code (S6).

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_decode.h"
#include "vc_line.h"
#include "vc_ops.h"
#include "vc_panel_model.h"
#include "vc_panel_state.h"
#include "vc_ports.h"
#include "vc_result.h"
#include "vc_time.h"

namespace vcore {

// ---------------------------------------------------------------------------- timing contract
// Rows of docs/design/timing-contract.md where they have one; otherwise the pyvisonic line.
inline constexpr ms_t kMasterTickMs = 1000;            // the sequencer's 1 s loop (D1 3.3)
inline constexpr unsigned kKeepAliveTicks = 15;        // py_panel_type_data.py:74, type 8
inline constexpr unsigned kKeepAliveUnknownTicks = 25; // py_const.py:86, before the 3C
inline constexpr unsigned kPowerlinkLostTicks = 100;   // py_const.py:109 (more than this)
inline constexpr unsigned kWatchdogTicks = 120;        // py_const.py:77
inline constexpr unsigned kEnrolRetryTicks = 60;       // T-N20
inline constexpr unsigned kEnrolMaxAttempts = 10;      // T-N12
inline constexpr unsigned kStartLoginMax = 4;          // T-N21
inline constexpr unsigned kStartLoginFailLimit = 3;    // T-N11
inline constexpr unsigned kExitDownloadMaxRepeats = 5; // T-N13
inline constexpr unsigned kBootStatePolls = 3;         // T-N09
inline constexpr ms_t kStartupRetryMs = 60000;         // T-N10
inline constexpr ms_t kStartFailedRetryMs = 3600000;   // T-N22
inline constexpr ms_t kStartFaultRetryMs = 86400000;   // T-N23
inline constexpr ms_t kDownloadStallMs = 3000;         // py_visonic_sequencer.py:715-723
inline constexpr ms_t kDownloadFirstDataMs = 60000;    // py_const.py:97
inline constexpr ms_t kPanelDetailsWaitMs = 7000;      // py_visonic_sequencer.py:1012-1014
inline constexpr ms_t kB0FlushGapMs = 10000;           // py_visonic_sequencer.py:60
inline constexpr ms_t kB0PendingMs = 10000;            // py_visonic_sequencer.py:1611
inline constexpr ms_t kB0StateFreshMs = 1000;          // py_visonic_sequencer.py:61
inline constexpr unsigned kPollSetTicks = 45;          // py_const.py:131, one set of four
inline constexpr unsigned kStandardPollTicks = 22;     // py_const.py:111, one set of four
inline constexpr unsigned kStandardCheckTicks = 180;   // py_visonic_sequencer.py:1153
inline constexpr ms_t kPanelSilentMs = 240000;         // py_const.py:127 (T-H03 outside PowerLink)
inline constexpr unsigned kNoPacketPasses = 30;        // py_const.py:123
inline constexpr ms_t kBaudCheckMs = 600;              // py_visonic.py:358: the panel's "invalid command 4"
inline constexpr ms_t kTimeErrorS = 3;                 // py_const.py:134
inline constexpr unsigned kTimeErrorTimes = 3;         // py_visonic_message_base.py:121
inline constexpr ms_t kPostSendSirenMs = 1000;         // py_types_sending.py:95, kept with the command (erratum E-10)
inline constexpr ms_t kPostSendTimeLoginMs = 500;      // py_types_sending.py:53, DOWNLOAD_TIME (the clock write's login)
inline constexpr ms_t kPostSendSetTimeMs = 1000;       // py_types_sending.py:57, SETTIME
inline constexpr ms_t kBaudProbeWaitMs = 5000;         // D1-3.6.5: one rate of the probe (vc_tap.h kBaudProbeMs)
inline constexpr unsigned kBaudProbeRates = 4;         // stored, other, stored, other (vc_tap.h kBaudProbeTries)

// Integration: the image acknowledgement is held back while no arena slot could take the
// next file (film-streaming.md section 7, pace then drop). vc_cloud_side.h implements it.
class AckPacer {
 public:
  // May a good file's acknowledgement go now, so that the panel sends the next header?
  virtual bool may_ack(ms_t now) = 0;
  // The pace ran out (kFilmPaceMaxMs): the files waiting on the cloud are dropped for it.
  virtual void pace_expired(ms_t now) = 0;

 protected:
  ~AckPacer() = default;
};
inline constexpr ms_t kFilmPaceMaxMs = 20000;  // T-N07

// What each panel type can do: pyvisonic's pmPanelConfig (py_panel_type_data.py, whose
// columns start at type -1). Types 7 to 16 are PowerMaster panels (CFG.POWERMASTER); 0 to 6
// are PowerMax, which this firmware does not drive. The type comes from the panel's 3C; the
// build's type stands in until one arrives.
struct PanelTypeCaps {
  bool powermaster = false;  // CFG.POWERMASTER: a type this firmware may drive
  bool ab_crc_alt = false;   // CFG.AB_CRC_TYPE_ALT: AB frames carry the alternate checksum
  bool auto_enrol = false;   // CFG.AUTO_ENROL: the master sends ENROL on its own
  uint8_t zones = 0;         // CFG.WIRELESS + CFG.WIRED
};
constexpr PanelTypeCaps panel_type_caps(uint8_t type) {
  if (type < 7 || type > 16)
    return PanelTypeCaps{};
  // 13 (PowerMaster-360) and 16 (PowerMaster-360R): plain checksum, no auto enrol.
  const bool pm360 = type == 13 || type == 16;
  return PanelTypeCaps{true, !pm360, !pm360, static_cast<uint8_t>(type == 7 ? 30 : 64)};
}

// What the build gives the master. Codes are compiled in (S6, the answer to R-03).
struct MasterConfig {
  bool have_download_code = false;
  uint8_t download_code[2] = {};
  bool have_user_code = false;
  uint8_t user_code[2] = {};
  // The build's panel type (panel.type in the YAML), used until the panel's 3C reports its
  // own: 7 PowerMaster-10, 8 PowerMaster-30, 10 PowerMaster-33, 13 -360, 16 -360R.
  uint8_t panel_type = 8;
  // Write the panel's clock from a trusted wall clock (MO-29's three frames). Off in the
  // schema; turn it on in the YAML when the panel clock should follow a trusted wall clock.
  bool time_sync = false;
  // Logins in one stay in the download mode: pyvisonic's two (PANEL_DETAILS, then
  // DOWNLOAD_DL), or one (R-26). Both are written inside one stay.
  uint8_t logins_per_stay = 2;
  // Ask the panel for its state before a login when the last decoded state is older than
  // the scheduler's freshness (B6). The replay of an oracle trace cannot answer a frame the
  // oracle never sent, so the trace glue turns this off and widens the scheduler's age.
  bool boot_state_reads = true;
  // panel.baud: 9600. The set-baud command is never sent, so the line is never moved to
  // 38400. The probe still tries both rates, starting from the stored one.
  bool no_baud_change = false;
};

// pyvisonic's immediate answer to a command (py_enum.py AlCommandStatus), which the traces
// record, plus the firmware's own refusals.
enum class MasterResult : uint8_t {
  kSuccess,
  kDownloadInProgress,
  kInvalidState,
  kEntityIncorrect,
  kPanelConfigPrevented,
  kRecoveryInProgress,
  kNoConnection,
  kBusy,      // the line takes no command now (flood silence, a third command)
  kNoCode,    // the build has no user code
  kParked,
};
const char *master_result_name(MasterResult result);  // SUCCESS, FAIL_DOWNLOAD_IN_PROGRESS, ...
Outcome master_result_outcome(MasterResult result);

// The sequencer's states (py_visonic_sequencer.py:95-114), the firmware's own in front.
enum class MasterStep : uint8_t {
  kIdle,              // not started
  kProbe,             // B3: the baud probe
  kLookForBridge,     // the 1 s that pyvisonic spends on bridge probes, which are not sent
  kReset,
  kInitialise,
  kWaitDetails,
  kGettingB0,
  kEpromInit,
  kEpromTrigger,
  kEpromStarted,
  kEpromDoing,
  kEpromComplete,
  kCreateSensors,
  kExitDownload,
  kEnrolling,
  kWaitEnrol,
  kAimStandard,
  kDoingStandard,
  kDoingStandardPlus,
  kDoingPowerlink,
  kRestartWait,       // R8, R20: the 90 s between a stop and the restart
  kFloodSilent,       // R19: flood silence, nothing counts
  kStopped,
};
const char *master_step_name(MasterStep step);

class PanelMaster final : public LineUser {
 public:
  PanelMaster(LineScheduler &line, PanelState &state, PanelDecoder &decoder, SerialPort &serial, Store &store, Clock &clock)
      : line_(line), st_(state), dec_(decoder), serial_(serial), store_(store), clock_(clock) {}

  void configure(const MasterConfig &config) { cfg_ = config; }
  void set_ack_pacer(AckPacer *pacer) { pacer_ = pacer; }  // integration (vc_cloud_side.h)
  bool ack_held() const { return held_ack_.held; }
  // camera (19 Dec 2026): the zones Home Assistant asked a capture of (request_capture), and
  // when. The next capture of such a zone inside kCaptureExpectMs (T-A02) is Home Assistant's.
  void note_ha_capture(uint8_t zone, ms_t now);
  bool take_ha_capture(uint8_t zone, ms_t now);
  static constexpr ms_t kHaCaptureExpectMs = 60000;  // T-A02, the cloud's kCaptureExpectMs
  const MasterConfig &config() const { return cfg_; }

  // ---- the life of the master
  // Boot: B1 and B2. `stored_baud` 0 reads the baud record from the store.
  void start(ms_t now, uint32_t stored_baud = 0);
  // A stop with no park (the host's "stop the master"): the port is closed and nothing is
  // sent. What is decoded is forgotten.
  void stop(ms_t now);
  // The shutdown and OTA hook (boot-recovery.md section 7). Refuses everything new from now on.
  void park(ms_t now);
  bool parked() const { return parked_; }
  // start() was called: the link reads and writes from then on, also when stopped or parked.
  bool started() const { return started_; }

  // ---- input. Bytes reach the scheduler; the scheduler calls on_line().
  void on_line(const LineNote &note) override;
  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  // ---- commands (S7: the origin comes from the entry point). The frame carries the build's
  // user code (G-H04), or the download code for a PowerMaster bypass (vis:427).
  MasterResult command(Command command, Origin origin, uint8_t zone, uint8_t count, ms_t now);
  // The PanelModel's submit (vc_panel_model.h): a ticket, and `done` once the panel has
  // acknowledged the command, denied it or not answered.
  Ticket submit_command(const CommandRequest &request, CommandDone done, Outcome *refused);
  // Ask the panel for its state, at most once every kSettlePollMs (the scheduler counts).
  void request_state(ms_t now) { line_.request_state(now); }

  // ---- what the surface and the tests read
  MasterStep step() const { return step_; }
  uint32_t baud() const { return baud_; }
  LimitedReason limited_reason() const { return limited_; }
  // The panel type in use (the 3C's once it has come) and whether it was refused (F4).
  uint8_t panel_type() const { return type_; }
  bool panel_type_refused() const { return type_refused_; }
  bool limited_decided() const { return limited_decided_; }
  bool code_mismatch() const { return code_mismatch_; }
  // fixm (review 2 F3): the last clock write did not hold or was refused; no new one for a day.
  bool time_write_failed() const { return time_.failed; }
  // The panel's clock agrees with the trusted one to within 5 s (set from each A5 time reading).
  bool time_known() const { return time_known_; }
  CodeDoubt code_doubt() const { return code_doubt_; }
  bool startup_success() const { return startup_sent_; }
  bool download_done() const { return dec_.eprom_done(); }
  unsigned start_logins() const { return start_logins_; }
  unsigned start_denials() const { return start_denials_; }
  unsigned enrol_attempts() const { return enrol_attempts_; }
  bool store_reset() const { return store_reset_; }
  bool in_restart_wait() const { return step_ == MasterStep::kRestartWait; }
  bool panel_allows_bypass() const { return dec_.eprom_done(); }
  // The pyvisonic flag that refuses commands while the download runs.
  bool download_mode() const { return pm_download_mode_; }

  struct Stats {
    uint32_t logins = 0;          // 24 frames written
    uint32_t restarts = 0;        // master restarts (R8, R19, R20)
    uint32_t warm_restarts = 0;
    uint32_t probes = 0;          // probe requests written
    uint32_t commands = 0;        // commands written
    uint32_t time_writes = 0;     // clock writes
    uint32_t refused = 0;         // requests the scheduler refused at once
  };
  const Stats &stats() const { return stats_; }

 private:
  enum class Prio : uint8_t { kImmediate, kAck, kUrgent, kNormal };
  enum class Want : uint8_t { kNone, kAck, kA5, kA5Only, k3C, k3F, kAD };
  struct Pending {  // a request of the master's that the scheduler holds
    bool used = false;
    uint16_t ticket = 0;
    uint8_t type = 0;   // the frame's class byte
    uint8_t sub = 0;    // B0 / A2 / AB sub-type
    bool login = false;
    bool command = false;
    bool download = false;  // DOWNLOAD_DL: sets the download flag when written
    bool b0_tags = false;
    uint8_t tags[16] = {};
    uint8_t tag_count = 0;
    Want want = Want::kNone;
    Prio prio = Prio::kNormal;
    bool written = false;
    uint8_t image_zone = 0;
  };
  struct TimeWrite {  // the clock write of the flag (MO-29's three frames)
    bool wanted = false;
    unsigned errors = 0;
    // fixm (review 2 F3): a write is checked by the next reading and backed off for a day
    // when it did not hold or the panel refused its login.
    bool in_stay = false;   // the write's login is written and its reading not yet in
    bool verify = false;    // the write's EXIT is written: the next reading must agree
    bool failed = false;    // the last write did not hold, or was refused
    ms_t hold_until = 0;    // no new write before this
  };

  // The sequencer.
  void pass(ms_t now);
  void go(MasterStep step);
  void run_probe(ms_t now);
  void probe_send(ms_t now);
  bool global_checks(ms_t now);
  void do_initialise(ms_t now);
  void do_wait_details(ms_t now);
  void do_getting_b0(ms_t now);
  void do_eprom_trigger(ms_t now);
  void do_eprom_started(ms_t now);
  void do_eprom_doing(ms_t now);
  void do_eprom_complete(ms_t now);
  void do_create_sensors(ms_t now);
  void do_exit_download(ms_t now);
  void do_enrolling(ms_t now);
  void do_wait_enrol(ms_t now);
  void do_aim_standard(ms_t now);
  void do_running(ms_t now);

  // Errors the panel reported (py_visonic_sequencer.py:398-452).
  enum class PanelError : uint8_t { kNone, kDeniedDownload, kDeniedPin, kDeniedStop, kDeniedCommand, kExit, kRetry, kTimeout, kB0Invalid };
  PanelError panel_error();
  void clear_errors();

  // Sends.
  Status send(const uint8_t *body, size_t len, Prio prio, LineKind kind, Want want, ms_t now, bool alt_checksum = false,
              Pending *info = nullptr, LineOrigin origin = LineOrigin::kInternal);
  Status send_simple(uint8_t type, Prio prio, LineKind kind, ms_t now);
  void reset_panel_interface(ms_t now);
  void send_exit(Prio prio, ms_t now);
  void send_stop(Prio prio, ms_t now);
  void send_init(ms_t now);
  void send_alive(ms_t now);
  void send_restore_status(ms_t now);  // _trigger_restore_status
  void send_status(Prio prio, ms_t now);  // STATUS_SEN
  void send_bypasstat(ms_t now);
  void send_login(bool details, ms_t now);
  void send_dl(ms_t now);
  void send_enrol(ms_t now);
  void queue_b0(const uint8_t *tags, size_t count, Prio prio, ms_t now);
  void queue_b0_one(uint8_t tag, Prio prio, ms_t now) { queue_b0(&tag, 1, prio, now); }
  void fetch_panel_status(Prio prio, ms_t now) { queue_b0_one(0x24, prio, now); }
  void flush_b0_wanted(ms_t now);
  void request_missing(ms_t now);
  void clear_queue(bool keep_immediate, ms_t now);
  bool queue_empty() const;
  Pending *pending(uint16_t ticket);
  void forget(uint16_t ticket);

  // Frames from the panel.
  void on_panel_frame(ByteView frame, ms_t now, bool damaged);
  void after_decode(ms_t now);
  void boot_read(ByteView frame, ms_t now);
  void note_b0_reply(ByteView frame);
  void handle_image_ack(ms_t now);
  void release_held_ack(ms_t now);
  void check_time(ms_t now);

  // Modes and the ladder.
  void set_mode(MasterMode mode);
  void want_download(ms_t now);
  void on_granted(ms_t now);
  void on_grant_failed(Status why, ms_t now);
  // Review 3: a mode ask the master gives up is withdrawn from the scheduler, so that it is
  // never granted to nobody nor fails into a step that has moved on.
  void withdraw_ask(ms_t now);
  void end_try(bool denied, ms_t now, unsigned delay_loops = 0);
  void limited(LimitedReason reason, ms_t now);
  void fault(LimitedReason reason, ms_t now);
  bool may_retry_start(ms_t now) const;
  void begin_start(ms_t now);
  void report_problem(LinkProblem what, ms_t now);
  void restart_now(ms_t now);
  void push(DecodeEventKind kind, ms_t now);
  void save_baud(uint32_t baud, ms_t now, bool to_store = true);
  void rerate(uint32_t baud, ms_t now);
  void startup_success(ms_t now);
  void begin_baud_change(ms_t now);

  // A good file's acknowledgement held back by the pacer.
  struct HeldAck {
    bool held = false;
    uint8_t zone = 0, uid = 0, id = 0;
    bool last = false;
    ms_t since = 0;
  };
  AckPacer *pacer_ = nullptr;
  HeldAck held_ack_;
  struct HaCapture {
    bool used = false;
    uint8_t zone = 0;
    ms_t at = 0;
  };
  HaCapture ha_captures_[4];
  LineScheduler &line_;
  PanelState &st_;
  PanelDecoder &dec_;
  SerialPort &serial_;
  Store &store_;
  Clock &clock_;
  MasterConfig cfg_;
  Stats stats_;

  // Life.
  bool running_ = false;
  bool started_ = false;
  bool parked_ = false;
  bool ever_downloaded_ = false;  // in this firmware run: a later restart may be warm
  bool store_reset_ = false;
  MasterStep step_ = MasterStep::kIdle;
  MasterStep prev_step_ = MasterStep::kIdle;
  ms_t now_ = 0;
  ms_t pass_at_ = 0;
  bool pass_due_ = false;
  bool init_slept_ = false;
  unsigned counter_ = 0;
  unsigned delay_loops_ = 0;
  unsigned no_packet_passes_ = 0;
  bool any_packet_ = false;
  ms_t last_rx_ = 0;
  ms_t restart_at_ = 0;
  // The running mode the restart wait began from: the wait's frames are decoded as in it.
  MasterMode wait_mode_ = MasterMode::kStopped;

  // The probe (B3) and the baud.
  uint32_t baud_ = 0;
  uint32_t stored_baud_ = 0;
  unsigned probe_tries_ = 0;
  ms_t probe_at_ = 0;
  bool probe_written_ = false;
  bool baud_changing_ = false;
  bool baud_change_tried_ = false;  // R12: not tried again in this run
  bool baud_set_due_ = false;
  bool baud_save_due_ = false;  // fixm (review 2 F7): 38400 is saved at the first valid frame read at it
  ms_t baud_check_at_ = 0;

  // The boot's own state read (B4): a status decoded with the decode gates off.
  bool boot_known_ = false;
  PartitionStatus boot_status_ = PartitionStatus::kUnknown;
  bool boot_alarm_ = false;
  ms_t boot_at_ = 0;
  unsigned boot_polls_ = 0;

  // pyvisonic's flags.
  bool pm_download_mode_ = false;
  bool pm_download_complete_ = false;
  bool pm_download_in_progress_ = false;
  bool force_standard_ = false;
  bool stop_trying_download_ = false;
  bool allow_ack_restore_ = false;
  bool received_plink_ack_ = false;
  bool panel_wants_enrol_ = false;
  bool init_supported_ = false;
  uint8_t type_ = 8;           // the panel type in use: the build's, then the 3C's (F4)
  bool type_refused_ = false;  // the 3C named a type this firmware does not drive
  PanelTypeCaps caps() const { return panel_type_caps(type_); }
  void refuse_panel_type(ms_t now);
  bool startup_sent_ = false;
  bool details_sent_ = false;
  ms_t details_sent_at_ = 0;
  unsigned panel_state_trigger_ = 5;
  unsigned keep_alive_ = 0;
  unsigned powerlink_ = 0;
  unsigned watchdog_ = 0;
  uint32_t writes_seen_ = 0;
  ms_t last_b0_flush_ = 0;
  bool b0_flushed_ = false;
  ms_t last_dl_login_ = 0;
  ms_t download_first_ = 0;
  ms_t lastrecv_mark_ = 0;
  bool lastrecv_set_ = false;
  uint8_t next_block_ = 0;     // the next block of the list to ask for

  // Errors the panel reported.
  bool access_denied_ = false;
  uint8_t denied_type_ = 0;    // the class of the last non-ACK frame written when it came
  bool denied_after_preempt_ = false;
  bool exit_received_ = false;
  bool retry_received_ = false;
  bool timeout_received_ = false;
  uint8_t b0_invalid_ = 0;
  uint8_t last_type_ = 0;      // the class of the last non-ACK frame the master wrote

  // The B0 requests (py_visonic_sequencer.py:1594-1626).
  uint8_t wanted_[32] = {};     // bit set of tags
  uint8_t waiting_[32] = {};
  ms_t pending_at_[256] = {};   // when each tag was last asked for, 0 for never
  bool state_deferred_ = false;
  bool state_decoded_ = false;
  ms_t state_decoded_at_ = 0;

  // The download stay and the ladder (boot-recovery.md sections 2a, 3, 6).
  bool asked_mode_ = false;
  bool ask_for_time_ = false;  // fixm (review 2 F2): the ask in hand is the clock write's, not a start's
  uint16_t mode_ticket_ = 0;
  bool mode_held_ = false;
  unsigned stay_logins_ = 0;
  bool stay_dl_sent_ = false;
  unsigned start_logins_ = 0;   // logins of this start with no completed download between
  unsigned start_denials_ = 0;
  unsigned exit_repeats_ = 0;
  unsigned enrol_attempts_ = 0;
  bool limited_decided_ = false;
  LimitedReason limited_ = LimitedReason::kNone;
  bool faulted_ = false;
  ms_t retry_at_ = 0;
  bool failed_once_ = false;
  bool code_mismatch_ = false;
  CodeDoubt code_doubt_ = CodeDoubt::kNone;
  bool last_download_at_known_ = false;
  ms_t last_download_at_ = 0;
  TimeWrite time_;
  bool time_known_ = false;
  bool time_exit_pending_ = false;
  bool release_on_exit_ = false;    // a failed try leaves its stay with the next EXIT  // the clock write's EXIT releases the mode when written     // the offset of the panel's clock from a trusted one is known
  bool blocks_kept_ = false;
  bool login_after_reset_ = false;  // B7 waits for the reset frames of B5 to be written
  bool login_ask_due_ = false;
  ms_t login_ask_at_ = 0;    // the blocks of this start are kept for its next try (2a)
  // The command the surface is waiting on (one at a time, line-scheduler.md 5.3).
  uint16_t last_sent_ticket_ = 0;  // fixm (review 2 F4): the ticket of the last frame send() tracked, 0 for none
  uint16_t cmd_frame_ticket_ = 0;  // fixm (review 2 F4): the ticket of the command frame command() just queued
  bool cmd_waiting_ = false;
  uint16_t cmd_ticket_ = 0;
  Ticket cmd_public_ = 0;
  Ticket next_public_ = 1;
  CommandDone cmd_done_{};
  void finish_command(Outcome outcome);

  // The master's requests the scheduler holds.
  static constexpr size_t kPendingCap = kLineMasterCap + kLineCommandCap + 4;
  Pending pend_[kPendingCap];
  bool cmd_in_hand_ = false;
};

}  // namespace vcore
