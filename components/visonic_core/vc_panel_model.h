#pragma once
// The panel model: what the master shows the Home Assistant surface, and the one way the
// surface (and later the cloud role) asks the master to send a command.
//
// The master arrives in Phase 3. Until then the hub runs on a stand-in: `NullPanelModel`
// below on a device build (a panel that never speaks), and the host test driver
// (components/visonic/vh_fake_panel.*) in the Phase 6b contract test. The master implements
// this interface and nothing in the surface changes.
//
// Rules for an implementation:
//   * view() and zone() are cheap reads of state the master already holds. The surface
//     reads them once per loop pass, after Core::tick.
//   * next_event() hands out what happened since the last call, oldest first, and forgets
//     it. Events that do not fit the master's own queue are counted, not kept.
//   * submit() never completes inside the call (core-contracts.md 1.6). It answers at once
//     with a ticket, or with 0 and the reason in `refused`. The result arrives later through
//     `done`, exactly once per ticket.
//   * The surface has already judged the command with judge_command (vc_command_desk.h)
//     before it calls submit(). The master still owns the line: readiness and the S5 wait
//     after a session are its business, and its own refusal is reported the same way.
//   * Nothing here carries a code. The master sends the build's user code (G-H04).
//
// Names of values: docs/design/ha-surface.md sections 2.1, 3.2 and 7.3.

#include <cstddef>
#include <cstdint>

#include "vc_ops.h"
#include "vc_records.h"
#include "vc_time.h"

namespace vcore {

// The decoded panel state word: the value of `Panel state` (ha-surface.md 2.1).
enum class PanelWord : uint8_t {
  kUnknown = 0,
  kDisarmed,
  kArmingHome,
  kArmingAway,
  kEntryDelay,
  kEntryDelayInstant,
  kArmedHome,
  kArmedAway,
  kArmedHomeBypass,
  kArmedAwayBypass,
  kArmedHomeInstant,
  kArmedAwayInstant,
  kUserTest,
  kDownloading,
  kInstaller,
  kTriggered,
};

// `Alarm type`.
enum class AlarmKind : uint8_t { kNone = 0, kIntruder, kTamper, kPanic, kFire, kEmergency, kGas, kFlood };

// `Panel mode`.
enum class PanelMode : uint8_t { kStarting = 0, kDownload, kPowerlink, kStandardPlus, kStandard, kProblem, kObserver };

// `Limited mode reason`: why the start-up download has not run (boot-recovery.md section 3).
enum class LimitedReason : uint8_t {
  kNone = 0,
  kNotDisarmed,
  kInstaller,
  kStateUnknown,
  kNoToken,
  kDenied,
  kDownloadFailed,
  kUnsupportedPanel,  // the panel's 3C names a type this firmware does not drive (a PowerMax)
};

// Which code of the build the code check doubts. Never the code itself.
enum class CodeDoubt : uint8_t { kNone = 0, kUserCode, kDownloadCode };

// Why the line takes no command now although it is up (gates G-H05 and G-H06).
enum class LineHold : uint8_t { kNone = 0, kMasterDownload, kFloodSilence, kParked };

// haent: the panel's trouble as pyvisonic's determine_trouble() names it
// (py_partition_state.py:293-303), in the order of vcore::TroubleType.
enum class TroubleKind : uint8_t { kNone = 0, kGeneral, kCommunication, kBattery, kPower, kJamming, kTelephone };
// Which inputs say trouble now (PanelView::trouble_sources), so that the `status` action can
// name the bit (docs/design/ha-entity-semantics.md section 4).
inline constexpr uint8_t kTroubleFromEvent = 0x01;         // a trouble event, until its restore
inline constexpr uint8_t kTroubleFromStatusFlag = 0x02;    // partition flags bit 0x04 (A5 or B0 24)
inline constexpr uint8_t kTroubleFromPanelBattery = 0x04;  // B0 24 control 0x02, or the panel low battery event
inline constexpr uint8_t kTroubleFromPanelComm = 0x08;     // B0 24 control 0x20

// `Cloud state` (haent, docs/design/ha-entity-semantics.md section 3). One word at a time, by
// the precedence of cloud_health() in vc_cloud_side.h: a healthy night rests on kKeepAliveOk.
enum class CloudStage : uint8_t {
  kOff = 0,          // no cloud role in this build, or it did not start
  kWaitingForPanel,  // paused because the panel is unreachable (R-15: no keep-alive either)
  kPaused,           // paused for the master (its start, its download, flood silence)
  kDryRun,           // cloud.dry_run: the role forwards nothing to the panel
  kConnecting,       // nothing has worked yet, or a dial is in progress
  kInSession,        // the TCP session on the session port is up
  kKeepAliveOk,      // the last keep-alive succeeded within kCloudHealthyMs
  kIdle,             // no keep-alive success, but a session worked within kCloudHealthyMs
  kErrorKeepAlive,   // kKeepAliveWarnAfter keep-alives in a row failed
  kErrorConnect,     // the last dial failed and nothing has worked within kCloudHealthyMs
  kErrorNoAck,       // the last session ended: our frame was not acknowledged
  kErrorNak,         // the last session ended: DC-09 NAK
  kErrorWatchdog,    // the last session ended: nothing received for the rx watchdog
  kErrorClosed,      // the last session ended: the cloud closed the TCP connection
};

// The sensor type of a zone, as far as the surface needs it (ha-surface.md 3.2 and 3.3).
enum class SensorKind : uint8_t {
  kUnknown = 0,
  kMagnet,
  kWired,
  kMotion,
  kCamera,
  kGlassBreak,
  kSound,
  kSmoke,
  kFlood,
  kGas,
  kShock,
  kShockContact,
  kTemperature,
  kRepeater,
};

// The panel as the master knows it at this moment.
struct PanelView {
  // The line (line-scheduler.md 7.4): a valid frame at the current baud and a decoded state.
  bool line_up = false;
  // A valid frame has ever arrived, and when the last one did. Feeds the quiet-panel detector.
  bool have_frame = false;
  ms_t last_frame_ms = 0;
  // In the restart wait, in flood silence or parked the quiet-panel detector is frozen:
  // `Panel link` keeps the value it had.
  bool quiet_frozen = false;
  // The master's restart wait (R8, R20): the line is shown down, but a command is still
  // written at once (ruling R-47, boot-recovery.md section 2b). The panel's A5 and B0 frames
  // are still decoded there (row R8), but the wait is not safe for config.
  bool restart_wait = false;
  // What the line will not take now, although it is up.
  LineHold hold = LineHold::kNone;

