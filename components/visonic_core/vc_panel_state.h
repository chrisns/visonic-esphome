#pragma once
// Derived from pyvisonic 4.1.6: the partition state machine
// (py_partition_state.py:127-493), the per-zone record (py_sensor.py:25-342) and the
// alarm, trouble and tamper sets that drive them (py_partition_state.py:13-114).
//
// PanelState: everything the master knows about the panel, in fixed capacity. It is the one
// keeper of panel state (line-scheduler.md section 2, step 5). The decoder writes it; Home
// Assistant, the cloud gate and the line scheduler read it through the accessors below.
// docs/design/panel-state-interface.md is the contract for readers.
//
// Change events. Every change a reader may act on is queued as a DecodeEvent, in the order it
// happened, in a fixed ring (kPanelEventCap). The names and the order are pyvisonic's
// callbacks, so that the parity walker can compare them one for one. A reader drains the
// ring with next_event(); when it is not drained the oldest event is dropped and counted.

#include <cstddef>
#include <cstdint>

#include "vc_time.h"

namespace vcore {

inline constexpr size_t kPanelZones = 64;      // PowerMaster-30: 64 zones (py_panel_type_data.py:90-91)
inline constexpr size_t kPanelEventCap = 160;  // one start-up creates 2 events per zone, and a few more
// The bell time until the panel's own is read from its memory (py_partition_state.py:166).
inline constexpr ms_t kDefaultBellTimeMs = 20u * 60u * 1000u;

// The master's mode, in pyvisonic's words (py_enum.py:604-615). In observer builds it is the
// mode the tapped master is believed to be in.
enum class MasterMode : uint8_t { kPaused, kStarting, kDownload, kStandard, kStandardPlus, kPowerlink, kStopped };
const char *master_mode_name(MasterMode mode);
bool master_mode_running(MasterMode mode);  // Standard, Standard Plus or PowerLink

// The raw partition state (py_enum.py:667-684).
enum class PartitionStatus : uint8_t {
  kUnknown,
  kDisarmed,
  kArmingHome,
  kArmingAway,
  kEntryDelay,
  kEntryDelayInstant,
  kArmedHome,
  kArmedAway,
  kArmedHomeInstant,
  kArmedAwayInstant,
  kUserTest,
  kDownloading,
  kInstaller,
};
const char *partition_status_name(PartitionStatus status);  // DISARMED, ARMING_AWAY, ...

// What Home Assistant shows (D2 section 3.6).
enum class HaState : uint8_t { kUnknown, kDisarmed, kArming, kPending, kArmedHome, kArmedAway, kTriggered, kUnavailable };
const char *ha_state_name(HaState state);  // disarmed, arming, ...

enum class AlarmType : uint8_t { kNone, kPanic, kFire, kEmergency, kGas, kFlood };
const char *alarm_type_name(AlarmType type);  // NONE, PANIC, FIRE ...

enum class TroubleType : uint8_t { kNone, kGeneral, kCommunication, kBattery, kPower, kJamming, kTelephone };
const char *trouble_type_name(TroubleType type);  // none, general, communication ...

// Tri-state values: a zone's open state is not known until it is first reported.
enum class Tri : uint8_t { kNone, kFalse, kTrue };

// What a zone event or condition says, in pyvisonic's names (py_enum.py, AlSensorCondition).
enum class ZoneCond : uint8_t { kState, kBypass, kArmed, kTrigger, kCamera, kEnrolled, kTamper, kRestore, kBattery };
const char *zone_cond_name(ZoneCond cond);

// The state of a capture, as an IMAGE_UPDATE event names it (py_const.py:147-151).
enum class ImageState : uint8_t { kSuccess, kFailed, kDegraded, kDelayed, kAborted };
const char *image_state_name(ImageState state);

// A link problem the master reports (py_enum.py, AlTerminationType).
enum class LinkProblem : uint8_t { kCrcError, kNoPowerlinkForPeriod, kNoDataFromPanel, kSamePacket };
const char *link_problem_name(LinkProblem problem);

enum class DecodeEventKind : uint8_t {
  kPanelUpdate,      // a panel event: `name` is the device, `code` the event code
  kStartupSuccess,
  kDownloadSuccess,
  kDownloadTimeout,
  kImageUpdate,      // `zone`, `image`, `finished`
  kWatchdogTimeout,
  kPinRejected,
  kZoneCreated,      // `zone`
  kZoneRemoved,      // `zone`
  kZoneChange,       // `zone`, `cond`
  kProblem,          // `problem`
  kBaudSaved,        // `baud`
};

struct DecodeEvent {
  DecodeEventKind kind = DecodeEventKind::kPanelUpdate;
  uint8_t zone = 0;  // 1 to 64, 0 for none
  ZoneCond cond = ZoneCond::kState;
  ImageState image = ImageState::kSuccess;
  bool finished = false;
  bool zone_known = true;  // an IMAGE_UPDATE that names no zone has this false
  LinkProblem problem = LinkProblem::kCrcError;
  int16_t name = 0;  // panel event: device number
  int16_t code = 0;  // panel event: event code
  uint32_t baud = 0;
  ms_t at = 0;
};

// One zone. `present` is pyvisonic's "a sensor object exists".
struct ZoneState {
  // The 8-byte field first: the bytes after it then pack with no hole, 40 bytes a zone, not 48.
  ms_t last_trigger = 0;
  bool present = false;
  bool enrolled = false;
  Tri open = Tri::kNone;
  bool bypass = false;
  bool tamper = false;
  bool zone_tamper = false;  // A5 01: kept, not shown (py_sensor.py:280-291)
  bool zone_trip = false;    // A5 01: kept, not shown
  bool low_battery = false;
  uint8_t triggered = 0;     // a counter 0 to 99 (py_sensor.py:210)
  bool trigger_seen = false;
  uint8_t zone_type = 0;     // raw, 0 to 16 (py_panel_settings.py:234-252)
  uint8_t device_type = 0;   // the model byte
  uint8_t name_ref = 0;
  Tri missing = Tri::kNone, inactive = Tri::kNone, one_way = Tri::kNone;
  // The last picture or clip of this zone. The bytes stay in the capture arena; the zone
  // keeps what identifies them.
  bool has_image = false;
  bool image_audio = false;
  uint16_t image_len = 0;
  uint8_t image_sha[8] = {};  // the first 8 bytes of the SHA-256 of the file
  uint8_t image_slot = 0xFF;  // the arena slot still holding it, 0xFF when it has left
};

// The three intruder flags and their timers live with the partition (py_partition_state.py:156-192).
struct PartitionState {
  PartitionStatus status = PartitionStatus::kUnknown;
  int16_t source = -1;  // the raw status 0x00 to 0x15 last decoded, -1 for none
  bool ready = false;
  bool memory = false;
  bool general_trouble = false;
  bool bypass = false;
  bool tamper = false;
  bool battery_trouble = false;
  bool communication_trouble = false;
  bool siren = false;
  uint8_t siren_zone = 0;
  AlarmType alarm = AlarmType::kNone;
  bool intruder = false;
  bool intruder_confirmed = false;
  bool was_entry_delay = false;
  // MO-08 (parity.md D21): an intruder alarm event that came while the status read entry
  // delay, and the zone it named. -1: none. The status that leaves the entry delay for armed
  // tests the siren again with it; pyvisonic never does.
  int8_t entry_alarm_zone = -1;
  // fixm (review 2 F6): the alarm flag (0x80) of the last A5 status. Only A5 carries it (in
  // a B0 24 that bit marks the partition valid), so a B0 read leaves it as it was. S3 needs
  // it clear, as the boot's own read does.
  bool alarm_flag = false;
  TroubleType trouble = TroubleType::kNone;
  // Timers, as deadlines. 0: not running.
  ms_t alarm_timer_at = 0;
  ms_t intruder_timer_at = 0;
};

class PanelState {
 public:
  // ---- read accessors (docs/design/panel-state-interface.md)
  bool up() const { return up_; }
  MasterMode mode() const { return mode_; }
  const PartitionState &partition() const { return part_; }
  PartitionStatus status() const { return part_.status; }
  // What Home Assistant shows. While the panel reads downloading it keeps what it showed
  // before (HA/coordinator_base.py:573-582, D2 H16).
  HaState ha_state() const { return ha_; }
  TroubleType trouble() const;  // by pyvisonic's precedence (py_partition_state.py:293-303)
  // The zone with this number, 1 to 64. Null when there is no such zone.
  const ZoneState *zone(size_t number) const;
  size_t zone_count() const;
  ms_t bell_time_ms() const { return bell_time_; }
  // When a panel state was last decoded, and whether one ever was since the line came up.
  bool state_known() const { return state_known_; }
  ms_t state_at() const { return state_at_; }
  // The last valid frame from the panel, whatever it carried (the quiet-panel detector).
  bool frame_known() const { return frame_known_; }
  ms_t frame_at() const { return frame_at_; }
  void note_frame(ms_t now) {
    frame_known_ = true;
    frame_at_ = now;
  }
  // Bumped on every change. A reader that polls compares it with the last value it saw.
  uint32_t revision() const { return revision_; }

