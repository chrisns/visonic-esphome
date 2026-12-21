#pragma once
// The trace walker: replays a recorded scenario (tests/scenarios/*.jsonl, format in
// docs/design/trace-format.md) against a component under test and judges what the
// component does by the levels of docs/design/parity.md.
//
//   inputs   panel-to-master frames (`ch: panel`, `dir: rx`) are pushed into the component
//            at their times, script lines start and stop it, host commands are passed to it
//            with their origin;
//   level 1  the frames the component transmits: content and order, and the rate of its
//            UART for each frame and at each change of rate. `cmp_hex` is used where a
//            line has it;
//   level 2  the decoded state, sampled after every input and every 250 ms between them,
//            the host events in order, and the result of each host command;
//   level 3  when each frame leaves, inside the window of its rule.
//
// What the judge may be loosened by is data, and none of it is in this file or in a test:
//
//   tests/scenarios/parity/rules.jsonl      the window of each timing rule, which keys of
//                                           the state must be shown, which events count,
//                                           and the tolerances. Hand written, with the
//                                           derivation of every figure.
//   `oracle_only` on a trace line           a behaviour that is not ported: not fed, not expected.
//   `nc` on a trace line                    "not copied": the oracle broke a rule of the mock
//                                           panel with this frame. Not fed, not expected, and
//                                           a component that sends it has FAILED.
//   `note`, `k: region` lines               a stretch where the oracle is no reference for a
//                                           correct master, with what replaces the comparison.
//   tests/scenarios/parity/not_copied.jsonl the last two, counted per trace, so that a
//                                           change shows in a committed file.
//
// A replay is a chain. A recorded reply cannot move, but the master under test may send a
// frame a little earlier or later than the oracle did, inside the frame's window. So every
// time a frame of the trace is matched, the rest of the trace is re-based on the moment the
// component sent it: the reply to a frame arrives as long after the frame as it did for the
// oracle. A window is therefore always measured from the frame before.
//
// The first divergence is reported with its kind, the frame's place in the sequence, both
// times and both byte strings, and the walk stops there.
//
// Time is virtual microseconds. Native builds only: it reads files.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_ports.h"
#include "vt_jsonl.h"

#if !defined(VT_BAREMETAL)

namespace vt {

using us_t = int64_t;

inline constexpr size_t kTraceMaxFrame = 300;      // the longest frame on the panel line is 266 bytes
inline constexpr size_t kTraceFrames = 1024;       // frames in one direction of one trace
inline constexpr size_t kTraceBytes = 96 * 1024;   // their bytes
inline constexpr size_t kTraceRates = 64;          // changes of the UART rate in one trace
inline constexpr size_t kTraceNumbers = 2048;      // frame numbers of one trace, both directions
inline constexpr const char *kTraceRulesPath = "tests/scenarios/parity/rules.jsonl";

// One thing a master did on the line: a frame, or a change of its UART rate.
struct TraceItem {
  us_t at = 0;
  uint32_t offset = 0;  // where its bytes are in the arena
  uint16_t len = 0;
  uint32_t baud = 0;    // a frame: the rate it was sent at. A rate change: the new rate
  int line = 0;         // expected items: the line of the trace file
  int n = 0;            // expected frames: the trace's own frame number
};

// A sequence of frames and a sequence of rate changes, with the bytes of the frames.
class TraceLog {
 public:
  void clear();
  bool add_frame(us_t at, vcore::ByteView bytes, uint32_t baud, int line, int n);
  bool add_rate(us_t at, uint32_t baud, int line);
  size_t frames() const { return frame_count_; }
  size_t rates() const { return rate_count_; }
  const TraceItem &frame(size_t index) const { return frames_[index]; }
  const TraceItem &rate(size_t index) const { return rates_[index]; }
  TraceItem &rate_at(size_t index) { return rates_[index]; }
  vcore::ByteView bytes(const TraceItem &item) const { return vcore::ByteView(arena_ + item.offset, item.len); }
  bool overflowed() const { return overflowed_; }

