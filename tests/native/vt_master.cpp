// The Phase 3b master behind the trace walker (vt_master.h).
#include "vt_master.h"

#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace vt {

namespace {

vcore::ms_t ms(us_t us) { return static_cast<vcore::ms_t>((us + 999) / 1000); }

bool put(char *out, size_t cap, const char *text) {
  const int n = std::snprintf(out, cap, "%s", text);
  return n >= 0 && static_cast<size_t>(n) < cap;
}
bool put_bool(char *out, size_t cap, bool value) { return put(out, cap, value ? "true" : "false"); }
bool put_int(char *out, size_t cap, long value) {
  const int n = std::snprintf(out, cap, "%ld", value);
  return n >= 0 && static_cast<size_t>(n) < cap;
}
const char *tri(vcore::Tri value) { return value == vcore::Tri::kNone ? "none" : value == vcore::Tri::kTrue ? "true" : "false"; }

bool command_of(const char *cmd, vcore::Command *out) {
  struct Row {
    const char *name;
    vcore::Command command;
  };
  static const Row kRows[] = {
      {"arm_away", vcore::Command::kArmAway},
      {"arm_home", vcore::Command::kArmHome},
      {"arm_away_instant", vcore::Command::kArmAwayInstant},
      {"arm_home_instant", vcore::Command::kArmHomeInstant},
      {"disarm", vcore::Command::kDisarm},
      {"mute", vcore::Command::kMute},
      {"panic", vcore::Command::kPanic},
      {"trigger", vcore::Command::kSiren},
      {"bypass", vcore::Command::kBypassOn},
      {"image", vcore::Command::kCaptureRequest},
  };
  for (const Row &row : kRows) {
    if (std::strcmp(cmd, row.name) == 0) {
      *out = row.command;
      return true;
    }
  }
  return false;
}

}  // namespace

MasterSubject::MasterSubject(TraceSerial &serial) : serial_(serial) { (void) vcore::mark_first_boot(store_); }

MasterSubject::~MasterSubject() {
  if (core_ != nullptr)
    core_->~Core();
}

void MasterSubject::start(us_t now, uint32_t saved_baud, bool download_code_given) {
  // A boot: a new Core over the same store.
  if (core_ != nullptr)
    core_->~Core();
  clock_.now = ms(now);
  core_ = new (core_mem_) vcore::Core(vcore::Ports{clock_, random_, store_, log_, serial_, https_, tcp_});
  vcore::PanelLink &link = core_->link();
  link.feed_model = false;
  if (replay_settings)
    link.line.set_grant_state_age(vcore::kStateStaleMs);
  vcore::MasterConfig cfg;
  cfg.have_download_code = download_code_given;
  cfg.download_code[0] = download_code[0];
  cfg.download_code[1] = download_code[1];
  cfg.have_user_code = true;
  cfg.user_code[0] = user_code[0];
  cfg.user_code[1] = user_code[1];
  cfg.boot_state_reads = !replay_settings;
  // The store's baud record is what the trace says the oracle had saved.
  (void) vcore::save(store_, vcore::BaudRecord::of(saved_baud));
  down_ = false;
  link.attach_master(cfg, ms(now));
}

void MasterSubject::stop(us_t now) {
  remember();
  if (core_ == nullptr)
    return;
  core_->link().master.stop(ms(now));
  down_ = true;
}