  // ---- Phase 3b: the state S3 decides on (safety-gates.md G-N04, boot-recovery.md B4).
  // The boot reads the panel state before any login, from frames that pyvisonic's decode
  // gates do not take outside a running mode. That read is kept here beside the partition
  // above, which stays pyvisonic's view. S3 takes the newer of the two.
  void note_safety_read(PartitionStatus status, bool alarm, ms_t now) {
    safety_known_ = true;
    safety_status_ = status;
    safety_alarm_ = alarm;
    safety_at_ = now;
  }
  bool s3_known() const { return state_known_ || safety_known_; }
  ms_t s3_at() const;
  PartitionStatus s3_status() const;
  // Positively disarmed and idle by the newer read (no siren, no alarm type).
  bool s3_disarmed_idle() const;
  // ---- Partitions (safety-gates.md S3). S3 reads partition 1 only, so panel config
  // refuses a panel that reports more than one partition in use. Two sources: the records of
  // a B0 24 whose flags mark them valid (py_visonic_message_b0_chunk.py:582-616), and the
  // start-up download by pyvisonic's PartitionEnabled rule (py_visonic_devices.py:679-697).
  // 0: not known yet, which does not block (the S3 rules above still apply).
  void note_partitions_b0(uint8_t n) { partitions_b0_ = n; }
  void note_partitions_eprom(uint8_t n) { partitions_eprom_ = n; }
  uint8_t partitions() const { return partitions_b0_ > partitions_eprom_ ? partitions_b0_ : partitions_eprom_; }
  bool partitioned() const { return partitions() > 1; }
  // The partition state a raw status byte 0x00 to 0x15 stands for (py_partition_state.py).
  static PartitionStatus status_of_raw(uint8_t status);

