#include "vh_text.h"

#include <cstdio>
#include <cstring>

namespace esphome::visonic {

using vcore::AlarmKind;
using vcore::CaptureEnd;
using vcore::CaptureFileType;
using vcore::CaptureOrigin;
using vcore::CloudStage;
using vcore::CodeDoubt;
using vcore::Command;
using vcore::LimitedReason;
using vcore::Origin;
using vcore::Outcome;
using vcore::PanelMode;
using vcore::PanelWord;
using vcore::SensorKind;
using vcore::ZoneShape;

size_t iso_time(const vcore::WallTime &wall, char *out, size_t cap) {
  if (cap == 0)
    return 0;
  out[0] = '\0';
  if (!wall.valid)
    return 0;
  const int64_t secs = wall.unix_s;
  const int64_t days = (secs >= 0 ? secs : secs - 86399) / 86400;
  const int64_t rem = secs - days * 86400;
  // Civil date from days since 1970 (Howard Hinnant's algorithm).
  const int64_t z = days + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const int64_t doe = z - era * 146097;
  const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64_t mp = (5 * doy + 2) / 153;
  const int64_t d = doy - (153 * mp + 2) / 5 + 1;
  const int64_t m = mp < 10 ? mp + 3 : mp - 9;
  const int64_t y = yoe + era * 400 + (m <= 2 ? 1 : 0);
  const int made = std::snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02d+00:00", static_cast<int>(y), static_cast<int>(m),
                                 static_cast<int>(d), static_cast<int>(rem / 3600), static_cast<int>((rem / 60) % 60),
                                 static_cast<int>(rem % 60));
  return made > 0 && static_cast<size_t>(made) < cap ? static_cast<size_t>(made) : 0;
}

const char *panel_word_text(PanelWord word) {
  switch (word) {
    case PanelWord::kUnknown:
      return "unknown";
    case PanelWord::kDisarmed:
      return "disarmed";
    case PanelWord::kArmingHome:
      return "arming_home";
    case PanelWord::kArmingAway:
      return "arming_away";
    case PanelWord::kEntryDelay:
      return "entry_delay";
    case PanelWord::kEntryDelayInstant:
      return "entry_delay_instant";
    case PanelWord::kArmedHome:
      return "armed_home";
    case PanelWord::kArmedAway:
      return "armed_away";
    case PanelWord::kArmedHomeBypass:
      return "armed_home_bypass";
    case PanelWord::kArmedAwayBypass:
      return "armed_away_bypass";
    case PanelWord::kArmedHomeInstant:
      return "armed_home_instant";
    case PanelWord::kArmedAwayInstant:
      return "armed_away_instant";
    case PanelWord::kUserTest:
      return "user_test";
    case PanelWord::kDownloading:
      return "downloading";
    case PanelWord::kInstaller:
      return "installer";
    case PanelWord::kTriggered:
      return "triggered";
  }
  return "unknown";
}

const char *alarm_kind_text(AlarmKind kind) {
  switch (kind) {
    case AlarmKind::kNone:
      return "none";
    case AlarmKind::kIntruder:
      return "intruder";
    case AlarmKind::kTamper:
      return "tamper";
    case AlarmKind::kPanic:
      return "panic";
    case AlarmKind::kFire:
      return "fire";
    case AlarmKind::kEmergency:
      return "emergency";
    case AlarmKind::kGas:
      return "gas";
    case AlarmKind::kFlood:
      return "flood";
  }
  return "none";
}

const char *panel_mode_text(PanelMode mode) {
  switch (mode) {
    case PanelMode::kStarting:
      return "starting";
    case PanelMode::kDownload:
      return "download";
    case PanelMode::kPowerlink:
      return "powerlink";
    case PanelMode::kStandardPlus:
      return "standard_plus";
    case PanelMode::kStandard:
      return "standard";
    case PanelMode::kProblem:
      return "problem";
    case PanelMode::kObserver:
      return "observer";
  }
  return "problem";
}

const char *limited_reason_text(LimitedReason reason) {
  switch (reason) {
    case LimitedReason::kNone:
      return "none";
    case LimitedReason::kNotDisarmed:
      return "not_disarmed";
    case LimitedReason::kInstaller:
      return "installer";
    case LimitedReason::kStateUnknown:
      return "state_unknown";
    case LimitedReason::kNoToken:
      return "no_token";
    case LimitedReason::kDenied:
      return "denied";
    case LimitedReason::kDownloadFailed:
      return "download_failed";
    case LimitedReason::kUnsupportedPanel:
      return "unsupported_panel";
  }
  return "none";
}

