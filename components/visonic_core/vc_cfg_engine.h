#pragma once
// Mirrors the reference tree's panel_config/engine.py and manager.py.
//
// CfgEngine: the panel configuration engine (plan Phase 5). It reads and changes settings,
// enrols and removes devices, and refreshes what Home Assistant shows, through the line
// scheduler as the owner `config`. Every operation is a C++20 coroutine on the core's
// executor (core-contracts.md section 6, spike E): a caller starts it, it ends with one
// outcome, and it can be cancelled between any two steps by destroying it.
//
// Two ways to the panel, as in the reference:
//   * session-less B0 requests by index or table (B0 01 35, B0 01 42 to read, B0 00 35 and
//     B0 00 42 to write) for every setting whose index is proven on a panel. No login;
//   * a download session for everything else: the scheduler grants session mode (S3, the
//     gap, a quiet line, a login token), the engine writes the login, waits for the 3C,
//     waits 200 ms, writes ONE command, takes its reply, and the scheduler writes the
//     0F when the engine lets the mode go, on every way out (SessionScope).
//
// What it keeps from the reference (arbiter-manager-triage.md sections 2 and 9):
//   EN-01  one operation at a time: start() refuses a second with kBusy and the job table
//          offers it again when this one has ended;
//   EN-08  up to kEngineMaxAttempts attempts with a fixed wait between them. Nothing is held
//          while it waits: no mode, no slot, no ticket (G-K09);
//   EN-09  the session attempt, with the not-ready 3C (G-K14) and access denied as final (G-K13);
//   EN-10  a command judged by reading back. An enrol or delete whose effect is not known is
//          never sent again blind (G-K07);
//   EN-11  a B0 write is read back and sent again on a mismatch (G-K06);
//   MG-20  check_safe_to_configure: cfg_check_safe() before every attempt (S3, G-K01);
//   MG-37  the wait, with nothing held, for the gap and the settle after any session (S5);
//   MG-46  the automatic refresh keeps to its share of the login budget (G-K11);
//   MG-51  a secret, a device record field, a multi-byte value and a value the map does not
//          allow are refused before anything is sent (G-K02, G-K04, G-K15, G-K17).
// What it does not have: the TCP link, the guard and the private reads of pyvisonic (the
// scheduler owns the line), and any read of the download code (it is a build secret, G-K05).
// It never holds a SecretPass: a code cannot be read, written or returned through it.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_cfg_plan.h"
#include "vc_coro.h"
#include "vc_engine_frames.h"
#include "vc_line.h"
#include "vc_map.h"
#include "vc_ops.h"
#include "vc_panel_frame.h"
#include "vc_panel_state.h"
#include "vc_result.h"