 private:
  TraceItem frames_[kTraceFrames];
  TraceItem rates_[kTraceRates];
  size_t frame_count_ = 0;
  size_t rate_count_ = 0;
  size_t used_ = 0;
  bool overflowed_ = false;
  uint8_t arena_[kTraceBytes];
};

// The panel's serial line as the component under test sees it: a vcore::SerialPort that
// records every frame written to it and every change of rate with the walker's time.
class TraceSerial final : public vcore::SerialPort {
 public:
  vcore::Status set_baud(uint32_t baud) override;
#if !VCORE_OBSERVER
  vcore::Status transmit(vcore::ByteView bytes) override;
#endif

  void reset();
  us_t now = 0;  // set by the walker before every call into the component
  uint32_t baud() const { return baud_; }
  const TraceLog &log() const { return log_; }

 private:
  uint32_t baud_ = 0;  // 0: the component has not opened the line yet
  TraceLog log_;
};

// Who asked for a command (safety invariant S7). In an oracle trace every command comes
// across the host boundary, which is Home Assistant's place.
enum class CommandOrigin : uint8_t { kHomeAssistant, kCloud, kInternal };
const char *origin_name(CommandOrigin origin);

// What a command answers when the gate of its origin is off (docs/design/INDEX.md section 10).
inline constexpr const char *kGateOff = "gate_off";

// The component under test, as the walker drives it. A stand-in implements this directly.
// The C++ master is driven through a Core (CoreSubject in the tests shows the glue).
class TraceSubject {
 public:
  // "host: start the master, saved baud N": bring the master up, with N as its stored rate.
  virtual void start(us_t now, uint32_t saved_baud, bool download_code_given) = 0;
  // "host: stop the master".
  virtual void stop(us_t now) = 0;
  // A call across the host boundary (arm_away, disarm, bypass, image ...), with who asked
  // and whether that origin's gate for this command is on. Returns what the call answered at
  // once, in the words of the trace (`SUCCESS`, `FAIL_DOWNLOAD_IN_PROGRESS` ...), or
  // kGateOff when `allowed` is false. A null answer is a divergence: every command answers.
  virtual const char *command(us_t now, const char *cmd, const char *args, CommandOrigin origin, bool allowed) {
    (void) now;
    (void) cmd;
    (void) args;
    (void) origin;
    (void) allowed;
    return nullptr;
  }
  // Bytes from the panel: one frame, whole, at the time of its last byte.
  virtual void on_frame(us_t now, vcore::ByteView bytes) = 0;
  // Observer mode only: a frame that the master on the tapped line wrote.
  virtual void on_master_frame(us_t now, vcore::ByteView bytes) {
    (void) now;
    (void) bytes;
  }
  // One loop pass with no input: timers.
  virtual void tick(us_t now) = 0;
  // When the subject next needs a tick. False when nothing is pending.
  virtual bool next_wake(us_t *out) = 0;
  // Level 2: one value of the decoded state, as the trace would write it. `kind` is
  // "master" or "zone" (then `zone` is its number). False when the subject does not show
  // that value. For a key that tests/scenarios/parity/rules.jsonl marks `must`, that is a
  // divergence.
  virtual bool state(const char *kind, int zone, const char *key, char *out, size_t cap) {
    (void) kind;
    (void) zone;
    (void) key;
    (void) out;
    (void) cap;
    return false;
  }
  // Level 2: the next host event the subject has raised and not yet handed over, in the
  // canonical form: the keys of the trace line in alphabetical order, each as `key=value`,
  // with one space between, without the keys that rules.jsonl says are not compared. For
  // example `cond=PANEL_UPDATE d_event=97 d_name=0 ev=panel_change`. False when none is waiting.
  virtual bool next_event(char *out, size_t cap) {
    (void) out;
    (void) cap;
    return false;
  }

