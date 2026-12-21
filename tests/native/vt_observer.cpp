// The Phase 3a observer behind the trace walker (vt_observer.h).
#include "vt_observer.h"

#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstring>

namespace vt {

namespace {

vcore::ms_t ms(us_t us) { return static_cast<vcore::ms_t>(us / 1000); }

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

}  // namespace

void ObserverSubject::start(us_t now, uint32_t saved_baud, bool download_code_given) {
  (void) download_code_given;
  tap_.start(ms(now), saved_baud);
  std::memset(first_have_, 0, sizeof(first_have_));
}

void ObserverSubject::stop(us_t now) {
  remember();
  tap_.stop(ms(now));
}

void ObserverSubject::on_frame(us_t now, vcore::ByteView bytes) {
  tap_.on_bytes(vcore::Dir::kFromPanel, bytes, ms(now));
  remember();
}

void ObserverSubject::on_master_frame(us_t now, vcore::ByteView bytes) {
  tap_.on_bytes(vcore::Dir::kToPanel, bytes, ms(now));
#if !VCORE_OBSERVER
  if (fault == ObserverFault::kWrites)
    (void) serial_.transmit(bytes);
#endif
  remember();
}

void ObserverSubject::tick(us_t now) {
  tap_.tick(ms(now));
  remember();
}

bool ObserverSubject::next_wake(us_t *out) {
  vcore::ms_t at = 0;
  if (!tap_.next_wake(&at))
    return false;
  // The core counts whole milliseconds; the trace counts microseconds. A timer of the core is
  // due at the last microsecond of its millisecond, so that it is never early.
  *out = static_cast<us_t>(at) * 1000 + 999;
  return true;
}

void ObserverSubject::remember() {
  for (size_t i = 0; i < vcore::kPanelZones; i++) {
    const vcore::ZoneState *z = state_.zone(i + 1);
    if (z == nullptr)
      continue;
    shown_[i] = *z;
    ever_[i] = true;
    if (z->has_image && !first_have_[i]) {
      std::memcpy(first_sha_[i], z->image_sha, sizeof(first_sha_[i]));
      first_have_[i] = true;
    }
  }
}

bool ObserverSubject::state(const char *kind, int zone, const char *key, char *out, size_t cap) {
  const vcore::PanelState &s = state_;
  if (std::strcmp(kind, "master") == 0) {
    const vcore::PartitionState &p = s.partition();
    if (std::strcmp(key, "master") == 0)
      return put(out, cap, s.up() ? "up" : "down");
    if (std::strcmp(key, "ha_state") == 0)
      return put(out, cap, vcore::ha_state_name(s.ha_state()));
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
    return false;  // mode, started, connected, baud: the tapped master's, not shown by an observer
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
    const uint8_t *sha = fault == ObserverFault::kStaleImage && first_have_[i] ? first_sha_[i] : z->image_sha;
    if (cap < 17)
      return false;
    for (size_t k = 0; k < 8; k++)
      std::snprintf(out + 2 * k, 3, "%02x", sha[k]);
    return true;
  }
  return false;
}

bool ObserverSubject::next_event(char *out, size_t cap) {
  vcore::DecodeEvent ev;
  if (!state_.next_event(&ev))
    return false;
  model_.take(ev);
  model_.refresh(ev.at);
  if (fault == ObserverFault::kNoEvents) {
    while (state_.next_event(&ev)) {
    }
    return false;
  }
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