namespace vcore {

// ---------------------------------------------------------------------------- timing contract
// Each value is a row of docs/design/timing-contract.md.
inline constexpr uint8_t kEngineMaxAttempts = 4;                // T-E01
inline constexpr ms_t kSessionCommandDelayMs = 200;             // T-E04
inline constexpr ms_t kSessionBackoffMs = 3000;                 // T-E08
inline constexpr ms_t kConfigB0BackoffMs = 2000;                // T-E12
inline constexpr uint8_t kSessionFailureLimit = 3;              // T-M07
inline constexpr ms_t kConfigFirstRefreshMs = 90000;            // T-M08
inline constexpr ms_t kConfigRetryMs = 300000;                  // T-M09
inline constexpr uint8_t kConfigMaxAutoFailures = 5;            // T-M09
inline constexpr ms_t kConfigCoreFreshMs = 120000;              // T-M10
inline constexpr size_t kConfigBatch = 64;                      // T-M11
inline constexpr uint8_t kConfigAutoSessionReads = 6;           // T-M12
inline constexpr ms_t kConfigAutoSessionPeriodMs = 3600000;     // T-M12
// How often the wait for the gap and the settle looks again. It holds nothing (MG-37).
inline constexpr ms_t kConfigSettleLookMs = 500;
// A refresh asked for by a person opens at most this many sessions in one job. More would
// pass the job's 300 s limit with the 10 s gap between them. What is left is read first by
// the next refresh. New in this port (the Phase 5 report, deviations).
inline constexpr uint8_t kConfigSessionReadsPerJob = 6;
// ---- fixh (config-ha review F3): a person's share of the login budget. An operation of a
// Home Assistant job may ask for its first session only while fewer than this many of
// people's logins fall in the last hour (kConfigAutoSessionPeriodMs); once it has had one it
// is never cut by the share, so an enrol does not stop between its enrol and its zone type.
// One operation adds at most about 8 more. With the automatic share (T-M12, 6) that stays
// within the bucket's refill of 30 an hour (T-N01): a loop in an automation can no longer
// drain the bucket to the user reserve and lock the cloud and the automatic refresh out.
// The reserves of R-04 (4 and 2) are unchanged. T-M15.
inline constexpr uint8_t kConfigUserLoginsPerHour = 16;
// Known values kept for get_settings and the config entities. Oldest out first.
inline constexpr size_t kConfigKnownCap = 256;
// Settings an automatic refresh has given up on (MG-46). Oldest out first.
inline constexpr size_t kConfigGiveUpCap = 16;
// Settings the `entities` scope reads: the config entities of the YAML, panel and zone ones
// together (config.entities and config.zone_entities).
inline constexpr size_t kConfigEntityCap = 32;

// What an operation ends with. The names are the error codes of ha-surface.md section 7.3.
enum class CfgCode : uint8_t {
  kOk = 0,
  kNotReady,      // the master is not in a running mode, the state is unknown or stale
  kNotDisarmed,   // S3: not positively disarmed and idle (or, for a read, in a delay, test or alarm)
  kBusy,          // no attempt got through, or the master is downloading. Retry
  kDenied,        // the panel answered 08
  kBudget,        // the login budget for this hour is spent
  kInvalid,       // an argument is malformed or the map does not allow the value
  kUnknownKey,    // the map has no such key
  kNoMap,         // no baked-in map fits the panel
  kSensitive,     // a code or another secret
  kReadOnly,      // a device record field, a multi-byte value, a type that cannot be written
  kVerifyFailed,  // the panel does not hold what was written
  kZoneOccupied,  // enrol: the zone holds a device
  kTimeout,       // a wait for the panel passed its limit
  kInternal,      // anything else, a build with no download code among it
  kGateOff,       // the allow flag of the operation is off in this build
  kNotApplicable, // the zone's device has no such setting (the map's show_if rule on its class)
  kNoInput,       // the write would leave a contact with no input (reed switch and wired input both off)
  kPartitions,    // S3: the panel reports more than one partition in use. A write, enrol, remove or refresh needs one
};
const char *cfg_code_text(CfgCode code);

// MG-20, check_safe_to_configure, on the decoded state. `write` is every change, enrol,
// remove and refresh. A read may run while armed, never in alarm, a delay, a test, installer
// or downloading. The scheduler checks the same again at its admit path and at the write.
// S3 reads partition 1 only: a write-class operation on a panel that reports more than one
// partition in use is refused (kPartitions). An unknown count does not refuse.
CfgCode cfg_check_safe(const PanelState &state, bool write, ms_t now);

enum class CfgOp : uint8_t { kGet = 0, kSet, kRefresh, kEnrol, kRemove };
enum class CfgScope : uint8_t { kCore = 0, kEntities, kZone, kPanel };

// The longest key and value text a request carries, with the terminator. A key is as long
// as get_settings lists it (zone keys of the PowerMaster-30 map reach 42 characters), and a
// value may be the text of an option (labels reach 47 characters). A longer one is refused
// whole: cut short, a key can name another setting (...SIREN+10 would become ...SIREN+1).
inline constexpr size_t kCfgKeyBytes = 64;
inline constexpr size_t kCfgValueBytes = 48;

// What a caller asks for, as text: the arguments of the Home Assistant actions. Checked in
// full by start() before anything is sent.
struct CfgRequest {
  CfgOp op = CfgOp::kGet;
  char key[kCfgKeyBytes] = {};      // get, set: the map key, or "zone:<n>:<alias>" (vc_zone_params.h). refresh: the scope ("core", "entities", "zone:<n>", "panel")
  char value[kCfgValueBytes] = {};  // set: a number, or the text of an option
  int32_t number = 0;     // enrol: the zone. remove: the device number
  char kind[12] = {};     // remove: zone, keyfob, keypad, siren or pendant
  char enrol_id[12] = {}; // "104-6329" or seven digits
  char zone_type[24] = {};
  char location[24] = {};
  char chime[16] = {};
  char partitions[12] = {};  // "1,3"; empty: not given
  bool automatic = false;    // the engine's own refresh, not a person's
};

// What an operation found. Only the part of its own operation is filled in.
struct CfgOutcome {
  CfgOp op = CfgOp::kGet;
  CfgCode code = CfgCode::kInternal;
  uint16_t setting_id = 0;
  // get
  MapDecoded value{};
  char text[kMapTextBytes] = {};
  // set
  uint64_t old_value = 0;
  uint64_t new_value = 0;
  bool changed = false;
  bool verified = false;
  bool by_index = false;  // the path the change took: B0 index or a download session
  // refresh
  CfgScope scope = CfgScope::kCore;
  uint16_t settings_read = 0;
  uint64_t zones_enrolled = 0;      // bit n-1 for zone n, from the master's zone table
  uint64_t zones_pre_enrolled = 0;
  bool more = false;                // settings that need a session were left for the next refresh
  // enrol
  uint8_t zone = 0;
  char enrol_text[12] = {};         // the enrol id as "ppp-nnnn"
  bool complete = false;
  uint8_t step_failed = 0;          // bits: 1 partitions, 2 zone type, 4 location, 8 chime, 16 the enrol itself
  CfgCode step_code[5] = {};
  // remove
  MapKind kind = MapKind::kNone;
  uint8_t number = 0;
  bool removed_any = false;         // false: the slot was already empty and nothing was sent
  DeviceRecord removed{};
  bool basics_known[3] = {};        // zone type, location, chime of the removed zone
  uint16_t basics[3] = {};
  bool partitions_known = false;
  uint8_t partitions = 0;
  // fixh (F4): a frame that changes the panel (a write, an enrol, a delete) was handed to the
  // line. An operation that ends in error with this set may have changed the panel, and its
  // result says what it tried.
  bool written = false;
};

struct CfgOptions {
  PanelMap map;                          // the map of the build's panel. Not valid(): every operation is kNoMap
  const uint8_t *download_code = nullptr;  // two bytes, the build secret. Null: no write, enrol or remove
  bool allow_write = false;              // config.allow_write (G-N21)
  bool allow_enrol = false;              // config.allow_enrol (G-N22)
  bool auto_refresh = false;             // the engine's own refresh of the entities scope (T-M08)
  const char *const *entity_keys = nullptr;  // config.entities and config.zone_entities ("zone:<n>:<alias>")
  uint8_t entity_count = 0;
};

class CfgEngine final : public CoroOwner, private LineUser {
 public:
  struct Stats {
    uint32_t operations = 0;
    uint32_t sessions = 0;     // grants of session mode used for a login
    uint32_t b0_requests = 0;
    uint32_t b0_writes = 0;
    uint32_t retries = 0;
    uint32_t auto_refreshes = 0;
    uint32_t auto_session_passes = 0;
    uint32_t refused_early = 0;  // operations that ended before any frame left
    CfgCode last_code = CfgCode::kOk;
  };