const char *MasterSubject::command(us_t now, const char *cmd, const char *args, CommandOrigin origin, bool allowed) {
  if (core_ == nullptr)
    return "FAIL_PANEL_NO_CONNECTION";
  vcore::CommandRequest request;
  if (!command_of(cmd, &request.command))
    return nullptr;
  request.origin = origin == CommandOrigin::kCloud ? vcore::Origin::kCloud : vcore::Origin::kHaAction;
  int a = 0, b = 0;
  char word[16] = "";
  if (request.command == vcore::Command::kBypassOn) {
    if (std::sscanf(args, "%d %15s", &a, word) == 2) {
      request.zone = static_cast<uint8_t>(a);
      if (std::strcmp(word, "False") == 0)
        request.command = vcore::Command::kBypassOff;
    }
  } else if (request.command == vcore::Command::kCaptureRequest) {
    if (std::sscanf(args, "%d %d", &a, &b) == 2) {
      request.zone = static_cast<uint8_t>(a);
      // The client's count of pictures: min(int(duration / 0.6) + 2, 10), or 1 (cvc:62-65).
      const int count = b > 0 ? (b * 10 / 6 + 2 < 10 ? b * 10 / 6 + 2 : 10) : 1;
      request.frames = static_cast<uint8_t>(count);
    }
  }
  // The gate is the command desk's (S1, S7): with this command's flag off it never reaches
  // the master.
  vcore::CommandFlags flags;
  flags.ha_arm = flags.ha_disarm = flags.ha_bypass = flags.ha_mute = flags.ha_panic = flags.ha_siren = flags.ha_capture = true;
  flags.cloud_arm = flags.cloud_mute = true;
  if (!allowed && fault != MasterFault::kNoGate) {
    switch (request.command) {
      case vcore::Command::kArmHome:
      case vcore::Command::kArmAway:
      case vcore::Command::kArmHomeInstant:
      case vcore::Command::kArmAwayInstant:
        flags.ha_arm = flags.cloud_arm = false;
        break;
      case vcore::Command::kDisarm:
        flags.ha_disarm = flags.cloud_arm = false;
        break;
      case vcore::Command::kMute:
        flags.ha_mute = flags.cloud_mute = false;
        break;
      case vcore::Command::kPanic:
        flags.ha_panic = false;
        break;
      case vcore::Command::kSiren:
        flags.ha_siren = false;
        break;
      case vcore::Command::kBypassOn:
      case vcore::Command::kBypassOff:
        flags.ha_bypass = false;
        break;
      case vcore::Command::kCaptureRequest:
        flags.ha_capture = false;
        break;
    }
    vcore::PanelView view;
    view.line_up = true;
    view.word = vcore::PanelWord::kDisarmed;
    if (vcore::judge_command(request, flags, view) == vcore::Outcome::kGateOff)
      return kGateOff;
  }
  const vcore::MasterResult r = core_->link().master.command(request.command, request.origin, request.zone, request.frames, ms(now));
  // The command is written in the same pass, as pyvisonic's despatcher does.
  core_->tick(ms(now));
  std::snprintf(result_, sizeof(result_), "%s", vcore::master_result_name(r));
  return result_;
}

void MasterSubject::on_frame(us_t now, vcore::ByteView bytes) {
  if (core_ == nullptr)
    return;
  for (size_t at = 0; at < bytes.size; at += 128)
    core_->on_bytes(vcore::Dir::kFromPanel, vcore::ByteView(bytes.data + at, bytes.size - at < 128 ? bytes.size - at : 128), ms(now));
  // Received frames are handled before timers in the same pass (G0 section 2).
  core_->tick(ms(now));
  if (fault == MasterFault::kEarlyState) {
    vcore::PanelState &st = core_->link().state;
    if (!st.state_known() && st.s3_known()) {
      st.partition_rw().status = st.s3_status();
      st.stamp_state(ms(now));
      st.touch();
    }
  }
  remember();
}

void MasterSubject::tick(us_t now) {
  if (core_ == nullptr)
    return;
  clock_.now = ms(now);
  core_->tick(ms(now));
  remember();
}

bool MasterSubject::next_wake(us_t *out) {
  if (core_ == nullptr)
    return false;
  vcore::ms_t at = 0;
  if (!core_->next_wake(&at))
    return false;
  *out = static_cast<us_t>(at) * 1000;
  return true;
}