 protected:
  ~TraceSubject() = default;
};

// How a run differed from its trace.
enum class Divergence : uint8_t {
  kNone,
  kMissing,    // a frame of the trace was never sent
  kExtra,      // a frame was sent that the trace does not have
  kContent,    // a frame was sent in the right place with other bytes
  kEarly,      // the right frame, before its window
  kLate,       // the right frame, after its window
  kFrameRate,  // the right frame, with the UART at another rate than the trace's
  kRate,       // the UART rate was changed differently: another rate, another moment, once more or once less
  kState,      // the decoded state is not the trace's, or a value that must be shown is not shown
  kEvent,      // a host event is missing, is one too many, or is another event
  kResult,     // a host command answered something else, or nothing
  kForbidden,  // a frame that a rule forbids: one the trace marks as not copied, or one a region forbids
  kCausal,     // an acknowledgement before the frame it answers, or with no frame to answer
  kRequired,   // something the rules require was not done
  kGate,       // a command played with its gate off was let through
  kObserver,   // an observer wrote to the line
  kTrace,      // the trace or the rules could not be used
};
const char *divergence_name(Divergence kind);

// R-01: whether acknowledgements keep pyvisonic's spacing (the default of the firmware)
// or leave at once. It picks the column of the window table, and with kPrompt the
// acknowledgements and the other frames are compared as two sequences (parity.md D3).
enum class AckPolicy : uint8_t { kSpaced, kPrompt };

struct TraceOptions {
  // Phase 3a: the component decodes both directions of a tapped line and writes nothing.
  // The frames the oracle sent are fed to it too. One byte written is a divergence.
  bool observer = false;
  // Frames only: the state, the events and the command results are not judged. A report
  // made this way says so (`parity` is false): it is never a parity pass.
  bool frames_only = false;
  AckPolicy ack_policy = AckPolicy::kSpaced;
  // Play the host command with this number (from 1, counting the gated commands of the
  // trace) with its gate off. The component must answer kGateOff and send no frame of that
  // command. The walk ends there. 0: every gate is on, as it was for the oracle.
  int gate_off_command = 0;
  // How long the walker keeps running after the last line, so that a frame sent late is
  // seen as late and not as missing.
  us_t tail = 2000000;
  const char *rules_path = kTraceRulesPath;
};

struct TraceReport {
  Divergence kind = Divergence::kNone;
  int index = 0;        // which frame (or rate change) of its sequence, from 1. 0 when not about one
  int trace_n = 0;      // the trace's own number of the expected frame, 0 when there is none
  int line = 0;         // the line of the trace file it is about
  us_t expected_at = 0;
  us_t got_at = 0;
  int byte_offset = -1;  // kContent: the first byte that differs
  char rule[24] = "";    // the timing rule, the rule of the mock panel or the region it is about
  char expected[2 * kTraceMaxFrame + 1] = "";
  char got[2 * kTraceMaxFrame + 1] = "";
  char text[1100] = "";  // the whole finding as one readable line

  // What was walked.
  char id[16] = "";
  int lines = 0;
  int frames_fed = 0;        // panel frames pushed into the subject
  int frames_expected = 0;   // frames the trace expects of a correct master
  int frames_matched = 0;    // of those, how many the subject sent, in place and in time
  int frames_sent = 0;       // frames the subject sent
  int oracle_only = 0;       // lines left out because the firmware has no such behaviour
  int not_copied = 0;        // lines left out because the oracle broke a rule there (`nc`)
  int not_heard = 0;         // panel frames not fed because the master's port was closed
  int regions = 0;           // stretches with no oracle
  int region_frames = 0;     // frames of the oracle inside them: not compared
  int acks_added = 0;        // acknowledgements the subject sent that the oracle had left out, and that it owed
  int rates_expected = 0;
  int samples = 0;           // times the state was looked at
  int states_compared = 0;   // values compared
  int states_not_exposed = 0;  // values the subject does not show and need not
  int commands = 0;
  int events_expected = 0;   // host events of the trace that count
  int events_matched = 0;
  int events_ignored = 0;    // host events of kinds that rules.jsonl says are not compared
  int starts = 0;
  us_t length = 0;           // the time of the last line
  us_t shift = 0;            // how far the subject's own timing had moved the trace by the end
  bool gate_checked = false;  // the walk ended at a command played with its gate off
  // True when everything that parity.md makes mandatory was judged. False for a walk with
  // frames_only, and for one that ended early at a gate check.
  bool parity = false;