  CfgEngine(Executor &exec, OpTable &ops, LineScheduler &line, const PanelState &state, const CfgOptions &options);
  ~CfgEngine();
  CfgEngine(const CfgEngine &) = delete;
  CfgEngine &operator=(const CfgEngine &) = delete;

  // Become the scheduler's `config` owner.
  void attach();
  // Integration: the Core builds the engine before the build's options are known (the map,
  // the download code, the flags); the adapter gives them here, before the first start.
  void configure(const CfgOptions &options) { options_ = options; }
  const CfgOptions &options() const { return options_; }
  // The decoded state the engine checks S3 and the zones' device classes against.
  const PanelState &state() const { return state_; }

  // Start one operation. Its first step runs from a timer, never inside this call. kBusy
  // while one is in hand (one at a time, EN-01), kRefused in an observer build (G-K01b),
  // kQueueFull with no free slot, kNoMemory with no frame. `done` runs once, between steps.
  Started start(const CfgRequest &request, Completion done);
  void cancel(Ticket ticket) { ops_.cancel(ticket); }
  bool running() const { return running_; }
  // The operation in hand is the engine's own refresh, not a person's.
  bool automatic() const { return running_ && req_.automatic; }
  Ticket ticket() const { return ticket_; }
  // The outcome of the operation that ended last. Valid from its completion to the next start.
  const CfgOutcome &outcome() const { return out_; }
  // 0 to 100.
  uint8_t progress() const;