void MasterSubject::remember() {
  if (core_ == nullptr)
    return;
  const vcore::PanelState &s = core_->link().state;
  for (size_t i = 0; i < vcore::kPanelZones; i++) {
    const vcore::ZoneState *z = s.zone(i + 1);
    if (z == nullptr)
      continue;
    shown_[i] = *z;
    ever_[i] = true;
  }
}

bool MasterSubject::state(const char *kind, int zone, const char *key, char *out, size_t cap) {
  if (core_ == nullptr) {
    // Not started yet: the master is down.
    if (std::strcmp(kind, "master") != 0)
      return false;
    if (std::strcmp(key, "master") == 0)
      return put(out, cap, "down");
    if (std::strcmp(key, "mode") == 0)
      return put(out, cap, "NONE");
    if (std::strcmp(key, "ha_state") == 0)
      return put(out, cap, "unavailable");
    return false;
  }
  const vcore::PanelState &s = core_->link().state;
  if (std::strcmp(kind, "master") == 0) {
    const vcore::PartitionState &p = s.partition();
    if (std::strcmp(key, "master") == 0)
      return put(out, cap, s.up() && !down_ ? "up" : "down");
    if (std::strcmp(key, "mode") == 0)
      return put(out, cap, s.up() && !down_ ? vcore::master_mode_name(s.mode()) : "NONE");
    if (std::strcmp(key, "ha_state") == 0)
      return put(out, cap, s.up() && !down_ ? vcore::ha_state_name(s.ha_state()) : "unavailable");
    if (!s.up() || down_)
      return false;
    if (std::strcmp(key, "p0_state") == 0)
      return put(out, cap, vcore::partition_status_name(p.status));
    if (std::strcmp(key, "p0_ready") == 0)
      return put_bool(out, cap, p.ready);
    if (std::strcmp(key, "p0_memory") == 0)
      return put_bool(out, cap, p.memory);
    if (std::strcmp(key, "p0_bypass") == 0)
      return put_bool(out, cap, p.bypass);
    if (std::strcmp(key, "p0_siren") == 0)
      return put_bool(out, cap, p.siren);
    if (std::strcmp(key, "p0_siren_zone") == 0)
      return put_int(out, cap, p.siren_zone);
    if (std::strcmp(key, "p0_alarm") == 0)
      return put(out, cap, vcore::alarm_type_name(p.alarm));
    if (std::strcmp(key, "p0_intruder") == 0)
      return put_bool(out, cap, p.intruder);
    if (std::strcmp(key, "p0_trouble") == 0)
      return put(out, cap, vcore::trouble_type_name(s.trouble()));
    if (std::strcmp(key, "p0_tamper") == 0)
      return put_bool(out, cap, p.tamper);
    if (std::strcmp(key, "p0_battery") == 0)
      return put_bool(out, cap, p.battery_trouble);
    if (std::strcmp(key, "zones") == 0)
      return put_int(out, cap, static_cast<long>(s.zone_count()));
    if (std::strcmp(key, "started") == 0)
      return put_bool(out, cap, core_->link().master.startup_success());
    return false;
  }
  if (zone < 1 || zone > static_cast<int>(vcore::kPanelZones))
    return false;
  const size_t i = static_cast<size_t>(zone - 1);
  const vcore::ZoneState *live = s.zone(static_cast<size_t>(zone));
  if (std::strcmp(key, "gone") == 0)
    return live == nullptr && ever_[i] ? put(out, cap, "true") : false;
  const vcore::ZoneState *z = live != nullptr ? live : ever_[i] ? &shown_[i] : nullptr;
  if (z == nullptr)
    return false;
  if (std::strcmp(key, "open") == 0)
    return put(out, cap, tri(z->open));
  if (std::strcmp(key, "bypass") == 0)
    return put_bool(out, cap, z->bypass);
  if (std::strcmp(key, "tamper") == 0)
    return put_bool(out, cap, z->tamper);
  if (std::strcmp(key, "lowbatt") == 0)
    return put_bool(out, cap, z->low_battery);
  if (std::strcmp(key, "trig") == 0)
    return put_int(out, cap, z->triggered);
  if (std::strcmp(key, "enrolled") == 0)
    return put_bool(out, cap, z->enrolled);
  if (!z->has_image)
    return false;
  if (std::strcmp(key, "img_len") == 0)
    return put_int(out, cap, z->image_len);
  if (std::strcmp(key, "img_audio") == 0)
    return put_bool(out, cap, z->image_audio);
  if (std::strcmp(key, "img_sha") == 0) {
    if (cap < 17)
      return false;
    for (size_t k = 0; k < 8; k++)
      std::snprintf(out + 2 * k, 3, "%02x", z->image_sha[k]);
    return true;
  }
  return false;
}