const char *cloud_stage_text(CloudStage stage) {
  switch (stage) {
    case CloudStage::kOff:
      return "off";
    case CloudStage::kWaitingForPanel:
      return "waiting_for_panel";
    case CloudStage::kPaused:
      return "paused";
    case CloudStage::kDryRun:
      return "dry_run";
    case CloudStage::kConnecting:
      return "connecting";
    case CloudStage::kInSession:
      return "in_session";
    case CloudStage::kKeepAliveOk:
      return "keepalive_ok";
    case CloudStage::kIdle:
      return "idle";
    case CloudStage::kErrorKeepAlive:
      return "error_keepalive_failed";
    case CloudStage::kErrorConnect:
      return "error_connect_failed";
    case CloudStage::kErrorNoAck:
      return "error_no_ack";
    case CloudStage::kErrorNak:
      return "error_nak";
    case CloudStage::kErrorWatchdog:
      return "error_rx_watchdog";
    case CloudStage::kErrorClosed:
      return "error_closed_by_cloud";
  }
  return "off";
}

const char *trouble_kind_text(vcore::TroubleKind kind) {
  switch (kind) {
    case vcore::TroubleKind::kNone:
      return "none";
    case vcore::TroubleKind::kGeneral:
      return "general";
    case vcore::TroubleKind::kCommunication:
      return "communication";
    case vcore::TroubleKind::kBattery:
      return "battery";
    case vcore::TroubleKind::kPower:
      return "power";
    case vcore::TroubleKind::kJamming:
      return "jamming";
    case vcore::TroubleKind::kTelephone:
      return "telephone";
  }
  return "none";
}

size_t trouble_sources_text(uint8_t sources, char *out, size_t cap) {
  static const struct {
    uint8_t bit;
    const char *word;
  } kWords[] = {{vcore::kTroubleFromEvent, "event"},
                {vcore::kTroubleFromStatusFlag, "status_flag"},
                {vcore::kTroubleFromPanelBattery, "panel_battery"},
                {vcore::kTroubleFromPanelComm, "panel_communication"}};
  if (cap == 0)
    return 0;
  size_t n = 0;
  out[0] = '\0';
  for (const auto &w : kWords) {
    if ((sources & w.bit) == 0)
      continue;
    const int k = std::snprintf(out + n, cap - n, "%s%s", n != 0 ? "+" : "", w.word);
    if (k < 0 || static_cast<size_t>(k) >= cap - n)
      break;
    n += static_cast<size_t>(k);
  }
  if (n == 0) {
    std::snprintf(out, cap, "none");
    n = std::strlen(out);
  }
  return n;
}

const char *code_doubt_text(CodeDoubt doubt) {
  switch (doubt) {
    case CodeDoubt::kNone:
      return "none";
    case CodeDoubt::kUserCode:
      return "user_code";
    case CodeDoubt::kDownloadCode:
      return "download_code";
  }
  return "none";
}

const char *origin_text(Origin origin) {
  switch (origin) {
    case Origin::kHaEntity:
      return "ha_entity";
    case Origin::kHaAction:
      return "ha_action";
    case Origin::kCloud:
      return "cloud";
    case Origin::kHome:
      return "apple_home";
    case Origin::kWeb:
      return "web";
  }
  return "ha_action";
}

const char *command_text(Command command) {
  switch (command) {
    case Command::kArmHome:
      return "arm_home";
    case Command::kArmAway:
      return "arm_away";
    case Command::kArmHomeInstant:
      return "arm_home_instant";
    case Command::kArmAwayInstant:
      return "arm_away_instant";
    case Command::kDisarm:
      return "disarm";
    case Command::kMute:
      return "mute";
    case Command::kPanic:
      return "panic";
    case Command::kSiren:
      return "trigger";
    case Command::kBypassOn:
      return "bypass_on";
    case Command::kBypassOff:
      return "bypass_off";
    case Command::kCaptureRequest:
      return "request_capture";
  }
  return "unknown";
}

const char *capture_origin_text(CaptureOrigin origin) {
  switch (origin) {
    case CaptureOrigin::kHa:
      return "ha";
    case CaptureOrigin::kCloud:
      return "cloud";
    case CaptureOrigin::kPanel:
      return "panel";
  }
  return "panel";
}

const char *capture_end_text(CaptureEnd end) {
  switch (end) {
    case CaptureEnd::kLast:
      return "last";
    case CaptureEnd::kIdle:
      return "idle";
    case CaptureEnd::kNewCapture:
      return "new_capture";
    case CaptureEnd::kCap:
      return "cap";
  }
  return "idle";
}

const char *capture_type_text(CaptureFileType type) {
  switch (type) {
    case CaptureFileType::kImage:
      return "image";
    case CaptureFileType::kAudio:
      return "audio";
  }
  return "image";
}