  // The automatic refresh (T-M08, T-M09): call from the loop. It starts the engine's own
  // refresh when it is due and nothing else runs. Returns true when it started one.
  bool poll(ms_t now);

  // Values read back from the panel so far (never a secret). For get_settings and the
  // config entities. Never talks to the panel.
  bool known_value(uint16_t setting_id, uint64_t *value) const;
  const PanelMap &map() const { return options_.map; }
  const Stats &stats() const { return stats_; }

 private:
  class SessionScope;

  enum class Note : uint8_t { kNone, kFrame, kAck, kDenied, kDone, kGranted, kGrantFailed, kReleased };
  enum class Want : uint8_t { kNone, kIndex, kTable, kLogin, kMemRead, kSessionAck, kDeviceAck };
  static constexpr uint8_t kStepEnrol = 0;
  static constexpr uint8_t kStepDelete = 1;
  static constexpr uint8_t kStepPartitions = 2;

  enum class Phase : uint8_t { kB0, kGrant, kLogin, kDelay, kReply };
  enum class Step : uint8_t { kWait, kDone, kFailed, kFinal };

  // ---- coroutines (each names the Python lines it ports in the .cpp)
  Root run(OpTable::Slot *slot);
  Task<Unit> op_get();
  Task<Unit> op_refresh();
  Task<Unit> op_enrol();
  Task<Unit> op_remove();
  Task<Unit> identify();
  Task<Unit> read_ids(bool allow_session, uint16_t merge_gap, uint8_t session_cap);
  Task<Unit> write_setting(uint16_t id);
  Task<Unit> device_command(uint8_t which);
  Task<Unit> retrying(bool session, uint8_t attempts);
  Task<Unit> attempt();

  // ---- one attempt, between its awaits
  Step attempt_begin();
  Step attempt_step(Note note);
  bool submit_session_frame(ByteView frame, bool login);

  // ---- the line
  void on_line(const LineNote &note) override;
  static bool match_b0(const void *ctx, ByteView frame);
  bool session_wanted(ByteView frame) const;
  bool wanted_reply(ByteView frame) const;
  void post_note(Note note, Status status);
  uint32_t mail_wait(ms_t deadline);
  static void deliver(void *self);
  static void finished(void *self, Ticket ticket, Status status);
  Status line_ready(ms_t until);

