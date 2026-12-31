#ifdef USE_VISONIC_FAKE_PANEL

#include "vh_fake_panel.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esphome/components/visonic_core/vc_zone_params.h"
#include "vh_fake_jpeg.h"

namespace esphome::visonic {

using vcore::Command;
using vcore::Outcome;
using vcore::PanelEvent;
using vcore::PanelEventKind;
using vcore::PanelWord;

static constexpr vcore::ms_t kAckMs = 150;
static constexpr vcore::ms_t kFilePeriodMs = 400;

vcore::ZoneView FakePanel::zone(unsigned zone) const {
  if (zone < 1 || zone > vcore::kZoneSlots)
    return vcore::ZoneView{};
  vcore::ZoneView view = zones_[zone - 1];
  view.known = view.known && view_.line_up;
  return view;
}

void FakePanel::push_(const PanelEvent &event) {
  if (count_ == kEvents)
    return;
  events_[(head_ + count_) % kEvents] = event;
  count_++;
}

bool FakePanel::next_event(PanelEvent &out) {
  if (count_ == 0)
    return false;
  out = events_[head_];
  head_ = (head_ + 1) % kEvents;
  count_--;
  return true;
}

void FakePanel::come_up(PanelWord word, bool list_read) {
  talking_ = true;
  view_.line_up = true;
  view_.have_frame = true;
  view_.last_frame_ms = now_;
  view_.word = word;
  view_.mode = vcore::PanelMode::kPowerlink;
  view_.ready_known = true;
  view_.ready = word == PanelWord::kDisarmed;
  view_.trouble_known = true;
  view_.limited_decided = true;
  view_.limited = word == PanelWord::kDisarmed ? vcore::LimitedReason::kNone : vcore::LimitedReason::kNotDisarmed;
  view_.startup_download_done = list_read;
  view_.panel_allows_bypass = true;
  view_.disarmed_idle_fresh = word == PanelWord::kDisarmed;
  for (vcore::ZoneView &zone : zones_)
    zone.known = true;
  if (list_read) {
    view_.zone_list_read = true;
    PanelEvent event;
    event.kind = PanelEventKind::kZoneList;
    push_(event);
  }
}

void FakePanel::go_quiet(bool verdict) {
  talking_ = false;
  if (verdict)
    view_.line_up = false;
}

void FakePanel::set_word(PanelWord word) {
  view_.word = word;
  view_.ready = word == PanelWord::kDisarmed;
  view_.disarmed_idle_fresh = word == PanelWord::kDisarmed;
  exit_due_ = 0;
}

void FakePanel::set_zone(unsigned zone, vcore::SensorKind kind, bool enrolled) {
  if (zone < 1 || zone > vcore::kZoneSlots)
    return;
  zones_[zone - 1].sensor = kind;
  zones_[zone - 1].known = talking_;
  vcore::ZoneShape shape = vcore::ZoneShape::kNotEnrolled;
  if (enrolled) {
    switch (kind) {
      case vcore::SensorKind::kMagnet:
      case vcore::SensorKind::kWired:
        shape = vcore::ZoneShape::kContact;
        break;
      case vcore::SensorKind::kShockContact:
        shape = vcore::ZoneShape::kContactTrigger;
        break;
      case vcore::SensorKind::kTemperature:
      case vcore::SensorKind::kRepeater:
        shape = vcore::ZoneShape::kNone;
        break;
      case vcore::SensorKind::kUnknown:
        shape = vcore::ZoneShape::kUnknown;
        break;
      case vcore::SensorKind::kMotion:
      case vcore::SensorKind::kCamera:
      case vcore::SensorKind::kGlassBreak:
      case vcore::SensorKind::kSound:
      case vcore::SensorKind::kSmoke:
      case vcore::SensorKind::kFlood:
      case vcore::SensorKind::kGas:
      case vcore::SensorKind::kShock:
        shape = vcore::ZoneShape::kTrigger;
        break;
    }
  }
  list_.set(zone, shape);
}

void FakePanel::set_zone_open(unsigned zone, bool open) {
  if (zone >= 1 && zone <= vcore::kZoneSlots)
    zones_[zone - 1].open = open;
}

void FakePanel::set_zone_flag(unsigned zone, const char *flag, bool value) {
  if (zone < 1 || zone > vcore::kZoneSlots)
    return;
  vcore::ZoneView &z = zones_[zone - 1];
  if (std::strcmp(flag, "tamper") == 0)
    z.tamper = value;
  if (std::strcmp(flag, "battery_low") == 0)
    z.battery_low = value;
  if (std::strcmp(flag, "missing") == 0)
    z.missing = value;
  if (std::strcmp(flag, "inactive") == 0)
    z.inactive = value;
  if (std::strcmp(flag, "trouble") == 0)
    z.trouble = value;
  if (std::strcmp(flag, "bypassed") == 0)
    z.bypassed = value;
}

void FakePanel::trigger(unsigned zone) {
  PanelEvent event;
  event.kind = PanelEventKind::kZoneTrigger;
  event.zone = static_cast<uint8_t>(zone);
  push_(event);
}

void FakePanel::panel_event(uint8_t event_code, uint8_t name_code) {
  PanelEvent event;
  event.kind = PanelEventKind::kPanelEvent;
  event.event_code = event_code;
  event.name_code = name_code;
  event.zone = name_code >= 1 && name_code <= 64 ? name_code : 0;
  push_(event);
}

void FakePanel::cloud_command(vcore::Command command, uint8_t zone) {
  PanelEvent event;
  event.kind = PanelEventKind::kCloudCommand;
  event.event_code = static_cast<uint8_t>(command);
  event.zone = zone;
  event.origin = vcore::CaptureOrigin::kCloud;
  push_(event);
}

vcore::Ticket FakePanel::submit(const vcore::CommandRequest &request, vcore::CommandDone done, Outcome *refused) {
  if (!view_.line_up) {
    if (refused != nullptr)
      *refused = Outcome::kNotReady;
    return 0;
  }
  for (InHand &slot : in_hand_) {
    if (slot.ticket != 0)
      continue;
    slot = InHand{};
    slot.ticket = next_ticket_++;
    slot.request = request;
    slot.done = done;
    slot.due = now_ + kAckMs;
    slot.deny = deny_next_;
    slot.swallow = swallow_next_;
    deny_next_ = false;
    swallow_next_ = false;
    if (request.command == Command::kCaptureRequest) {
      if (view_.capture_active) {
        slot.queued = view_.captures_queued < 5 ? vcore::CaptureQueued::kQueued : vcore::CaptureQueued::kIgnoredFull;
      } else {
        slot.queued = vcore::CaptureQueued::kSent;
      }
    }
    return slot.ticket;
  }
  if (refused != nullptr)
    *refused = Outcome::kBusy;
  return 0;
}

vcore::CaptureQueued FakePanel::capture_queued(vcore::Ticket ticket) const {
  for (const InHand &slot : in_hand_) {
    if (slot.ticket == ticket)
      return slot.queued;
  }
  return vcore::CaptureQueued::kSent;
}

static PanelWord arming_word(Command command) {
  return command == Command::kArmHome || command == Command::kArmHomeInstant ? PanelWord::kArmingHome
                                                                               : PanelWord::kArmingAway;
}

static PanelWord armed_word(Command command) {
  switch (command) {
    case Command::kArmHome:
      return PanelWord::kArmedHome;
    case Command::kArmHomeInstant:
      return PanelWord::kArmedHomeInstant;
    case Command::kArmAwayInstant:
      return PanelWord::kArmedAwayInstant;
    case Command::kArmAway:
    case Command::kDisarm:
    case Command::kMute:
    case Command::kPanic:
    case Command::kSiren:
    case Command::kBypassOn:
    case Command::kBypassOff:
    case Command::kCaptureRequest:
      break;
  }
  return PanelWord::kArmedAway;
}

void FakePanel::apply_(const vcore::CommandRequest &request) {
  switch (request.command) {
    case Command::kArmHome:
    case Command::kArmAway:
    case Command::kArmHomeInstant:
    case Command::kArmAwayInstant:
      view_.word = arming_word(request.command);
      view_.ready = false;
      view_.disarmed_idle_fresh = false;
      after_exit_ = armed_word(request.command);
      exit_due_ = now_ + exit_ms_;
      break;
    case Command::kDisarm:
      set_word(PanelWord::kDisarmed);
      view_.siren = false;
      view_.alarm = vcore::AlarmKind::kNone;
      break;
    case Command::kMute:
      view_.siren = false;
      break;
    case Command::kPanic:
      view_.siren = true;
      view_.alarm = vcore::AlarmKind::kPanic;
      break;
    case Command::kSiren:
      view_.siren = true;
      view_.alarm = vcore::AlarmKind::kIntruder;
      break;
    case Command::kBypassOn:
    case Command::kBypassOff:
      if (request.zone >= 1 && request.zone <= vcore::kZoneSlots)
        zones_[request.zone - 1].bypassed = request.command == Command::kBypassOn;
      break;
    case Command::kCaptureRequest:
      if (!view_.capture_active)
        start_capture(request.zone, request.frames > 2 ? 2 : request.frames, vcore::CaptureOrigin::kHa);
      else if (view_.captures_queued < 5)
        view_.captures_queued++;
      break;
  }
}

void FakePanel::tick(vcore::ms_t now) {
  now_ = now;
  if (talking_) {
    view_.have_frame = true;
    view_.last_frame_ms = now;
  }
  if (exit_due_ != 0 && now >= exit_due_) {
    exit_due_ = 0;
    view_.word = after_exit_;
  }
  for (InHand &slot : in_hand_) {
    if (slot.ticket == 0 || now < slot.due || slot.swallow)
      continue;
    const InHand was = slot;
    Outcome outcome = Outcome::kOk;
    if (was.deny) {
      outcome = Outcome::kDenied;
      view_.code_mismatch = true;
      view_.code_doubt = vcore::CodeDoubt::kUserCode;
    } else {
      sent_[sent_count_ % kSentLog] = Sent{was.request, now};
      sent_count_++;
      apply_(was.request);
      view_.code_mismatch = false;
      view_.code_doubt = vcore::CodeDoubt::kNone;
    }
    // The ticket stays readable for capture_queued() inside the callback.
    if (was.done.fn != nullptr)
      was.done.fn(was.done.ctx, was.ticket, outcome);
    slot = InHand{};
  }
  capture_step_(now);
  if (job_.id != 0 && now >= job_.due && table_ != nullptr) {
    const Job was = job_;
    job_ = Job{};
    char result[160];
    ErrorCode error = ErrorCode::kOk;
    switch (was.request.op) {
      case JobOp::kGetSetting:
      case JobOp::kSetSetting: {
        const vcore::Result<vcore::PanelMap> map = panel_map();
        vcore::ZoneClassSource classes;
        classes.ctx = this;
        classes.class_of = [](const void *ctx, unsigned zone) -> uint8_t {
          return static_cast<const FakePanel *>(ctx)->zone_class(zone);
        };
        vcore::Applies applies = vcore::Applies::kUnknown;
        const vcore::Result<vcore::MapSetting> setting =
            map.ok() ? vcore::cfg_resolve_key(map.value, classes, was.request.key, &applies)
                     : vcore::Result<vcore::MapSetting>(vcore::Status::kNoMap);
        if (!setting.ok()) {
          error = ErrorCode::kUnknownKey;
          result[0] = '\0';
          break;
        }
        // As the engine: a device known not to have the setting, and a write by name to a
        // zone whose class is not known yet, are refused.
        unsigned zone = 0;
        vcore::ZoneAlias alias = vcore::ZoneAlias::kReedSwitch;
        const bool by_name = vcore::parse_zone_key(was.request.key, &zone, &alias);
        if ((applies == vcore::Applies::kNo && (by_name || was.request.op == JobOp::kSetSetting)) ||
            (applies == vcore::Applies::kUnknown && by_name)) {
          error = applies == vcore::Applies::kNo ? ErrorCode::kNotApplicable : ErrorCode::kNotReady;
          result[0] = '\0';
          break;
        }
        if (was.request.op == JobOp::kSetSetting) {
          // As the engine: a contact keeps at least one input.
          vcore::KnownSource known;
          known.ctx = this;
          known.value_of = [](const void *ctx, uint16_t id, uint64_t *v) -> bool {
            return static_cast<const FakePanel *>(ctx)->known_value(id, v);
          };
          const vcore::InputGuard guard = vcore::contact_input_guard(
              map.value, setting.value, static_cast<uint64_t>(std::strtoull(was.request.value, nullptr, 10)), known);
          if (guard != vcore::InputGuard::kFine) {
            error = guard == vcore::InputGuard::kNoInput ? ErrorCode::kNoInput : ErrorCode::kNotReady;
            result[0] = '\0';
            break;
          }
        }
        uint64_t value = vcore::map_option_count(setting.value) > 0 ? vcore::map_option_value(setting.value, 0) : 0;
        (void) known_value(setting.value.id, &value);
        const uint64_t old = value;
        if (was.request.op == JobOp::kSetSetting) {
          value = static_cast<uint64_t>(std::strtoull(was.request.value, nullptr, 10));
          know_(setting.value.id, value);
          std::snprintf(result, sizeof(result), "{\"key\":\"%s\",\"old\":%u,\"new\":%u,\"verified\":true}",
                        was.request.key, static_cast<unsigned>(old), static_cast<unsigned>(value));
        } else {
          know_(setting.value.id, value);
          std::snprintf(result, sizeof(result), "{\"key\":\"%s\",\"value\":%u}", was.request.key,
                        static_cast<unsigned>(value));
        }
        break;
      }
      case JobOp::kRefresh: {
        static const char *const KEYS[] = {"EE_KP_BEEPS_VOL_LEVEL",      "EE_CHIME_SIGNAL_VOL_LEVEL",
                                           "EE_EXIT_ENTRY_BEEPS_VOL_LEVEL", "EE_CONFIRM_BEEPS_VOL_LEVEL",
                                           "EE_TROUBLE_BEEPS_VOL_LEVEL", "EE_VOICE_VOLUME_VOL_LEVEL",
                                           "EE_VOICE_OPTIONS",           "EE_SQUAWK_OPTION"};
        const vcore::Result<vcore::PanelMap> map = panel_map();
        unsigned read = 0;
        for (const char *key : KEYS) {
          const vcore::Result<vcore::MapSetting> setting =
              map.ok() ? map.value.by_key(key) : vcore::Result<vcore::MapSetting>(vcore::Status::kNoMap);
          if (!setting.ok())
            continue;
          uint64_t value = 0;
          if (!known_value(setting.value.id, &value))
            know_(setting.value.id, vcore::map_option_count(setting.value) > 0 ? vcore::map_option_value(setting.value, 0) : 0);
          read++;
        }
        std::snprintf(result, sizeof(result), "{\"scope\":\"%s\",\"settings_read\":%u}", was.request.key, read);
        break;
      }
      case JobOp::kEnrol:
        std::snprintf(result, sizeof(result), "{\"zone\":%d,\"complete\":true,\"restart_required\":true}",
                      static_cast<int>(was.request.number));
        break;
      case JobOp::kRemove:
        std::snprintf(result, sizeof(result), "{\"kind\":\"%s\",\"number\":%d,\"restart_required\":true}",
                      was.request.key, static_cast<int>(was.request.number));
        break;
    }
    table_->finish(was.id, error, result, now);
  }
}

void FakePanel::start_capture(uint8_t zone, uint8_t files, vcore::CaptureOrigin origin) {
  capture_counter_++;
  capture_id_ = 0x5A000000u | (capture_counter_ & 0xFFFFFFu);
  capture_zone_ = zone;
  capture_files_ = files == 0 ? 1 : files;
  capture_sent_ = 0;
  capture_origin_ = origin;
  capture_next_ = now_ + kFilePeriodMs;
  view_.capture_active = true;
  view_.capture_zone = zone;
}

void FakePanel::capture_step_(vcore::ms_t now) {
  if (!view_.capture_active || now < capture_next_)
    return;
  if (capture_sent_ < capture_files_) {
    const uint8_t index = static_cast<uint8_t>(capture_sent_ + 1);
    // A new file takes the slot that is not pinned and was used least recently.
    Slot *slot = &slots_[index % 2];
    if (slot->held && slot->pinned_until > now)
      slot = &slots_[(index + 1) % 2];
    *slot = Slot{true, capture_id_, index, capture_zone_, capture_origin_, 0, false};
    capture_sent_ = index;
    PanelEvent event;
    event.kind = PanelEventKind::kCaptureFile;
    event.capture_id = capture_id_;
    event.zone = capture_zone_;
    event.origin = capture_origin_;
    event.index = index;
    event.count = index > 1 ? capture_files_ : 0;  // the first header does not carry the count
    event.type = vcore::CaptureFileType::kImage;
    event.size = static_cast<uint32_t>(index % 2 == 1 ? VH_JPEG_0_LEN : VH_JPEG_1_LEN);
    event.last = index == capture_files_;
    push_(event);
    capture_next_ = now + kFilePeriodMs;
    return;
  }
  PanelEvent event;
  event.kind = PanelEventKind::kCaptureEnd;
  event.capture_id = capture_id_;
  event.zone = capture_zone_;
  event.origin = capture_origin_;
  event.files = capture_files_;
  event.lost = 0;
  event.reason = vcore::CaptureEnd::kLast;
  push_(event);
  view_.capture_active = false;
  view_.capture_zone = 0;
  if (view_.captures_queued > 0) {
    view_.captures_queued--;
    start_capture(capture_zone_, capture_files_, vcore::CaptureOrigin::kHa);
  }
}

size_t FakePanel::list(vcore::CaptureFile *out, size_t cap) const {
  size_t count = 0;
  for (const Slot &slot : slots_) {
    if (!slot.held || count >= cap)
      continue;
    vcore::CaptureFile &file = out[count++];
    file.capture_id = slot.capture_id;
    file.index = slot.index;
    file.zone = slot.zone;
    file.origin = slot.origin;
    file.type = vcore::CaptureFileType::kImage;
    file.size = static_cast<uint32_t>(slot.index % 2 == 1 ? VH_JPEG_0_LEN : VH_JPEG_1_LEN);
    file.data = slot.index % 2 == 1 ? VH_JPEG_0 : VH_JPEG_1;
  }
  return count;
}

bool FakePanel::pin(uint32_t capture_id, uint8_t index, vcore::ms_t until, vcore::CaptureFile *out) {
  for (Slot &slot : slots_) {
    if (!slot.held || slot.capture_id != capture_id || slot.index != index)
      continue;
    slot.pinned_until = until;
    out->capture_id = capture_id;
    out->index = index;
    out->zone = slot.zone;
    out->origin = slot.origin;
    out->type = vcore::CaptureFileType::kImage;
    out->size = static_cast<uint32_t>(index % 2 == 1 ? VH_JPEG_0_LEN : VH_JPEG_1_LEN);
    out->data = index % 2 == 1 ? VH_JPEG_0 : VH_JPEG_1;
    return true;
  }
  return false;
}

bool FakePanel::peek(uint32_t capture_id, uint8_t index, vcore::CaptureFile *out) const {
  for (const Slot &slot : slots_) {
    if (!slot.held || slot.capture_id != capture_id || slot.index != index)
      continue;
    const bool odd = index % 2 == 1;
    *out = vcore::CaptureFile{capture_id, index, slot.zone, slot.origin, vcore::CaptureFileType::kImage,
                              static_cast<uint32_t>(odd ? VH_JPEG_0_LEN : VH_JPEG_1_LEN), odd ? VH_JPEG_0 : VH_JPEG_1};
    return true;
  }
  return false;
}

void FakePanel::unpin(uint32_t capture_id, uint8_t index, bool complete) {
  for (Slot &slot : slots_) {
    if (slot.held && slot.capture_id == capture_id && slot.index == index) {
      slot.pinned_until = 0;
      slot.fetched = slot.fetched || complete;
    }
  }
}

bool FakePanel::start(uint32_t id, const JobRequest &request, JobTable &table) {
  if (job_.id != 0 || !view_.line_up)
    return false;
  table_ = &table;
  job_ = Job{id, request, now_ + job_ms_, now_};
  jobs_started_++;
  return true;
}

void FakePanel::cancel(uint32_t id) {
  if (job_.id == id)
    job_ = Job{};
}

uint8_t FakePanel::progress(uint32_t id) const {
  if (job_.id != id || job_ms_ == 0)
    return 0;
  const vcore::ms_t spent = now_ - job_.started;
  return static_cast<uint8_t>(spent >= job_ms_ ? 99 : spent * 100 / job_ms_);
}

vcore::Result<vcore::PanelMap> FakePanel::panel_map() const { return vcore::PanelMap::at(0); }

bool FakePanel::known_value(uint16_t setting_id, uint64_t *value) const {
  for (const Known &known : known_) {
    if (known.set && known.id == setting_id) {
      *value = known.value;
      return true;
    }
  }
  return false;
}

void FakePanel::know_(uint16_t id, uint64_t value) {
  for (Known &known : known_) {
    if (known.set && known.id == id) {
      known.value = value;
      return;
    }
  }
  for (Known &known : known_) {
    if (!known.set) {
      known = Known{true, id, value};
      return;
    }
  }
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_FAKE_PANEL