const char *zone_shape_text(ZoneShape shape) {
  switch (shape) {
    case ZoneShape::kNotEnrolled:
      return "not_enrolled";
    case ZoneShape::kContact:
      return "contact";
    case ZoneShape::kTrigger:
      return "trigger";
    case ZoneShape::kContactTrigger:
      return "contact_trigger";
    case ZoneShape::kNone:
      return "none";
    case ZoneShape::kUnknown:
      return "unknown";
  }
  return "unknown";
}

const char *sensor_kind_text(SensorKind kind) {
  switch (kind) {
    case SensorKind::kUnknown:
      return "unknown";
    case SensorKind::kMagnet:
      return "magnet";
    case SensorKind::kWired:
      return "wired";
    case SensorKind::kMotion:
      return "motion";
    case SensorKind::kCamera:
      return "camera";
    case SensorKind::kGlassBreak:
      return "glass_break";
    case SensorKind::kSound:
      return "sound";
    case SensorKind::kSmoke:
      return "smoke";
    case SensorKind::kFlood:
      return "flood";
    case SensorKind::kGas:
      return "gas";
    case SensorKind::kShock:
      return "shock";
    case SensorKind::kShockContact:
      return "shock_contact";
    case SensorKind::kTemperature:
      return "temperature";
    case SensorKind::kRepeater:
      return "repeater";
  }
  return "unknown";
}

const char *trigger_kind_text(SensorKind kind) {
  switch (kind) {
    case SensorKind::kMotion:
    case SensorKind::kCamera:
      return "motion";
    case SensorKind::kShock:
    case SensorKind::kShockContact:
      return "shock";
    case SensorKind::kGlassBreak:
      return "glass";
    case SensorKind::kSound:
      return "sound";
    case SensorKind::kSmoke:
      return "smoke";
    case SensorKind::kFlood:
      return "flood";
    case SensorKind::kGas:
      return "gas";
    case SensorKind::kUnknown:
    case SensorKind::kMagnet:
    case SensorKind::kWired:
    case SensorKind::kTemperature:
    case SensorKind::kRepeater:
      return "other";
  }
  return "other";
}

ErrorCode error_of(Outcome outcome) {
  switch (outcome) {
    case Outcome::kOk:
      return ErrorCode::kOk;
    case Outcome::kGateOff:
      return ErrorCode::kGateOff;
    case Outcome::kNotReady:
      return ErrorCode::kNotReady;
    case Outcome::kNotDisarmed:
      return ErrorCode::kNotDisarmed;
    case Outcome::kBusy:
      return ErrorCode::kBusy;
    case Outcome::kDenied:
      return ErrorCode::kDenied;
    case Outcome::kInvalid:
      return ErrorCode::kInvalid;
    case Outcome::kQueueFull:
      return ErrorCode::kQueueFull;
    case Outcome::kTimeout:
      return ErrorCode::kTimeout;
    case Outcome::kInternal:
      return ErrorCode::kInternal;
  }
  return ErrorCode::kInternal;
}

struct CodeText {
  const char *code;
  const char *message;
};

// One row per ErrorCode, in its order.
static const CodeText CODES[kErrorCodes] = {
    {"ok", "ok"},
    {"gate_off", "gate_off: the allow flag for this origin and command is off"},
    {"not_ready", "not_ready: the panel line is down or no panel state is known yet"},
    {"not_disarmed", "not_disarmed: the panel is not positively disarmed and idle"},
    {"busy", "busy: the panel line is busy, try again"},
    {"denied", "denied: the panel refused"},
    {"invalid", "invalid: an argument is out of range or malformed"},
    {"queue_full", "queue_full: the queue is full"},
    {"timeout", "timeout: the time limit passed"},
    {"internal", "internal: internal error"},
    {"budget", "budget: the login budget for this hour is spent"},
    {"unknown_key", "unknown_key: the settings map has no such key"},
    {"no_map", "no_map: no baked-in map fits this panel"},
    {"sensitive", "sensitive: the setting is protected"},
    {"read_only", "read_only: the setting cannot be written"},
    {"verify_failed", "verify_failed: the write could not be confirmed by reading it back"},
    {"zone_occupied", "zone_occupied: the zone already holds a device"},
    {"unknown_job", "unknown_job: no such job"},
    {"interrupted", "interrupted: the firmware restarted while this job ran"},
    {"not_applicable", "not_applicable: the device in this zone has no such setting"},
    {"no_input", "no_input: the contact would be left with no input: its reed switch and wired input both off"},
    {"partitions", "partitions: partitions are enabled: panel config, enrol and remove need a single-partition panel"},
};

const char *error_code_text(ErrorCode code) {
  const auto n = static_cast<unsigned>(code);
  return n < kErrorCodes ? CODES[n].code : "internal";
}

const char *error_message(ErrorCode code) {
  const auto n = static_cast<unsigned>(code);
  return n < kErrorCodes ? CODES[n].message : CODES[static_cast<unsigned>(ErrorCode::kInternal)].message;
}

}  // namespace esphome::visonic