  // ---- requests and replies, plain functions between the awaits
  void prep_mem_read(uint16_t addr, uint16_t count);
  void prep_index_read(uint16_t index);
  void prep_table_read(uint16_t table, uint16_t first, uint16_t last);
  bool prep_device(uint8_t which);
  bool prep_effect(uint8_t which);
  bool judge_effect(uint8_t which);
  bool take_mem();
  bool encode_change(uint16_t id);
  void collect_device_ids();
  bool access_of(uint16_t id, MapAccess *out) const;
  void read_begin();
  bool next_b0_group();
  void store_group();
  bool plan_raw(uint16_t merge_gap, uint8_t cap);
  void store_raw(uint8_t r);
  bool identity_matches() const;
  bool take_b0_value();
  void prep_value_read();
  bool prep_value_write();
  bool read_back_matches();
  bool record_empty() const;
  bool step_failed();
  void describe_removed();
  void removed_basics(bool partitions_read);
  void collect_core_ids(uint8_t base);
  bool all_read() const;
  void collect_scope_ids();
  bool keep_for_sessions();
  bool auto_budget_free() const;
  void count_pass(bool ok);
  // fixh: the person's share (F3), the settle after our own session (F4), and S3 again
  // inside a session (F11).
  bool user_share_spent(ms_t now) const;
  bool session_unsafe(bool write) const;

  // ---- small things
  CfgCode check(const CfgRequest &request);
  void remember(uint16_t id, uint64_t value);
  void forget(uint16_t id);
  bool given_up(uint16_t id) const;
  void count_failure(uint16_t id);
  void clear_failure(uint16_t id);
  bool store_bytes(uint16_t id, ByteView raw);
  bool record_addr(MapKind kind, unsigned number, uint16_t *addr) const;
  void zones_from_state();
  bool frame_to_tx(Result<size_t> built);

  Executor &exec_;
  OpTable &ops_;
  LineScheduler &line_;
  const PanelState &state_;
  CfgOptions options_;
  Stats stats_;

  // The operation in hand.
  CfgRequest req_{};
  CfgOutcome out_{};
  bool running_ = false;
  Ticket ticket_ = 0;
  Completion done_{};
  uint16_t total_ = 0;      // progress: reads planned
  uint16_t finished_ = 0;   // progress: reads done
  char enrol_prefix_[4] = {};
  char enrol_id4_[5] = {};
  uint16_t record_at_ = 0;  // address of the device record of the operation
  bool record_zone_ = false;  // that record is a zone's (record_empty)
  uint8_t devtype_ = 0;
  uint8_t partition_table_ = 0;
  uint8_t mask_ = 0;
  uint16_t basics_[3] = {};      // setting ids of zone type, location, chime for the zone
  bool basics_given_[3] = {};
  bool identified_ = false;

  // One exchange: the frame to write, what answers it, and what came back. They live here
  // and not in a coroutine frame (coroutine rule 6). The matcher reads `want_` through the
  // engine, which outlives every grace entry of the scheduler.
  uint8_t tx_[kLineFrameMax] = {};
  uint8_t tx_len_ = 0;
  bool tx_write_ = false;     // a B0 write: the panel's ACK is the answer
  Want want_ = Want::kNone;      // what the attempt in hand takes as its answer
  Want cmd_want_ = Want::kNone;  // what answers the command in tx_ (set with tx_)
  bool write_class_ = false;     // S3 for a change: positively disarmed (G-K01g)
  const char *step_text_ = "";   // the value of an enrol step, in req_
  uint16_t want_index_ = 0;   // index, or table
  uint16_t want_first_ = 0;   // table: first element. memory: address
  uint16_t want_count_ = 0;   // table: elements. memory: bytes
  uint16_t b0_ticket_ = 0;
  uint16_t ask_ticket_ = 0;
  uint16_t frame_ticket_ = 0;  // the login or command of the session in hand
  bool in_session_ = false;
  bool login_out_ = false;     // the login of the session in hand was written
  bool sent_ = false;          // the last session attempt wrote its command
  bool step_sent_ = false;     // fixh (F4): the command of the device step in hand went out at least once
  bool step_written_before_ = false;  // fixh (F4): out_.written before the device step in hand
  bool op_had_session_ = false;       // fixh (F3): the operation in hand has had a session
  bool logged_in_ = false;     // fixh (F4): the session in hand got a 3C that lets commands through
  bool panel_busy_ = false;    // fixh (F4): the last attempt failed on the panel's busy or not-ready answer
  bool settle_known_ = false;  // fixh (F4): when our last session that logged in ended
  ms_t settle_from_ = 0;
  bool session_acked_ = false; // and the panel answered it with the session ACK
  bool rx_held_ = false;         // rx_ holds an answer the attempt has not finished with
  uint8_t rx_[kPanelMaxFrame] = {};
  uint8_t rx_len_ = 0;
  uint8_t data_[kMaxBlock] = {};  // bytes read from memory, or a value to check against
  uint8_t value_[kMapMaxBytes] = {};
  uint8_t value_len_ = 0;