  PanelWord word = PanelWord::kUnknown;
  bool siren = false;
  // An exclusive session the firmware opened itself is open or settling (ha-surface.md 4.2 rule 3).
  bool own_session = false;
  bool ready_known = false;
  bool ready = false;
  AlarmKind alarm = AlarmKind::kNone;
  PanelMode mode = PanelMode::kStarting;
  // The boot has decided whether to log in (boot-recovery.md step B7). Before that the
  // reason reads `none`.
  bool limited_decided = false;
  // The panel clock (time_sync): agrees within 5 s, clock writes made, the last one failed.
  bool clock_ok = false;
  uint32_t clock_writes = 0;
  bool clock_write_failed = false;
  // Trigger-source diagnostics (PanelDecoder::TriggerDiag).
  uint64_t trig_bits = 0, trig_prev_bits = 0;
  uint8_t trig_len = 0;
  uint32_t trig_bitmap_frames = 0, trig_zone_events = 0, trig_last_events = 0;
  uint8_t trig_rec_zone[8] = {}, trig_rec_code[8] = {};
  uint32_t trig_rec_prev[8] = {}, trig_rec_stamp[8] = {};
  uint8_t trig_rec_n = 0;
  int64_t trig_rec_local_now = 0;
  LimitedReason limited = LimitedReason::kNone;
  bool code_mismatch = false;
  CodeDoubt code_doubt = CodeDoubt::kNone;
  bool trouble_known = false;
  bool trouble = false;
  TroubleKind trouble_kind = TroubleKind::kNone;  // haent
  uint8_t trouble_sources = 0;                    // haent: kTroubleFrom* bits

  // The start-up download has run: the zone list, the bypass setting and the code check are known.
  bool startup_download_done = false;
  // The panel's own setting that allows bypass (from the start-up download).
  bool panel_allows_bypass = false;
  // Safety rule S3: positively disarmed, idle and fresh.
  bool disarmed_idle_fresh = false;
  // The same, but the last state is older than kStateFreshMs: nothing contradicts it, and the
  // panel must be asked again before anything relies on it (G-H03, G-N05).
  bool disarmed_idle_stale = false;
  // Any exclusive mode is held by anyone (a session, the image stream, the master's download).
  bool exclusive_held = false;

  // The boot (ha-surface.md section 6): the zone list has been read in this boot; the boot
  // decided not to log in; the start ended in a fault.
  bool zone_list_read = false;
  bool boot_no_login = false;
  bool start_failed = false;
  // A store record the master reads (baud, login budget) was blank or corrupt at this boot.
  bool store_reset = false;

