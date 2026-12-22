// Derived from pyvisonic 4.1.6: py_partition_state.py:13-493.
#include "vc_panel_state.h"

namespace vcore {

namespace {

// Event codes (py_enum.py:159-239).
enum : int {
  kEvNone = 0x00,
  kEvAlarmInterior = 0x01,
  kEvAlarmPerimeter = 0x02,
  kEvAlarmDelay = 0x03,
  kEvAlarmSilent24 = 0x04,
  kEvAlarmAudible24 = 0x05,
  kEvTamperSensor = 0x06,
  kEvTamperPanel = 0x07,
  kEvTamperAlarmA = 0x08,
  kEvTamperAlarmB = 0x09,
  kEvCommLoss = 0x0A,
  kEvPanicKeyfob = 0x0B,
  kEvPanicPanel = 0x0C,
  kEvDuress = 0x0D,
  kEvGeneralTrouble = 0x0F,
  kEvGeneralTroubleRestore = 0x10,
  kEvAlarmInteriorRestore = 0x11,
  kEvAlarmPerimeterRestore = 0x12,
  kEvAlarmDelayRestore = 0x13,
  kEvAlarmSilent24Restore = 0x14,
  kEvAlarmAudible24Restore = 0x15,
  kEvTamperSensorRestore = 0x16,
  kEvTamperPanelRestore = 0x17,
  kEvTamperAlarmARestore = 0x18,
  kEvTamperAlarmBRestore = 0x19,
  kEvCommLossRestore = 0x1A,
  kEvGeneralRestore = 0x1B,
  kEvAlarmCancel = 0x1C,
  kEvFire = 0x20,
  kEvFireRestore = 0x21,
  kEvEmergency = 0x23,
  kEvEmergencyRestore = 0x24,
  kEvLowBattery = 0x29,
  kEvLowBatteryRestore = 0x2A,
  kEvAcFail = 0x2B,
  kEvAcFailRestore = 0x2C,
  kEvPanelLowBattery = 0x2D,
  kEvPanelLowBatteryRestore = 0x2E,
  kEvRfJamming = 0x2F,
  kEvRfJammingRestore = 0x30,
  kEvCommFailure = 0x31,
  kEvCommFailureRestore = 0x32,
  kEvPhoneFailure = 0x33,
  kEvPhoneFailureRestore = 0x34,
  kEvFuseFailure = 0x36,
  kEvFuseFailureRestore = 0x37,
  kEvKeyfobLowBattery = 0x38,
  kEvKeyfobLowBatteryRestore = 0x39,
  kEvKeypadLowBattery = 0x3C,
  kEvKeypadLowBatteryRestore = 0x3D,
  kEvGasAlert = 0x49,
  kEvGasAlertRestore = 0x4A,
  kEvGasTrouble = 0x4B,
  kEvGasTroubleRestore = 0x4C,
  kEvFloodAlert = 0x4D,
  kEvFloodAlertRestore = 0x4E,
  kEvSwitchTrouble = 0x4F,
  kEvSwitchTroubleRestore = 0x50,
  kEvArmedHome = 0x51,
  kEvArmedAway = 0x52,
  kEvDisarm = 0x55,
  kEvInstaller = 0x61,
};

template<size_t N> bool in(const int (&set)[N], int event) {
  for (int value : set) {
    if (value == event)
      return true;
  }
  return false;
}

const int kTamperSet[] = {kEvNone, kEvTamperSensor, kEvTamperAlarmA, kEvTamperAlarmB, kEvTamperPanel};
const int kTamperRestore[] = {kEvGeneralRestore, kEvTamperSensorRestore, kEvTamperAlarmARestore, kEvTamperAlarmBRestore,
                              kEvTamperPanelRestore};
const int kIntruderSet[] = {kEvAlarmInterior, kEvAlarmPerimeter, kEvAlarmDelay, kEvAlarmSilent24, kEvAlarmAudible24};
const int kIntruderRestore[] = {kEvGeneralRestore,       kEvDisarm,          kEvAlarmCancel,          kEvAlarmInteriorRestore,
                                kEvAlarmPerimeterRestore, kEvAlarmDelayRestore, kEvAlarmSilent24Restore, kEvAlarmAudible24Restore};
const int kAlarmRestore[] = {kEvGeneralRestore, kEvFireRestore, kEvEmergencyRestore, kEvGasAlertRestore, kEvFloodAlertRestore,
                             kEvAlarmCancel};
const int kBatteryRestore[] = {kEvGeneralRestore, kEvPanelLowBatteryRestore};
const int kTroubleRestore[] = {kEvGasTroubleRestore,  kEvSwitchTroubleRestore,   kEvGeneralRestore,       kEvCommLossRestore,
                               kEvGeneralTroubleRestore, kEvLowBatteryRestore,   kEvAcFailRestore,        kEvRfJammingRestore,
                               kEvCommFailureRestore, kEvPhoneFailureRestore,    kEvFuseFailureRestore,   kEvKeyfobLowBatteryRestore,
                               kEvKeypadLowBatteryRestore};

// The alarm an event starts, or -1 (py_partition_state.py:19-28).
int alarm_of(int event) {
  switch (event) {
    case kEvNone:
      return static_cast<int>(AlarmType::kNone);
    case kEvPanicKeyfob:
    case kEvPanicPanel:
    case kEvDuress:
      return static_cast<int>(AlarmType::kPanic);
    case kEvFire:
      return static_cast<int>(AlarmType::kFire);
    case kEvEmergency:
      return static_cast<int>(AlarmType::kEmergency);
    case kEvGasAlert:
      return static_cast<int>(AlarmType::kGas);
    case kEvFloodAlert:
      return static_cast<int>(AlarmType::kFlood);
    default:
      return -1;
  }
}

// The trouble an event starts, or -1 (py_partition_state.py:59-73).
int trouble_of(int event) {
  switch (event) {
    case kEvNone:
      return static_cast<int>(TroubleType::kNone);
    case kEvSwitchTrouble:
    case kEvGasTrouble:
    case kEvGeneralTrouble:
      return static_cast<int>(TroubleType::kGeneral);
    case kEvCommLoss:
    case kEvCommFailure:
      return static_cast<int>(TroubleType::kCommunication);
    case kEvLowBattery:
    case kEvKeyfobLowBattery:
    case kEvKeypadLowBattery:
      return static_cast<int>(TroubleType::kBattery);
    case kEvAcFail:
    case kEvFuseFailure:
      return static_cast<int>(TroubleType::kPower);
    case kEvRfJamming:
      return static_cast<int>(TroubleType::kJamming);
    case kEvPhoneFailure:
      return static_cast<int>(TroubleType::kTelephone);
    default:
      return -1;
  }
}

// One row of the status table (py_partition_state.py:127-153). Tri for "disarmed" and "armed":
// unknown is kNone.
struct StatusRow {
  Tri disarmed;
  Tri armed;
  bool entry;
  PartitionStatus state;
  int event;  // -1: none
};

constexpr Tri Yes = Tri::kTrue, No = Tri::kFalse, Unk = Tri::kNone;
const StatusRow kStatusRows[0x16] = {
    {Yes, No, false, PartitionStatus::kDisarmed, kEvDisarm},
    {No, Yes, false, PartitionStatus::kArmingHome, -1},
    {No, Yes, false, PartitionStatus::kArmingAway, -1},
    {No, Yes, true, PartitionStatus::kEntryDelay, -1},
    {No, Yes, false, PartitionStatus::kArmedHome, kEvArmedHome},
    {No, Yes, false, PartitionStatus::kArmedAway, kEvArmedAway},
    {Yes, No, false, PartitionStatus::kUserTest, -1},
    {Unk, Unk, false, PartitionStatus::kDownloading, -1},
    {Unk, Unk, false, PartitionStatus::kInstaller, kEvInstaller},
    {Unk, Unk, false, PartitionStatus::kInstaller, kEvInstaller},
    {No, Yes, false, PartitionStatus::kArmedHome, kEvArmedHome},
    {No, Yes, false, PartitionStatus::kArmedAway, kEvArmedAway},
    {Unk, Unk, false, PartitionStatus::kDisarmed, kEvDisarm},
    {Unk, Unk, false, PartitionStatus::kDisarmed, kEvDisarm},
    {Unk, Unk, false, PartitionStatus::kUnknown, kEvDisarm},
    {Unk, Unk, false, PartitionStatus::kUnknown, kEvDisarm},
    {Yes, No, false, PartitionStatus::kDisarmed, kEvDisarm},
    {No, Yes, false, PartitionStatus::kArmingHome, -1},
    {No, Yes, false, PartitionStatus::kArmingAway, -1},
    {No, Yes, true, PartitionStatus::kEntryDelayInstant, -1},
    {No, Yes, false, PartitionStatus::kArmedHomeInstant, kEvArmedHome},
    {No, Yes, false, PartitionStatus::kArmedAwayInstant, kEvArmedAway},
};

}  // namespace

const char *master_mode_name(MasterMode mode) {
  switch (mode) {
    case MasterMode::kPaused:
      return "PAUSED";
    case MasterMode::kStarting:
      return "STARTING";
    case MasterMode::kDownload:
      return "DOWNLOAD";
    case MasterMode::kStandard:
      return "STANDARD";
    case MasterMode::kStandardPlus:
      return "STANDARD_PLUS";
    case MasterMode::kPowerlink:
      return "POWERLINK";
    case MasterMode::kStopped:
      return "STOPPED";
  }
  return "NONE";
}

bool master_mode_running(MasterMode mode) {
  return mode == MasterMode::kStandard || mode == MasterMode::kStandardPlus || mode == MasterMode::kPowerlink;
}

const char *partition_status_name(PartitionStatus status) {
  switch (status) {
    case PartitionStatus::kUnknown:
      return "UNKNOWN";
    case PartitionStatus::kDisarmed:
      return "DISARMED";
    case PartitionStatus::kArmingHome:
      return "ARMING_HOME";
    case PartitionStatus::kArmingAway:
      return "ARMING_AWAY";
    case PartitionStatus::kEntryDelay:
      return "ENTRY_DELAY";
    case PartitionStatus::kEntryDelayInstant:
      return "ENTRY_DELAY_INSTANT";
    case PartitionStatus::kArmedHome:
      return "ARMED_HOME";
    case PartitionStatus::kArmedAway:
      return "ARMED_AWAY";
    case PartitionStatus::kArmedHomeInstant:
      return "ARMED_HOME_INSTANT";
    case PartitionStatus::kArmedAwayInstant:
      return "ARMED_AWAY_INSTANT";
    case PartitionStatus::kUserTest:
      return "USER_TEST";
    case PartitionStatus::kDownloading:
      return "DOWNLOADING";
    case PartitionStatus::kInstaller:
      return "INSTALLER";
  }
  return "UNKNOWN";
}

const char *ha_state_name(HaState state) {
  switch (state) {
    case HaState::kUnknown:
      return "unknown";
    case HaState::kDisarmed:
      return "disarmed";
    case HaState::kArming:
      return "arming";
    case HaState::kPending:
      return "pending";
    case HaState::kArmedHome:
      return "armed_home";
    case HaState::kArmedAway:
      return "armed_away";
    case HaState::kTriggered:
      return "triggered";
    case HaState::kUnavailable:
      return "unavailable";
  }
  return "unknown";
}

const char *alarm_type_name(AlarmType type) {
  switch (type) {
    case AlarmType::kNone:
      return "NONE";
    case AlarmType::kPanic:
      return "PANIC";
    case AlarmType::kFire:
      return "FIRE";
    case AlarmType::kEmergency:
      return "EMERGENCY";
    case AlarmType::kGas:
      return "GAS";
    case AlarmType::kFlood:
      return "FLOOD";
  }
  return "NONE";
}

const char *trouble_type_name(TroubleType type) {
  switch (type) {
    case TroubleType::kNone:
      return "none";
    case TroubleType::kGeneral:
      return "general";
    case TroubleType::kCommunication:
      return "communication";
    case TroubleType::kBattery:
      return "battery";
    case TroubleType::kPower:
      return "power";
    case TroubleType::kJamming:
      return "jamming";
    case TroubleType::kTelephone:
      return "telephone";
  }
  return "none";
}

const char *zone_cond_name(ZoneCond cond) {
  switch (cond) {
    case ZoneCond::kState:
      return "STATE";
    case ZoneCond::kBypass:
      return "BYPASS";
    case ZoneCond::kArmed:
      return "ARMED";
    case ZoneCond::kTrigger:
      return "TRIGGER";
    case ZoneCond::kCamera:
      return "CAMERA";
    case ZoneCond::kEnrolled:
      return "ENROLLED";
    case ZoneCond::kTamper:
      return "TAMPER";
    case ZoneCond::kRestore:
      return "RESTORE";
    case ZoneCond::kBattery:
      return "BATTERY";
  }
  return "STATE";
}

const char *image_state_name(ImageState state) {
  switch (state) {
    case ImageState::kSuccess:
      return "success";
    case ImageState::kFailed:
      return "failed";
    case ImageState::kDegraded:
      return "degraded";
    case ImageState::kDelayed:
      return "delayed";
    case ImageState::kAborted:
      return "aborted";
  }
  return "failed";
}

const char *link_problem_name(LinkProblem problem) {
  switch (problem) {
    case LinkProblem::kCrcError:
      return "CRC_ERROR";
    case LinkProblem::kNoPowerlinkForPeriod:
      return "NO_POWERLINK_FOR_PERIOD";
    case LinkProblem::kNoDataFromPanel:
      return "NO_DATA_FROM_PANEL_DISCONNECTED";
    case LinkProblem::kSamePacket:
      return "SAME_PACKET_ERROR";
  }
  return "CRC_ERROR";
}

// ---------------------------------------------------------------------------- PanelState

void PanelState::touch() {
  revision_++;
  if (!up_)
    ha_ = HaState::kUnavailable;
  else if (part_.siren || part_.status != PartitionStatus::kDownloading)
    ha_ = compute_ha();
  else if (ha_ == HaState::kUnavailable)
    ha_ = HaState::kUnknown;
}

HaState PanelState::compute_ha() const {
  if (!up_)
    return HaState::kUnavailable;
  if (part_.siren)
    return HaState::kTriggered;
  switch (part_.status) {
    case PartitionStatus::kDisarmed:
      return HaState::kDisarmed;
    case PartitionStatus::kArmingHome:
    case PartitionStatus::kArmingAway:
      return HaState::kArming;
    case PartitionStatus::kEntryDelay:
    case PartitionStatus::kEntryDelayInstant:
      return HaState::kPending;
    case PartitionStatus::kArmedHome:
    case PartitionStatus::kArmedHomeInstant:
      return HaState::kArmedHome;
    case PartitionStatus::kArmedAway:
    case PartitionStatus::kArmedAwayInstant:
      return HaState::kArmedAway;
    case PartitionStatus::kUnknown:
    case PartitionStatus::kUserTest:
    case PartitionStatus::kInstaller:
    case PartitionStatus::kDownloading:
      return HaState::kUnknown;
  }
  return HaState::kUnknown;
}

TroubleType PanelState::trouble() const {
  if (part_.trouble != TroubleType::kNone)
    return part_.trouble;
  if (part_.communication_trouble)
    return TroubleType::kCommunication;
  if (part_.battery_trouble)
    return TroubleType::kBattery;
  if (part_.general_trouble)
    return TroubleType::kGeneral;
  return TroubleType::kNone;
}

const ZoneState *PanelState::zone(size_t number) const {
  if (number == 0 || number > kPanelZones || !zones_[number - 1].present)
    return nullptr;
  return &zones_[number - 1];
}

ZoneState *PanelState::zone_rw(size_t number) {
  if (number == 0 || number > kPanelZones)
    return nullptr;
  return &zones_[number - 1];
}

size_t PanelState::zone_count() const {
  size_t count = 0;
  for (const ZoneState &z : zones_)
    count += z.present ? 1 : 0;
  return count;
}

bool PanelState::next_event(DecodeEvent *out) {
  if (count_ == 0)
    return false;
  *out = ring_[head_];
  head_ = (head_ + 1) % kPanelEventCap;
  count_--;
  return true;
}

void PanelState::push(const DecodeEvent &event) {
  if (count_ == kPanelEventCap) {
    head_ = (head_ + 1) % kPanelEventCap;
    count_--;
    dropped_++;
  }
  ring_[(head_ + count_) % kPanelEventCap] = event;
  count_++;
  touch();
}

PartitionStatus PanelState::status_of_raw(uint8_t status) { return status < 0x16 ? kStatusRows[status].state : PartitionStatus::kUnknown; }

ms_t PanelState::s3_at() const {
  if (state_known_ && (!safety_known_ || state_at_ >= safety_at_))
    return state_at_;
  return safety_known_ ? safety_at_ : 0;
}

PartitionStatus PanelState::s3_status() const {
  if (state_known_ && (!safety_known_ || state_at_ >= safety_at_))
    return part_.status;
  return safety_known_ ? safety_status_ : PartitionStatus::kUnknown;
}

bool PanelState::s3_disarmed_idle() const {
  if (state_known_ && (!safety_known_ || state_at_ >= safety_at_))
    return part_.status == PartitionStatus::kDisarmed && !part_.siren && part_.alarm == AlarmType::kNone && !part_.alarm_flag;
  return safety_known_ && safety_status_ == PartitionStatus::kDisarmed && !safety_alarm_;
}

void PanelState::reset_all() {
  part_ = PartitionState();
  safety_known_ = false;
  safety_alarm_ = false;
  safety_status_ = PartitionStatus::kUnknown;
  safety_at_ = 0;
  partitions_b0_ = 0;
  partitions_eprom_ = 0;
  for (ZoneState &z : zones_)
    z = ZoneState();
  bell_time_ = kDefaultBellTimeMs;
  state_known_ = false;
  state_at_ = 0;
  frame_known_ = false;
  frame_at_ = 0;
  touch();
}

void PanelState::start_intruder_timer(ms_t now) {
  part_.intruder_timer_at = now + bell_time_;
  if (part_.intruder_timer_at == 0)
    part_.intruder_timer_at = 1;
  part_.siren = true;
}

void PanelState::stop_intruder_timer() {
  part_.intruder_timer_at = 0;
  part_.intruder = false;
  part_.siren = false;
  part_.siren_zone = 0;
}

// The siren test of py_partition_state.py:392-404: an intruder while armed, not in entry
// delay, confirmed or after an entry delay, starts the siren and its bell-time timer.
void PanelState::siren_test(uint8_t zone, ms_t now) {
  if (part_.siren || part_.source < 0 || !part_.intruder)
    return;
  const StatusRow &row = kStatusRows[part_.source];
  if (row.armed == Tri::kTrue && !row.entry && (part_.intruder_confirmed || part_.was_entry_delay)) {
    part_.siren = true;
    part_.siren_zone = zone;
    start_intruder_timer(now);
  }
}

int PanelState::update_partition(uint8_t status, uint8_t flags, ms_t now) {
  const bool was_entry = part_.source >= 0 && kStatusRows[part_.source].entry;
  int event = -1;
  Tri disarmed = Tri::kNone, armed = Tri::kNone;
  bool entry = false;
  if (status < 0x16) {
    const StatusRow &row = kStatusRows[status];
    part_.source = status;
    disarmed = row.disarmed;
    armed = row.armed;
    entry = row.entry;
    part_.status = row.state;
    event = row.event;
  } else {
    part_.status = PartitionStatus::kUnknown;
    part_.source = -1;
  }
  if (entry)
    part_.was_entry_delay = true;
  if (mode_ == MasterMode::kDownload) {
    part_.status = PartitionStatus::kDownloading;
    part_.source = -1;
  }
  part_.ready = (flags & 0x01) != 0;
  part_.memory = (flags & 0x02) != 0;
  part_.general_trouble = (flags & 0x04) != 0;
  part_.bypass = (flags & 0x08) != 0;
  const bool alarm_flag = (flags & 0x80) != 0;
  // Outside PowerLink the flag sets the siren with no zone (py_partition_state.py:472-481).
  if (mode_ != MasterMode::kPowerlink && armed == Tri::kTrue && !entry && alarm_flag) {
    part_.siren = true;
    part_.siren_zone = 0;
  }
  if (disarmed == Tri::kTrue) {
    if (part_.siren) {
      part_.siren = false;
      part_.siren_zone = 0;
    }
    part_.intruder = false;
    part_.was_entry_delay = false;
    part_.intruder_confirmed = false;
  }
  // MO-08, a deliberate divergence (parity.md D21): the entry delay ran out and the alarm event
  // left before this status, so the siren test at the event still read entry delay. Test it
  // again now the status reads armed, or the state never shows triggered.
  // Not into an exit delay: somebody disarmed and armed again, and the status between was lost.
  const bool arming = part_.status == PartitionStatus::kArmingHome || part_.status == PartitionStatus::kArmingAway;
  if (was_entry && !entry && !arming && armed == Tri::kTrue && part_.entry_alarm_zone >= 0)
    siren_test(static_cast<uint8_t>(part_.entry_alarm_zone), now);
  if (!entry)
    part_.entry_alarm_zone = -1;
  touch();
  return event;
}

void PanelState::update_panel_state(int event, uint8_t zone, ms_t now) {
  const AlarmType old_alarm = part_.alarm;
  if (in(kTamperSet, event))
    part_.tamper = true;
  if (in(kTamperRestore, event))
    part_.tamper = false;
  if (in(kIntruderSet, event)) {
    part_.intruder = true;
    if (event != kEvAlarmDelay)
      part_.intruder_confirmed = true;
    if (part_.source >= 0 && kStatusRows[part_.source].entry)
      part_.entry_alarm_zone = static_cast<int8_t>(zone);
  }
  if (in(kIntruderRestore, event)) {
    part_.intruder = false;
    part_.intruder_confirmed = false;
    part_.entry_alarm_zone = -1;
  }
  const int alarm = alarm_of(event);
  if (alarm >= 0)
    part_.alarm = static_cast<AlarmType>(alarm);
  if (in(kAlarmRestore, event))
    part_.alarm = AlarmType::kNone;
  if (event == kEvPanelLowBattery)
    part_.battery_trouble = true;
  if (in(kBatteryRestore, event))
    part_.battery_trouble = false;
  const int trouble = trouble_of(event);
  if (trouble >= 0)
    part_.trouble = static_cast<TroubleType>(trouble);
  if (in(kTroubleRestore, event))
    part_.trouble = TroubleType::kNone;

  if (part_.siren) {
    if (!part_.intruder) {
      part_.siren = false;
      part_.siren_zone = 0;
      if (part_.intruder_timer_at != 0)
        stop_intruder_timer();
    }
  } else {
    siren_test(zone, now);
  }
  const bool timed = part_.alarm == AlarmType::kFire || part_.alarm == AlarmType::kEmergency || part_.alarm == AlarmType::kPanic ||
                     part_.alarm == AlarmType::kGas || part_.alarm == AlarmType::kFlood;
  if (timed) {
    if (old_alarm != part_.alarm) {
      part_.alarm_timer_at = now + bell_time_;
      if (part_.alarm_timer_at == 0)
        part_.alarm_timer_at = 1;
    }
  } else {
    part_.alarm_timer_at = 0;
    part_.alarm = AlarmType::kNone;
  }
  touch();
}

bool PanelState::tick(ms_t now) {
  bool fired = false;
  if (part_.alarm_timer_at != 0 && now >= part_.alarm_timer_at) {
    part_.alarm_timer_at = 0;
    part_.alarm = AlarmType::kNone;
    fired = true;
  }
  if (part_.intruder_timer_at != 0 && now >= part_.intruder_timer_at) {
    part_.intruder_timer_at = 0;
    part_.intruder = false;
    part_.siren = false;
    part_.siren_zone = 0;
    fired = true;
  }
  if (fired)
    touch();
  return fired;
}

}  // namespace vcore