  bool ok() const { return kind == Divergence::kNone; }
};

// One row of the window table.
struct TraceWindowRule {
  char rule[12] = "";
  us_t early = 0;
  us_t late = 0;
  bool prompt = false;       // the row has a second pair for the prompt policy
  us_t prompt_early = 0;     // -1: no limit but causality
  us_t prompt_late = 0;
  char anchor[12] = "";      // counted from the subject's own last frame under this rule
  us_t after = 0;
};

// Walk the trace at `path` against `subject`, whose serial port is `serial`. Returns
// report->ok(). The walker is large (it holds a trace's frames): keep it in static storage.
class TraceWalker {
 public:
  bool walk(const char *path, TraceSubject &subject, TraceSerial &serial, const TraceOptions &options, TraceReport *report);
  // What the trace expects, as read in the last walk. For tests that pick a frame to break.
  const TraceLog &expected() const { return expected_; }
  // The window table as loaded in the last walk. Null when there is no such rule.
  const TraceWindowRule *window(const char *rule) const;
  // A limit of rules.jsonl by its name, or -1.
  us_t limit(const char *name) const;
  // The window rule of an expected frame of the last walk, by its place from 0.
  const TraceWindowRule &expected_rule(size_t index) const { return windows_[expected_rule_[index]]; }

 private:
  static constexpr size_t kSlots = 65;       // the master and zones 1 to 64
  static constexpr size_t kLineText = 1400;
  static constexpr size_t kSuspects = 24;
  static constexpr size_t kEvents = 24;
  static constexpr size_t kEventText = 420;
  static constexpr size_t kWindows = 24;
  static constexpr size_t kStateKeys = 40;
  static constexpr size_t kEventKinds = 16;
  static constexpr size_t kLimits = 12;
  static constexpr size_t kOwing = 256;
  static constexpr size_t kNotCopied = 16;
  static constexpr size_t kCredits = 16;

  struct Slot {
    bool used = false;
    size_t len = 0;
    size_t prev_len = 0;
    int line = 0;
    us_t late_until = 0;  // until then the value before the change is still accepted
    char text[kLineText];
    char prev[kLineText];
  };
  struct Suspect {
    bool used = false;
    int slot = 0;
    int line = 0;
    us_t at = 0;
    char key[24];
    char want[64];
    char got[64];
  };
  struct Event {
    us_t at = 0;
    us_t until = 0;
    int line = 0;
    char text[kEventText];
  };
  struct StateKey {
    char kind[8];
    char key[20];
    bool must;
    bool observer;
  };
  struct EventKind {
    char ev[20];
    bool compare;
  };
  struct Tolerance {
    char by[8];
    us_t early;
    us_t late;
  };
  struct Limit {
    char name[24];
    us_t value;
  };
  struct NotCopied {
    size_t len = 0;
    char rule[28];
    uint8_t bytes[kTraceMaxFrame];
  };
  struct Credit {
    bool used = false;
    bool required = false;
    us_t until = 0;
    int line = 0;
  };

  bool load_rules(const char *path);
  bool first_pass(const char *path);
  const StateKey *state_key(const char *kind, const char *key) const;
  const Tolerance *tolerance(const char *by) const;
  bool event_counts(const char *ev) const;
  bool event_key_counts(const char *key) const;