  // Captures (film-streaming.md).
  bool capture_active = false;
  uint8_t captures_queued = 0;
  uint8_t capture_zone = 0;  // 0: none

  // The cloud role.
  bool cloud_link = false;
  CloudStage cloud = CloudStage::kOff;
};

// One zone. `known` is false until the master has a status for it.
struct ZoneView {
  bool known = false;
  bool open = false;
  bool bypassed = false;
  bool tamper = false;
  bool battery_low = false;
  bool missing = false;
  bool inactive = false;
  bool one_way = false;
  bool trouble = false;
  SensorKind sensor = SensorKind::kUnknown;
};

// What happened. One record per event, flat, no pointers into the master.
enum class PanelEventKind : uint8_t {
  kPanelEvent = 0,  // a coalesced panel event (ha-surface.md 8.1)
  kZoneTrigger,     // one trigger report decoded while the link is up, past the baseline (3.1)
  kCaptureFile,     // a capture file became readable (8.3)
  kCaptureEnd,      // a capture ended (8.4)
  kZoneList,        // the zone list was read: zone_list() holds it now
  kCloudCommand,    // S7: an arm, disarm or capture request of the cloud reached the wire.
                    // event_code holds the Command, zone the capture's zone (0: none)
};

enum class CaptureOrigin : uint8_t { kHa = 0, kCloud, kPanel };
enum class CaptureEnd : uint8_t { kLast = 0, kIdle, kNewCapture, kCap };
enum class CaptureFileType : uint8_t { kImage = 0, kAudio };

struct PanelEvent {
  // The wide fields first, so the bytes after them pack with no hole: 40 bytes, not 48.
  WallTime time{};         // kPanelEvent: the panel's time, if the wall clock is valid
  uint32_t capture_id = 0;  // kZoneTrigger, kCaptureFile, kCaptureEnd: the capture
  uint32_t size = 0;        // kCaptureFile
  PanelEventKind kind = PanelEventKind::kPanelEvent;
  // kPanelEvent: the panel's event number, the device number, the source zone (0: none),
  // the source kind for the name ('S' system, 'Z' zone, 'U' user, 'K' keyfob, 'P' pendant,
  // 'D' other device), and the panel's time if the wall clock is valid.
  uint8_t event_code = 0;
  uint8_t name_code = 0;
  char name_kind = 'S';
  uint8_t zone = 0;
  // kZoneTrigger: zone above. kCaptureFile and kCaptureEnd: the capture.
  CaptureOrigin origin = CaptureOrigin::kPanel;
  uint8_t index = 0;   // file: 1, 2, 3 in arrival order
  uint8_t count = 0;   // file: 0 until the panel has declared it
  CaptureFileType type = CaptureFileType::kImage;
  bool last = false;
  bool resend = false;  // the same file offered a second time
  uint8_t files = 0;    // end: files that completed
  uint8_t lost = 0;     // end: files that were dropped
  CaptureEnd reason = CaptureEnd::kLast;
};

// ---------------------------------------------------------------------------- commands

// Where a command came from (S7, G-N01). Set by the entry point, never read from a frame.
// kHome: Apple Home, straight to the board. kWeb: the board's own page.
enum class Origin : uint8_t { kHaEntity = 0, kHaAction, kCloud, kHome, kWeb };

enum class Command : uint8_t {
  kArmHome = 0,
  kArmAway,
  kArmHomeInstant,
  kArmAwayInstant,
  kDisarm,
  kMute,
  kPanic,
  kSiren,
  kBypassOn,
  kBypassOff,
  kCaptureRequest,
};

struct CommandRequest {
  Origin origin = Origin::kHaAction;
  Command command = Command::kDisarm;
  uint8_t zone = 0;    // bypass and capture request
  uint8_t frames = 0;  // capture request: 1 to 10
};

// The result of a command: the codes of ha-surface.md section 7.3 that a command can end
// with. `kOk` means the panel acknowledged it, not that the state changed (7.2).
enum class Outcome : uint8_t {
  kOk = 0,
  kGateOff,
  kNotReady,
  kNotDisarmed,
  kBusy,
  kDenied,
  kInvalid,
  kQueueFull,
  kTimeout,
  kInternal,
};

struct CommandDone {
  void (*fn)(void *ctx, Ticket ticket, Outcome outcome) = nullptr;
  void *ctx = nullptr;
};

// A capture request: how far the queue is (`request_capture` answers with it).
enum class CaptureQueued : uint8_t { kSent = 0, kQueued, kIgnoredFull };

class PanelModel {
 public:
  virtual const PanelView &view() const = 0;
  // Zone `zone`, 1 to 64. Outside that range: a zone with no state.
  virtual ZoneView zone(unsigned zone) const = 0;
  // The zone list as the panel has it, once read in this boot (PanelView::zone_list_read).
  virtual const ZoneTableRecord &zone_list() const = 0;
  virtual bool next_event(PanelEvent &out) = 0;
  // Send a command. Returns a ticket, or 0 with the reason in `refused`.
  virtual Ticket submit(const CommandRequest &request, CommandDone done, Outcome *refused) = 0;
  // Ask the panel for its state now. The model limits how often it is asked, so this may be
  // called on every pass while a caller waits. False: this model cannot ask.
  virtual bool request_state(ms_t now) {
    (void) now;
    return false;
  }
  // Where a capture request went. Valid for a ticket of kCaptureRequest after kOk.
  virtual CaptureQueued capture_queued(Ticket ticket) const = 0;