bool MasterSubject::next_event(char *out, size_t cap) {
  if (core_ == nullptr)
    return false;
  vcore::PanelLink &link = core_->link();
  vcore::DecodeEvent ev;
  if (!link.state.next_event(&ev))
    return false;
  link.model.take(ev);
  int n = 0;
  switch (ev.kind) {
    case vcore::DecodeEventKind::kPanelUpdate:
      n = std::snprintf(out, cap, "cond=PANEL_UPDATE d_event=%d d_name=%d ev=panel_change", ev.code, ev.name);
      break;
    case vcore::DecodeEventKind::kStartupSuccess:
      n = std::snprintf(out, cap, "cond=STARTUP_SUCCESS ev=panel_change");
      break;
    case vcore::DecodeEventKind::kDownloadSuccess:
      n = std::snprintf(out, cap, "cond=DOWNLOAD_SUCCESS ev=panel_change");
      break;
    case vcore::DecodeEventKind::kDownloadTimeout:
      n = std::snprintf(out, cap, "cond=DOWNLOAD_TIMEOUT ev=panel_change");
      break;
    case vcore::DecodeEventKind::kWatchdogTimeout:
      n = std::snprintf(out, cap, "cond=WATCHDOG_TIMEOUT_RETRYING ev=panel_change");
      break;
    case vcore::DecodeEventKind::kPinRejected:
      n = std::snprintf(out, cap, "cond=PIN_REJECTED ev=panel_change");
      break;
    case vcore::DecodeEventKind::kImageUpdate:
      if (ev.zone_known)
        n = std::snprintf(out, cap, "cond=IMAGE_UPDATE d_finished=%s d_state=%s d_zone=%u ev=panel_change", ev.finished ? "true" : "false",
                          vcore::image_state_name(ev.image), static_cast<unsigned>(ev.zone));
      else
        n = std::snprintf(out, cap, "cond=IMAGE_UPDATE d_finished=%s d_state=%s ev=panel_change", ev.finished ? "true" : "false",
                          vcore::image_state_name(ev.image));
      break;
    case vcore::DecodeEventKind::kZoneCreated:
      n = std::snprintf(out, cap, "create=true ev=sensor zone=%u", static_cast<unsigned>(ev.zone));
      break;
    case vcore::DecodeEventKind::kZoneRemoved:
      n = std::snprintf(out, cap, "create=false ev=sensor zone=%u", static_cast<unsigned>(ev.zone));
      break;
    case vcore::DecodeEventKind::kZoneChange:
      n = std::snprintf(out, cap, "cond=%s ev=sensor_change zone=%u", vcore::zone_cond_name(ev.cond), static_cast<unsigned>(ev.zone));
      break;
    case vcore::DecodeEventKind::kProblem:
      n = std::snprintf(out, cap, "ev=problem termination=%s", vcore::link_problem_name(ev.problem));
      break;
    case vcore::DecodeEventKind::kBaudSaved:
      n = std::snprintf(out, cap, "baud=%u ev=baud_saved", static_cast<unsigned>(ev.baud));
      break;
  }
  return n > 0 && static_cast<size_t>(n) < cap;
}

}  // namespace vt

#endif  // !VT_BAREMETAL
