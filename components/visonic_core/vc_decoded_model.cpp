// The PanelModel served from the Phase 3a decode (vc_decoded_model.h).
#include "vc_decoded_model.h"

#include "vc_line.h"
#include "vc_master.h"

namespace vcore {

static_assert(static_cast<int>(TroubleKind::kTelephone) == static_cast<int>(TroubleType::kTelephone) &&
                  static_cast<int>(TroubleKind::kGeneral) == static_cast<int>(TroubleType::kGeneral) &&
                  static_cast<int>(TroubleKind::kCommunication) == static_cast<int>(TroubleType::kCommunication) &&
                  static_cast<int>(TroubleKind::kBattery) == static_cast<int>(TroubleType::kBattery) &&
                  static_cast<int>(TroubleKind::kPower) == static_cast<int>(TroubleType::kPower) &&
                  static_cast<int>(TroubleKind::kJamming) == static_cast<int>(TroubleType::kJamming),
              "TroubleKind mirrors TroubleType");

namespace {

PanelWord word_of_status(PartitionStatus status, bool siren) {
  if (siren)
    return PanelWord::kTriggered;
  switch (status) {
    case PartitionStatus::kDisarmed:
      return PanelWord::kDisarmed;
    case PartitionStatus::kArmingHome:
      return PanelWord::kArmingHome;
    case PartitionStatus::kArmingAway:
      return PanelWord::kArmingAway;
    case PartitionStatus::kEntryDelay:
      return PanelWord::kEntryDelay;
    case PartitionStatus::kEntryDelayInstant:
      return PanelWord::kEntryDelayInstant;
    case PartitionStatus::kArmedHome:
      return PanelWord::kArmedHome;
    case PartitionStatus::kArmedAway:
      return PanelWord::kArmedAway;
    case PartitionStatus::kArmedHomeInstant:
      return PanelWord::kArmedHomeInstant;
    case PartitionStatus::kArmedAwayInstant:
      return PanelWord::kArmedAwayInstant;
    case PartitionStatus::kUserTest:
      return PanelWord::kUserTest;
    case PartitionStatus::kDownloading:
      return PanelWord::kDownloading;
    case PartitionStatus::kInstaller:
      return PanelWord::kInstaller;
    case PartitionStatus::kUnknown:
      return PanelWord::kUnknown;
  }
  return PanelWord::kUnknown;
}

PanelWord word_of(const PanelState &s) { return word_of_status(s.status(), s.partition().siren); }

AlarmKind alarm_of(const PartitionState &p) {
  if (p.intruder)
    return AlarmKind::kIntruder;
  switch (p.alarm) {
    case AlarmType::kPanic:
      return AlarmKind::kPanic;
    case AlarmType::kFire:
      return AlarmKind::kFire;
    case AlarmType::kEmergency:
      return AlarmKind::kEmergency;
    case AlarmType::kGas:
      return AlarmKind::kGas;
    case AlarmType::kFlood:
      return AlarmKind::kFlood;
    case AlarmType::kNone:
      return AlarmKind::kNone;
  }
  return AlarmKind::kNone;
}

PanelMode mode_of(MasterMode mode, bool up, bool observer) {
  if (observer)
    return PanelMode::kObserver;
  if (!up)
    return PanelMode::kProblem;
  switch (mode) {
    case MasterMode::kDownload:
      return PanelMode::kDownload;
    case MasterMode::kPowerlink:
      return PanelMode::kPowerlink;
    case MasterMode::kStandardPlus:
      return PanelMode::kStandardPlus;
    case MasterMode::kStandard:
      return PanelMode::kStandard;
    case MasterMode::kStopped:
      return PanelMode::kProblem;
    case MasterMode::kPaused:
    case MasterMode::kStarting:
      return PanelMode::kStarting;
  }
  return PanelMode::kStarting;
}

}  // namespace

SensorKind sensor_kind_of(uint8_t device_type) {
  switch (device_type) {
    case 0x01: case 0x03: case 0x06: case 0x07: case 0x08: case 0x0C: case 0x0F:
      return SensorKind::kMotion;
    case 0x04: case 0x0A:
      return SensorKind::kCamera;
    case 0x05:
      return SensorKind::kSound;
    case 0x0B:
      return SensorKind::kGlassBreak;
    case 0x15: case 0x16: case 0x18: case 0x1E:
      return SensorKind::kSmoke;
    case 0x19: case 0x1C:
      return SensorKind::kFlood;
    case 0x1A:
      return SensorKind::kTemperature;
    case 0x29: case 0x2A: case 0x2C: case 0x2D: case 0xFA:
      return SensorKind::kMagnet;
    case 0x35:
      return SensorKind::kShockContact;
    case 0xFE:
      return SensorKind::kWired;
    default:
      return SensorKind::kUnknown;
  }
}

void DecodedPanelModel::refresh(ms_t now) {
  const PartitionState &p = state_.partition();
  PanelView v = view_;
  v.line_up = state_.up() && state_.state_known();
  v.have_frame = state_.frame_known();
  v.last_frame_ms = state_.frame_at();
  v.word = word_of(state_);
  v.own_session = line_ != nullptr && (line_->session_held() || line_->master_download_held());
  v.siren = p.siren;
  v.ready_known = state_.state_known();
  v.ready = p.ready;
  v.alarm = alarm_of(p);
  v.mode = mode_of(state_.mode(), state_.up(), observer_);
  v.trouble_known = state_.state_known();
  v.trouble = state_.trouble() != TroubleType::kNone;
  v.trouble_kind = static_cast<TroubleKind>(state_.trouble());
  v.trouble_sources = static_cast<uint8_t>((p.trouble != TroubleType::kNone ? kTroubleFromEvent : 0) |
                                           (p.general_trouble ? kTroubleFromStatusFlag : 0) |
                                           (p.battery_trouble ? kTroubleFromPanelBattery : 0) |
                                           (p.communication_trouble ? kTroubleFromPanelComm : 0));
  v.startup_download_done = decoder_.eprom_done();
  {
    const PanelDecoder::TriggerDiag &d = decoder_.trigger_diag();
    v.trig_bits = d.bits;
    v.trig_prev_bits = d.prev_bits;
    v.trig_len = d.len;
    v.trig_bitmap_frames = d.bitmap_frames;
    v.trig_zone_events = d.zone_events;
    v.trig_last_events = d.last_events;
    v.trig_rec_n = d.rec_n <= 8 ? d.rec_n : 8;
    for (uint8_t r = 0; r < v.trig_rec_n; r++) {
      v.trig_rec_zone[r] = d.rec_zone[r];
      v.trig_rec_code[r] = d.rec_code[r];
      v.trig_rec_prev[r] = d.rec_prev[r];
      v.trig_rec_stamp[r] = d.rec_stamp[r];
    }
    v.trig_rec_local_now = d.rec_local_now;
  }
  v.zone_list_read = decoder_.eprom_done();
  v.disarmed_idle_fresh = state_.state_known() && now - state_.state_at() <= kStateFreshMs && p.status == PartitionStatus::kDisarmed &&
                          !p.siren && p.alarm == AlarmType::kNone;
  if (master_ != nullptr) {
    // Phase 3b. Before the running decode has a state, the boot's own read is the panel's
    // state (boot-recovery.md B4): Home Assistant sees it from the first decoded frame.
    if (!state_.state_known() && state_.s3_known()) {
      v.word = word_of_status(state_.s3_status(), false);
      v.line_up = state_.up();
    }
    const bool idle = state_.s3_known() && state_.s3_disarmed_idle();
    v.disarmed_idle_fresh = idle && now - state_.s3_at() <= kStateFreshMs;
    v.disarmed_idle_stale = idle && !v.disarmed_idle_fresh;
    v.limited_decided = master_->limited_decided();
    v.clock_ok = master_->time_known();
    v.clock_writes = master_->stats().time_writes;
    v.clock_write_failed = master_->time_write_failed();
    v.limited = master_->limited_reason();
    v.code_mismatch = master_->code_mismatch();
    v.code_doubt = master_->code_doubt();
    v.panel_allows_bypass = decoder_.panel_bypass_allowed();
    v.boot_no_login = master_->limited_decided() && !decoder_.eprom_done();
    v.start_failed = master_->limited_reason() == LimitedReason::kDenied || master_->limited_reason() == LimitedReason::kDownloadFailed;
    v.store_reset = master_->store_reset();
    v.hold = master_->parked() ? LineHold::kParked : master_->download_mode() ? LineHold::kMasterDownload : LineHold::kNone;
    v.quiet_frozen = master_->in_restart_wait() || master_->parked();
    v.restart_wait = master_->in_restart_wait();
    // The wait's frames keep the state fresh (boot-recovery.md row R8), but the wait is not
    // safe for anything that needs a positively disarmed panel: line_up stays false and the
    // command freshness window is closed, as before frames were read there.
    if (v.restart_wait) {
      v.disarmed_idle_fresh = false;
      v.disarmed_idle_stale = false;
    }
  }
  view_ = v;
  if (decoder_.eprom_done()) {
    for (unsigned z = 1; z <= kZoneSlots; z++)
      list_.slot[z - 1] = static_cast<uint8_t>(state_.zone(z) != nullptr ? ZoneShape::kUnknown : ZoneShape::kNotEnrolled);
  }
}

ZoneView DecodedPanelModel::zone(unsigned number) const {
  ZoneView out;
  const ZoneState *z = state_.zone(number);
  if (z == nullptr)
    return out;
  out.known = z->open != Tri::kNone;
  out.open = z->open == Tri::kTrue;
  out.bypassed = z->bypass;
  out.tamper = z->tamper;
  out.battery_low = z->low_battery;
  out.missing = z->missing == Tri::kTrue;
  out.inactive = z->inactive == Tri::kTrue;
  out.one_way = z->one_way == Tri::kTrue;
  out.trouble = out.missing || out.inactive;
  // The zone list keeps kUnknown for every enrolled zone: a shape there would take entities away
  // from a Home Assistant that has them.
  out.sensor = sensor_kind_of(z->device_type);
  return out;
}

void DecodedPanelModel::push(const PanelEvent &event) {
  if (count_ == kQueue) {
    head_ = (head_ + 1) % kQueue;
    count_--;
    dropped_++;
  }
  queue_[(head_ + count_) % kQueue] = event;
  count_++;
}

void DecodedPanelModel::note_cloud_command(Command command, uint8_t zone) {
  PanelEvent e;
  e.kind = PanelEventKind::kCloudCommand;
  e.event_code = static_cast<uint8_t>(command);
  e.zone = zone;
  e.origin = CaptureOrigin::kCloud;
  push(e);
}

void DecodedPanelModel::take(const DecodeEvent &event) {
  PanelEvent out;
  switch (event.kind) {
    case DecodeEventKind::kPanelUpdate:
      out.kind = PanelEventKind::kPanelEvent;
      out.event_code = static_cast<uint8_t>(event.code);
      out.name_code = static_cast<uint8_t>(event.name);
      out.zone = event.name >= 1 && event.name <= 64 ? static_cast<uint8_t>(event.name) : 0;
      out.name_kind = out.zone != 0 ? 'Z' : 'S';
      push(out);
      return;
    case DecodeEventKind::kZoneChange:
      if (event.cond == ZoneCond::kTrigger) {
        out.kind = PanelEventKind::kZoneTrigger;
        out.zone = event.zone;
        push(out);
      } else if (event.cond == ZoneCond::kCamera) {
        CaptureName name;
        const bool named = namer_ != nullptr && namer_->take_name(event.zone, &name);
        if (named && name.resend) {
          resent_since_end_ = true;
          return;
        }
        resent_since_end_ = false;
        const ZoneState *z = state_.zone(event.zone);
        if (capture_files_ == 0)
          capture_id_++;
        out.kind = PanelEventKind::kCaptureFile;
        out.zone = event.zone;
        out.capture_id = capture_id_;
        out.index = ++capture_files_;
        out.type = z != nullptr && z->image_audio ? CaptureFileType::kAudio : CaptureFileType::kImage;
        out.size = z != nullptr ? z->image_len : 0;
        if (named) {
          capture_id_ = name.capture_id;
          out.capture_id = name.capture_id;
          out.index = name.index;
          out.count = name.count;
          out.origin = name.origin;
          out.last = name.last;
        }
        push(out);
      }
      return;
    case DecodeEventKind::kImageUpdate:
      if (event.finished) {
        if (capture_files_ == 0 && resent_since_end_)
          return;  // the last file again, after the capture ended with it
        out.kind = PanelEventKind::kCaptureEnd;
        out.zone = event.zone;
        out.capture_id = capture_id_;
        out.files = capture_files_;
        out.reason = CaptureEnd::kLast;
        capture_files_ = 0;
        push(out);
      }
      return;
    case DecodeEventKind::kDownloadSuccess:
      out.kind = PanelEventKind::kZoneList;
      push(out);
      return;
    case DecodeEventKind::kStartupSuccess:
    case DecodeEventKind::kDownloadTimeout:
    case DecodeEventKind::kWatchdogTimeout:
    case DecodeEventKind::kPinRejected:
    case DecodeEventKind::kZoneCreated:
    case DecodeEventKind::kZoneRemoved:
    case DecodeEventKind::kProblem:
    case DecodeEventKind::kBaudSaved:
      return;  // shown through view() and zone(), not as surface events
  }
}

bool DecodedPanelModel::next_event(PanelEvent &out) {
  if (count_ == 0)
    return false;
  out = queue_[head_];
  head_ = (head_ + 1) % kQueue;
  count_--;
  return true;
}

Ticket DecodedPanelModel::submit(const CommandRequest &request, CommandDone done, Outcome *refused) {
  if (master_ != nullptr)
    return master_->submit_command(request, done, refused);  // Phase 3b: the master takes it, with its origin (S7)
  if (refused != nullptr)
    *refused = Outcome::kNotReady;  // Phase 3a writes nothing; the master of 3b takes commands
  return 0;
}

bool DecodedPanelModel::request_state(ms_t now) {
  if (master_ == nullptr)
    return false;
  master_->request_state(now);
  return true;
}

}  // namespace vcore