  // What the start-up download read (vc_decode.h). The defaults know nothing,
  // so a model without a download (the stand-in, the fakes) keeps the YAML's values.
  // The panel's text for zone `zone`, zero-ended UTF-8. False: none known.
  virtual bool zone_label(unsigned zone, char *out, size_t cap) const {
    (void) zone;
    if (out != nullptr && cap != 0)
      out[0] = '\0';
    return false;
  }
  // The exit delay, and the entry delay zone `zone` starts, in seconds. False: not known.
  virtual bool exit_delay_s(uint16_t *out) const {
    (void) out;
    return false;
  }
  virtual bool zone_entry_delay_s(unsigned zone, uint16_t *out) const {
    (void) zone;
    (void) out;
    return false;
  }

 protected:
  ~PanelModel() = default;
};

// ---------------------------------------------------------------------------- capture files

// A file of a capture as the arena holds it (film-streaming.md sections 2, 4 and 9). The
// capture id is a 32-bit number: the endpoint and the events write it as 8 hex characters.
struct CaptureFile {
  uint32_t capture_id = 0;
  uint8_t index = 0;
  uint8_t zone = 0;
  CaptureOrigin origin = CaptureOrigin::kPanel;
  CaptureFileType type = CaptureFileType::kImage;
  uint32_t size = 0;
  const uint8_t *data = nullptr;  // valid while the file is pinned
};

// What the arena owner (the film role of Phase 4) gives the capture endpoint and the
// `capture_index` action. Called on the loop thread only.
class CaptureFiles {
 public:
  // The files the endpoint would serve now, oldest first. Returns how many were written.
  virtual size_t list(CaptureFile *out, size_t cap) const = 0;
  // Find a held file and pin its slot until `until` (at most kCaptureServePinMs from now).
  // While pinned the bytes do not change. False: no such file, or it has left the arena.
  virtual bool pin(uint32_t capture_id, uint8_t index, ms_t until, CaptureFile *out) = 0;
  // The fetch ended. `complete`: its last byte was sent, which sets the file's fetched bit.
  virtual void unpin(uint32_t capture_id, uint8_t index, bool complete) = 0;
  // The bytes of a held file, for a copy made before the caller returns to the loop. It pins
  // nothing, so a fetch in progress is not disturbed. False: no such file.
  virtual bool peek(uint32_t capture_id, uint8_t index, CaptureFile *out) const {
    (void) capture_id;
    (void) index;
    (void) out;
    return false;
  }

 protected:
  ~CaptureFiles() = default;
};

// The stand-in until the master exists: a panel that never speaks. Every command is
// refused as `not_ready`, as the real master refuses one while the line is down.
class NullPanelModel final : public PanelModel {
 public:
  const PanelView &view() const override { return view_; }
  ZoneView zone(unsigned) const override { return ZoneView{}; }
  const ZoneTableRecord &zone_list() const override { return list_; }
  bool next_event(PanelEvent &) override { return false; }
  Ticket submit(const CommandRequest &, CommandDone, Outcome *refused) override {
    if (refused != nullptr)
      *refused = Outcome::kNotReady;
    return 0;
  }
  CaptureQueued capture_queued(Ticket) const override { return CaptureQueued::kIgnoredFull; }

 private:
  PanelView view_{};
  ZoneTableRecord list_ = ZoneTableRecord::fallback(Status::kBlank);
};

}  // namespace vcore