  // ---- change events
  bool next_event(DecodeEvent *out);
  size_t events_dropped() const { return dropped_; }

  // ---- writers: the decoder and the master only
  void reset_all();         // a new start: everything is forgotten
  void set_up(bool up) { up_ = up; touch(); }
  void set_mode(MasterMode mode) { mode_ = mode; touch(); }
  void set_bell_time(ms_t ms) { bell_time_ = ms; }
  PartitionState &partition_rw() { return part_; }
  ZoneState *zone_rw(size_t number);
  void push(const DecodeEvent &event);
  void touch();
  void stamp_state(ms_t now) {
    state_known_ = true;
    state_at_ = now;
  }

  // Partition logic, ported from pyvisonic.
  // update_partition (py_partition_state.py:412-493): returns the event code the status
  // makes, or -1. In PowerLink the flag bit 7 is not acted on.
  int update_partition(uint8_t status, uint8_t flags, ms_t now);
  // update_panel_state (py_partition_state.py:313-410): one event, with the zone it names (0 none).
  void update_panel_state(int event, uint8_t zone, ms_t now);
  // The two partition timers (alarm and intruder). Returns true when one ran out.
  bool tick(ms_t now);

 private:
  void siren_test(uint8_t zone, ms_t now);
  void start_intruder_timer(ms_t now);
  void stop_intruder_timer();

  HaState compute_ha() const;
  uint8_t partitions_b0_ = 0;
  uint8_t partitions_eprom_ = 0;
  bool up_ = false;
  HaState ha_ = HaState::kUnavailable;
  MasterMode mode_ = MasterMode::kPaused;
  PartitionState part_;
  ZoneState zones_[kPanelZones];
  ms_t bell_time_ = kDefaultBellTimeMs;
  bool state_known_ = false;
  ms_t state_at_ = 0;
  bool frame_known_ = false;
  ms_t frame_at_ = 0;
  uint32_t revision_ = 0;
  bool safety_known_ = false;
  PartitionStatus safety_status_ = PartitionStatus::kUnknown;
  bool safety_alarm_ = false;
  ms_t safety_at_ = 0;

  DecodeEvent ring_[kPanelEventCap];
  size_t head_ = 0;
  size_t count_ = 0;
  size_t dropped_ = 0;
};

}  // namespace vcore