  void diverge(Divergence kind, int index, int trace_n, int line, us_t expected_at, us_t got_at);
  bool failed() const;
  void after_subject();
  bool step(us_t limit);
  void advance(us_t to);
  void leave_instant();
  void check_deadlines();
  void sample();
  void sample_slot(int slot_index);
  void apply_state(const JsonLine &line, int file_line);
  void expect_event(const JsonLine &line, int file_line);
  void match_events();
  void expect_frame(const JsonLine &line, int file_line);
  void feed_frame(const JsonLine &line, int file_line, bool from_panel);
  void play_command(const JsonLine &line, int file_line);
  void begin_region(const JsonLine &line, int file_line);
  bool region_most(char *type, size_t cap, int *most) const;
  void end_region(us_t at, int file_line);
  int candidate(bool is_ack, size_t from) const;
  bool is_not_copied(vcore::ByteView bytes, char *rule, size_t cap) const;
  bool take_credit(bool required_only, us_t at);
  void compare_rates();
  void finish();
  void describe();

  TraceSubject *subject_ = nullptr;
  TraceSerial *serial_ = nullptr;
  const TraceOptions *options_ = nullptr;
  TraceReport *report_ = nullptr;

  us_t now_ = 0;
  us_t shift_ = 0;        // what is added to a time of the trace to get the subject's time
  us_t floor_ = 0;        // the latest moment anything of the trace has been played at
  us_t next_sample_ = 0;
  us_t sample_every_ = 250000;
  bool instant_dirty_ = false;
  bool stop_ = false;     // the walk is over before the file is

  TraceLog expected_;
  uint8_t expected_rule_[kTraceFrames];  // index into windows_
  int expected_ack_of_[kTraceFrames];
  size_t next_expected_ = 0;
  uint8_t taken_[kTraceFrames];  // frames of the subject that are accounted for
  size_t scanned_ = 0;
  us_t fed_at_[kTraceNumbers];   // when each frame of the trace was fed, by its number. -1: not fed
  us_t anchor_at_[kWindows];     // when the subject last sent a frame under each rule. -1: not yet
  us_t owing_[kOwing];           // good frames fed that want an acknowledgement and have none yet
  size_t owing_head_ = 0;
  size_t owing_count_ = 0;
  Credit credits_[kCredits];
  NotCopied not_copied_[kNotCopied];
  size_t not_copied_next_ = 0;
  uint32_t expected_baud_ = 0;
  TraceLog rates_;  // the changes of rate the trace expects, at the times they came due in this walk

  // The region in hand.
  bool in_region_ = false;
  bool region_stop_ = false;
  bool region_saw_expected_ = false;
  int region_line_ = 0;
  char region_id_[24];
  char region_forbid_[48];
  char region_expect_[48];
  char region_require_[160];
  char region_most_[16];   // "TT=N": no more than N frames of type TT in the stretch
  int region_most_seen_ = 0;
  int gated_commands_ = 0;

  Slot slots_[kSlots];
  Suspect suspects_[kSuspects];
  Event wanted_[kEvents];  // events of the trace the subject has not raised yet
  size_t wanted_count_ = 0;
  Event raised_[kEvents];  // events the subject raised that the trace has not reached yet
  size_t raised_count_ = 0;

  TraceWindowRule windows_[kWindows];
  size_t window_count_ = 0;
  StateKey state_keys_[kStateKeys];
  size_t state_key_count_ = 0;
  EventKind event_kinds_[kEventKinds];
  size_t event_kind_count_ = 0;
  char event_keys_off_[8][16];
  size_t event_key_off_count_ = 0;
  Tolerance tolerances_[8];
  size_t tolerance_count_ = 0;
  Limit limits_[kLimits];
  size_t limit_count_ = 0;
  us_t widest_early_ = 0;  // the largest early tolerance of any row: how long a suspect may wait
};

// The hash that a zone's `img_sha` holds is the first 16 hex digits of the SHA-256 of the
// image. The firmware has mbedTLS for that. A native stand-in copies it from the trace.

}  // namespace vt

#endif  // !VT_BAREMETAL