  // The mailbox between the scheduler and the coroutine. The scheduler's notes are kept
  // here and handed on from a timer, so a coroutine never runs inside a scheduler call.
  struct Mail {
    Note note;
    Status status;
  };
  static constexpr size_t kMailCap = 8;
  Mail mail_[kMailCap] = {};
  size_t mail_head_ = 0, mail_count_ = 0;
  Event<uint8_t> mail_event_;
  Timer mail_timer_;
  Status note_status_ = Status::kOk;  // the status of the note last handed over
  CfgCode final_ = CfgCode::kOk;  // why an attempt or a step ended the operation

  // Settings a read works on.
  uint16_t ids_[kConfigBatch] = {};
  uint8_t id_count_ = 0;
  bool id_done_[kConfigBatch] = {};
  uint16_t cursor_ = 0;           // refresh of the panel scope: where the next batch starts
  CfgSpan spans_[kConfigBatch] = {};
  CfgSpan reads_[kConfigBatch] = {};
  uint8_t read_count_ = 0;
  uint8_t read_at_ = 0;           // the raw read in hand
  bool more_ = false;             // the last read_ids left raw reads out (its cap)
  bool id_tried_[kConfigBatch] = {};
  bool group_table_ = false;      // the B0 group in hand: a table range, or one index
  uint16_t group_index_ = 0;
  uint16_t group_first_ = 0;
  MapAccess where_{};             // the setting being changed
  uint8_t step_ = 0;              // enrol: the step in hand. refresh: the core table in hand
  // retrying() and attempt(): the state an await must not keep in the frame.
  bool attempt_session_ = false;
  uint8_t tries_left_ = 0;
  ms_t settle_until_ = 0;
  ms_t retry_until_ = 0;
  Phase phase_ = Phase::kB0;
  ms_t until_ = 0;

  // Known values: id 0xFFFF is free.
  struct Known {
    uint16_t id;
    uint16_t value;
  };
  Known known_[kConfigKnownCap];
  size_t known_next_ = 0;

  // The automatic refresh (MG-46, MG-59).
  bool safe_known_ = false;
  ms_t safe_since_ = 0;
  bool auto_done_ = false;
  bool auto_deferred_ = false;  // fixh (F0): given up for a person's job, runs again at auto_next_
  uint8_t auto_failures_ = 0;
  ms_t auto_next_ = 0;
  bool auto_session_known_ = false;
  ms_t auto_session_at_ = 0;
  struct GiveUp {
    uint16_t id;
    uint8_t failures;
    bool given_up;
  };
  GiveUp give_up_[kConfigGiveUpCap] = {};
  size_t give_up_next_ = 0;
  bool core_known_ = false;
  ms_t core_at_ = 0;
  // fixh (F3): when the last logins of people's jobs were granted, a ring.
  ms_t user_logins_[kConfigUserLoginsPerHour] = {};
  uint8_t user_login_count_ = 0;
  uint8_t user_login_next_ = 0;
};

}  // namespace vcore
