#include "vh_dump.h"

#include <cstring>

#include "esphome/components/visonic_core/vc_cfg_engine.h"
#include "esphome/components/visonic_core/vc_cloud_side.h"
#include "esphome/components/visonic_core/vc_log.h"
#include "esphome/components/visonic_core/vc_map.h"
#include "esphome/components/visonic_core/vc_panel_link.h"
#include "esphome/components/visonic_core/vc_panel_msg.h"

#include "vh_capture.h"
#include "vh_surface.h"
#include "vh_text.h"

namespace esphome::visonic {

namespace {

// Bytes of panel memory in one EPROM line: a 3F of this many data bytes renders well under
// kDumpLineMax (23 bytes, three characters each, and the line's own words).
constexpr uint16_t kEpromLineBytes = 16;
// A build-time string goes out in pieces of this many characters, one line each.
constexpr size_t kTextPiece = 96;

// One line. It takes fixed words, numbers, booleans, filtered build strings and redacted
// frames. There is no function here that copies a run-time string as it is.
class Line {
 public:
  void word(const char *fixed) {
    while (fixed != nullptr && *fixed != '\0')
      put(*fixed++);
  }
  void num(uint64_t value) {
    char digits[24];
    size_t count = 0;
    do {
      digits[count++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value != 0);
    while (count > 0)
      put(digits[--count]);
  }
  void flag(bool value) { word(value ? "true" : "false"); }
  void hex8(uint8_t value) {
    static const char kDigits[] = "0123456789abcdef";
    put(kDigits[value >> 4]);
    put(kDigits[value & 0x0F]);
  }
  // A build-time string, `len` characters from `from`. Anything outside the safe set is '?'.
  void built(const char *text, size_t from, size_t len) {
    if (text == nullptr)
      return;
    const size_t total = std::strlen(text);
    for (size_t i = from; i < total && i < from + len; i++) {
      const char c = text[i];
      const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '+' || c == '=' || c == '-' || c == ' ';
      put(safe ? c : '?');
    }
  }
  // A line's worth only (kMaxText would put 900 bytes on the loop task's stack): a frame
  // whose text fills the buffer may have been cut, so the line is left out.
  void frame(const vcore::RedactedFrame &f) {
    char text[kDumpLineMax];
    const size_t n = f.render(text, sizeof(text));
    if (n + 1 >= sizeof(text))
      over_ = true;
    for (size_t i = 0; i < n && !over_; i++)
      put(text[i]);
  }
  void kv(const char *key, uint64_t value) {
    word(key);
    word(": ");
    num(value);
  }
  void kb(const char *key, bool value) {
    word(key);
    word(": ");
    flag(value);
  }
  void kw(const char *key, const char *fixed) {
    word(key);
    word(": ");
    word(fixed);
  }
  // A line that overflowed is not sent cut: it becomes a fixed word.
  size_t finish(char *out) {
    if (over_) {
      len_ = 0;
      over_ = false;
      word("<line too long, left out>");
    }
    std::memcpy(out, buf_, len_);
    out[len_] = '\n';
    return len_ + 1;
  }

 private:
  void put(char c) {
    if (len_ + 1 < kDumpLineMax)
      buf_[len_++] = c;
    else
      over_ = true;
  }
  char buf_[kDumpLineMax] = {};
  size_t len_ = 0;
  bool over_ = false;
};

enum Section : uint8_t {
  kHeader = 0,
  kBuild,
  kDevice,
  kPanel,
  kLine,
  kCloud,
  kConfig,
  kEndpoint,
  kZones,
  kEprom,
  kFrames,
  kEnd,
  kSections,
};

const char *const kSectionTitle[kSections] = {
    nullptr,  "[build]", "[device]", "[panel]",  "[line]", "[cloud]", "[config]",
    "[endpoint]", "[zones]", "[eprom]", "[frames]", nullptr,
};

// ---------------------------------------------------------------- the sections
// Each renders line `item` (from 0) of its section: kShown, kSkip (no line for this item),
// or kEndOf past its end.
enum R : int8_t { kEndOf = -1, kSkip = 0, kShown = 1 };

R header(uint16_t item, Line &l) {
  switch (item) {
    case 0:
      l.word("# visonic-esphome debug dump. Redacted on the device; read it through before you attach it.");
      return kShown;
    case 1:
      l.word("# Left out: codes, phone numbers, account numbers, keys, names, Wi-Fi details, the token.");
      return kShown;
    case 2:
      l.word("format: 1");
      return kShown;
    default:
      return kEndOf;
  }
}

// What Apple Home or the board's own page may do (gate G-N26), as one line.
R direct(const char *key, const vcore::CommandFlags::Direct &f, Line &l) {
  l.word(key);
  l.word(":");
  const struct {
    bool on;
    const char *name;
  } all[] = {{f.arm, " arm"}, {f.disarm, " disarm"}, {f.bypass, " bypass"}, {f.mute, " mute"}, {f.capture, " capture_request"}};
  bool any = false;
  for (const auto &one : all) {
    if (one.on)
      l.word(one.name);
    any = any || one.on;
  }
  if (!any)
    l.word(" nothing");
  return kShown;
}

R build(const DumpParts &p, uint16_t item, Line &l) {
  if (item == 0) {
    l.word("version: ");
    l.built(p.version != nullptr ? p.version : "unknown", 0, 64);
    return kShown;
  }
  if (item == 1) {
    l.word("esphome: ");
    l.built(p.esphome_version != nullptr ? p.esphome_version : "unknown", 0, 32);
    return kShown;
  }
  const uint16_t c = p.cloud;
  const vcore::CommandFlags f = p.flags != nullptr ? *p.flags : vcore::CommandFlags{};
  switch (item) {
    case 2: l.kb("ha.allow_arm", f.ha_arm); return kShown;
    case 3: l.kb("ha.allow_disarm", f.ha_disarm); return kShown;
    case 4: l.kb("ha.allow_bypass", f.ha_bypass); return kShown;
    case 5: l.kb("ha.allow_mute", f.ha_mute); return kShown;
    case 6: l.kb("ha.allow_panic", f.ha_panic); return kShown;
    case 7: l.kb("ha.allow_siren", f.ha_siren); return kShown;
    case 8: l.kb("ha.allow_capture_request", f.ha_capture); return kShown;
    case 9: l.kb("cloud.enabled", (c & kDumpCloudOn) != 0); return kShown;
    case 10: l.kb("cloud.dc09_encryption", (c & kDumpCloudDc09) != 0); return kShown;
    case 11: l.kb("cloud.allow_arm", (c & kDumpCloudArm) != 0); return kShown;
    case 12: l.kb("cloud.allow_write", (c & kDumpCloudWrite) != 0); return kShown;
    case 13: l.kb("cloud.allow_download", (c & kDumpCloudDownload) != 0); return kShown;
    case 14: l.kb("cloud.allow_images", (c & kDumpCloudImages) != 0); return kShown;
    case 15: l.kb("cloud.allow_code_reads", (c & kDumpCloudCodeReads) != 0); return kShown;
    case 16: l.kb("cloud.allow_mute", (c & kDumpCloudMute) != 0); return kShown;
    case 17: l.kb("cloud.dry_run", (c & kDumpCloudDryRun) != 0); return kShown;
    case 18: l.kv("maps_baked", vcore::PanelMap::baked()); return kShown;
    case 24: return direct("apple_home.allow", f.home, l);
    case 25: return direct("web.allow", f.web, l);
    default: break;
  }
  if (p.options != nullptr) {
    const SurfaceOptions &o = *p.options;
    switch (item) {
      case 19: l.kv("zones.slots", o.slots); return kShown;
      case 20: l.kb("config.enabled", o.config_enabled); return kShown;
      case 21: l.kb("config.allow_write", o.config_allow_write); return kShown;
      case 22: l.kb("config.allow_enrol", o.config_allow_enrol); return kShown;
      case 23: l.kb("captures.endpoint", o.endpoint_enabled); return kShown;
      default: break;
    }
  } else if (item < 24) {
    return item == 19 ? (l.word("options: not in this build"), kShown) : kSkip;
  }
  // The build summary, in pieces. Its secrets are names of what is set, never values.
  const size_t total = p.summary != nullptr ? std::strlen(p.summary) : 0;
  const size_t piece = static_cast<size_t>(item - 26);
  if (piece * kTextPiece >= total)
    return kEndOf;
  l.word("summary: ");
  l.built(p.summary, piece * kTextPiece, kTextPiece);
  return kShown;
}

R device(const DumpParts &p, uint16_t item, Line &l) {
  DumpPlatform d;
  if (p.platform != nullptr)
    p.platform(&d);
  switch (item) {
    case 0: l.kv("uptime_s", d.uptime_ms / 1000u); return kShown;
    case 1: l.kv("heap_free", d.heap_free); return kShown;
    case 2: l.kv("heap_min_free", d.heap_min); return kShown;
    case 3: l.kv("heap_largest_block", d.heap_largest); return kShown;
    case 4: l.kw("reset_reason", d.reset_reason); return kShown;
    default: return kEndOf;
  }
}

R panel(const DumpParts &p, uint16_t item, Line &l) {
  if (item == 0) {
    l.word("panel_id: REDACTED");
    return kShown;
  }
  if (p.link != nullptr) {
    const vcore::PanelDecoder &dec = p.link->decoder;
    const vcore::PanelMaster &m = p.link->master;
    const bool details = dec.got_panel_details();
    switch (item) {
      case 1: l.kb("details_received", details); return kShown;
      case 2: l.kv("type", details ? dec.panel_type() : m.panel_type()); return kShown;
      case 3:
        if (details)
          l.kv("revision", dec.panel_revision());
        else
          l.word("revision: unknown");
        return kShown;
      case 4: {
        l.word("map_name: ");
        if (!details) {
          l.word("unknown");
          return kShown;
        }
        char name[24];
        const size_t n = vcore::map_name_text(dec.panel_type(), dec.panel_revision(), name, sizeof(name));
        l.built(n < sizeof(name) ? name : "unknown", 0, sizeof(name));
        return kShown;
      }
      case 5: l.kb("map_baked", dump_map_for(dec.panel_type(), dec.panel_revision(), details)); return kShown;
      case 6: l.kb("type_refused", m.panel_type_refused()); return kShown;
      case 7: l.kw("master_step", vcore::master_step_name(m.step())); return kShown;
      case 8: l.kv("baud", m.baud()); return kShown;
      case 9: l.kb("download_done", m.download_done()); return kShown;
      case 10: l.kv("download_blocks", dec.download_blocks()); return kShown;
      case 11: l.kv("start_logins", m.start_logins()); return kShown;
      case 12: l.kv("start_denials", m.start_denials()); return kShown;
      case 13: l.kv("enrol_attempts", m.enrol_attempts()); return kShown;
      case 14: l.kv("master.logins", m.stats().logins); return kShown;
      case 15: l.kv("master.restarts", m.stats().restarts); return kShown;
      case 16: l.kv("master.warm_restarts", m.stats().warm_restarts); return kShown;
      case 17: l.kv("master.probes", m.stats().probes); return kShown;
      case 18: l.kv("master.commands", m.stats().commands); return kShown;
      case 19: l.kv("master.time_writes", m.stats().time_writes); return kShown;
      case 20: l.kv("master.refused", m.stats().refused); return kShown;
      case 21: l.kb("time_known", m.time_known()); return kShown;
      case 22: l.kb("time_write_failed", m.time_write_failed()); return kShown;
      case 23: l.kb("store_reset", m.store_reset()); return kShown;
      default: break;
    }
  } else if (item < 24) {
    if (item == 1) {
      l.word("master: not in this build");
      return kShown;
    }
    return kSkip;
  }
  if (p.model == nullptr)
    return item == 24 ? (l.word("model: none"), kShown) : kEndOf;
  const vcore::PanelView &v = p.model->view();
  switch (item) {
    case 24: l.kw("mode", panel_mode_text(v.mode)); return kShown;
    case 25: l.kw("state", panel_word_text(v.word)); return kShown;
    case 26: l.kb("line_up", v.line_up); return kShown;
    case 27: l.kb("restart_wait", v.restart_wait); return kShown;
    case 28: l.kv("line_hold", static_cast<uint8_t>(v.hold)); return kShown;
    case 29: l.kb("limited_decided", v.limited_decided); return kShown;
    case 30: l.kw("limited_reason", limited_reason_text(v.limited)); return kShown;
    case 31: l.kb("code_mismatch", v.code_mismatch); return kShown;
    case 32: l.kw("code_doubt", code_doubt_text(v.code_doubt)); return kShown;  // which code, never a value
    case 33: l.kw("trouble", trouble_kind_text(v.trouble_kind)); return kShown;
    case 34: l.kv("trouble_sources", v.trouble_sources); return kShown;
    case 35: l.kw("alarm", alarm_kind_text(v.alarm)); return kShown;
    case 36: l.kb("startup_download_done", v.startup_download_done); return kShown;
    case 37: l.kb("panel_allows_bypass", v.panel_allows_bypass); return kShown;
    case 38: l.kb("zone_list_read", v.zone_list_read); return kShown;
    case 39: l.kb("boot_no_login", v.boot_no_login); return kShown;
    case 40: l.kb("start_failed", v.start_failed); return kShown;
    case 41: l.kb("store_record_reset", v.store_reset); return kShown;
    case 42: l.kb("clock_ok", v.clock_ok); return kShown;
    case 43: l.kv("clock_writes", v.clock_writes); return kShown;
    case 44: l.kb("exclusive_held", v.exclusive_held); return kShown;
    case 45: l.kb("capture_active", v.capture_active); return kShown;
    default: return kEndOf;
  }
}

R line(const DumpParts &p, uint16_t item, Line &l) {
  if (p.link == nullptr)
    return item == 0 ? (l.word("line: not in this build"), kShown) : kEndOf;
  const vcore::LineScheduler::Stats &s = p.link->line.stats();
  switch (item) {
    case 0: l.kv("written", s.written); return kShown;
    case 1: l.kv("acks_written", s.acks_written); return kShown;
    case 2: l.kv("acks_dropped", s.acks_dropped); return kShown;
    case 3: l.kv("refused", s.refused); return kShown;
    case 4: l.kv("dropped", s.dropped); return kShown;
    case 5: l.kv("never", s.never); return kShown;
    case 6: l.kv("origin_rejects", s.origin_rejects); return kShown;
    case 7: l.kv("s4_blocked", s.s4_blocked); return kShown;
    case 8: l.kv("preempted", s.preempted); return kShown;
    case 9: l.kv("late_claimed", s.late_claimed); return kShown;
    case 10: l.kv("logins", s.logins); return kShown;
    case 11: l.kv("checksum_faults", s.checksum_faults); return kShown;
    case 12: l.kv("queued", p.link->line.queued()); return kShown;
    case 13: l.kv("acks_owed", p.link->line.acks_owed()); return kShown;
    default: return kEndOf;
  }
}

R cloud(const DumpParts &p, uint16_t item, Line &l) {
  if (item == 0) {
    l.kw("stage", cloud_stage_text(p.model != nullptr ? p.model->view().cloud : vcore::CloudStage::kOff));
    return kShown;
  }
  if (p.side == nullptr)
    return item == 1 ? (l.word("cloud side: not in this build"), kShown) : kEndOf;
  const vcore::CloudSide::Stats &s = p.side->stats();
  const vcore::CloudLink::Stats &k = p.side->uplink().link().stats();
  switch (item) {
    case 1: l.kb("on", p.side->cloud_on()); return kShown;
    case 2: l.kb("paused", p.side->paused()); return kShown;
    case 3: l.kv("dials", k.dials); return kShown;
    case 4: l.kv("connect_failures", k.connect_failures); return kShown;
    case 5: l.kv("sessions", k.sessions); return kShown;
    case 6: l.kv("hangups", k.hangups); return kShown;
    case 7: l.kv("resends", k.resends); return kShown;
    case 8: l.kv("dropped_in", k.dropped_in); return kShown;
    case 9: l.kv("replays", k.replays); return kShown;
    case 10: l.kv("out_full", k.out_full); return kShown;
    case 11: l.kv("files", s.files); return kShown;
    case 12: l.kv("offered", s.offered); return kShown;
    case 13: l.kv("posted", s.posted); return kShown;
    case 14: l.kv("post_refused", s.post_refused); return kShown;
    case 15: l.kv("no_slot", s.no_slot); return kShown;
    case 16: l.kv("skipped", s.skipped); return kShown;
    case 17: l.kv("cloud_captures", s.cloud_captures); return kShown;
    default: return kEndOf;
  }
}

R config(const DumpParts &p, uint16_t item, Line &l) {
  if (p.cfg == nullptr)
    return item == 0 ? (l.word("config engine: not in this build"), kShown) : kEndOf;
  const vcore::CfgEngine::Stats &s = p.cfg->stats();
  switch (item) {
    case 0: l.kb("map_known", p.cfg->map().valid()); return kShown;
    case 1: l.kv("operations", s.operations); return kShown;
    case 2: l.kv("sessions", s.sessions); return kShown;
    case 3: l.kv("b0_requests", s.b0_requests); return kShown;
    case 4: l.kv("b0_writes", s.b0_writes); return kShown;
    case 5: l.kv("retries", s.retries); return kShown;
    case 6: l.kv("refused_early", s.refused_early); return kShown;
    case 7: l.kw("last_result", vcore::cfg_code_text(s.last_code)); return kShown;
    default: return kEndOf;
  }
}

R endpoint(const DumpParts &p, uint16_t item, Line &l) {
  if (p.endpoint != nullptr) {
    const CaptureEndpoint::Stats &s = p.endpoint->stats();
    switch (item) {
      case 0: l.kv("served", s.served); return kShown;
      case 1: l.kv("refused_token", s.refused_token); return kShown;
      case 2: l.kv("not_found", s.not_found); return kShown;
      case 3: l.kv("busy", s.busy); return kShown;
      case 4: l.kv("cut", s.cut); return kShown;
      case 5: l.kv("read_timeouts", s.read_timeouts); return kShown;
      case 6: l.kv("dumps", s.dumps); return kShown;
      default: break;
    }
  } else if (item < 7) {
    return item == 0 ? (l.word("endpoint: none"), kShown) : kSkip;
  }
  if (p.surface == nullptr)
    return kEndOf;
  const Surface::Counters &c = p.surface->counters();
  switch (item) {
    case 7: l.kv("ha.commands", c.commands); return kShown;
    case 8: l.kv("ha.refused", c.refused); return kShown;
    case 9: l.kv("ha.events", c.events); return kShown;
    case 10: l.kv("ha.events_dropped", c.events_dropped); return kShown;
    case 11: l.kv("ha.responses_cut", c.responses_cut); return kShown;
    default: return kEndOf;
  }
}

// One line per zone that is enrolled or has a state: its shape, its sensor kind and the
// flags that are set, no name.
R zones(const DumpParts &p, uint16_t *item, Line &l) {
  if (p.model == nullptr) {
    if (*item != 0)
      return kEndOf;
    l.word("zones: no panel model");
    return kShown;
  }
  const bool listed = p.model->view().zone_list_read;
  for (; *item < vcore::kZoneSlots; ++*item) {
    const unsigned zone = *item + 1u;
    const vcore::ZoneShape shape = p.model->zone_list().shape(zone);
    const vcore::ZoneView z = p.model->zone(zone);
    if (listed && shape == vcore::ZoneShape::kNotEnrolled && !z.known)
      continue;
    if (!listed && !z.known)
      continue;
    l.word("zone ");
    l.num(zone);
    l.word(": shape=");
    l.word(zone_shape_text(shape));
    l.word(" sensor=");
    l.word(sensor_kind_text(z.sensor));
    // Only the flags that are set: every flag's name and value made a line of 132 to 138
    // characters, past kDumpLineMax, and each zone came out as "line too long". The longest
    // this can make (zone 64, contact_trigger, shock_contact, every flag) is 112 characters
    // (tests/ha6/test_dump.cpp, dump_longest_zone_line_fits).
    const struct {
      const char *name;
      bool set;
    } flags[] = {{"known", z.known},   {"open", z.open},           {"bypassed", z.bypassed}, {"tamper", z.tamper},
                 {"battery_low", z.battery_low}, {"missing", z.missing}, {"trouble", z.trouble}};
    l.word(" flags=");
    bool any = false;
    for (const auto &f : flags) {
      if (!f.set)
        continue;
      if (any)
        l.word(",");
      l.word(f.name);
      any = true;
    }
    if (!any)
      l.word("none");
    return kShown;
  }
  return kEndOf;
}

// The memory the decoder holds, through the exact map's gate and the Redactor. Item 0 says
// whether the section is shown and why; then one line per kEpromLineBytes of each range.
R eprom(const DumpParts &p, uint16_t item, Line &l) {
  if (p.link == nullptr)
    return item == 0 ? (l.word("eprom: omitted, no master in this build"), kShown) : kEndOf;
  const vcore::PanelDecoder &dec = p.link->decoder;
  const bool details = dec.got_panel_details();
  if (!dump_map_for(dec.panel_type(), dec.panel_revision(), details)) {
    if (item != 0)
      return kEndOf;
    l.word(details ? "eprom: omitted, this build has no map for this exact panel type and revision"
                   : "eprom: omitted, the panel has not said its type and revision yet");
    return kShown;
  }
  if (!dec.eprom_done()) {
    if (item != 0)
      return kEndOf;
    l.word("eprom: omitted, the start-up download has not finished");
    return kShown;
  }
  if (item == 0) {
    l.word("eprom: the bytes this firmware holds, as 3F frames; ** marks a byte the map's gate hides");
    return kShown;
  }
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::find(dec.panel_type(), dec.panel_revision());
  if (!map.ok())
    return kEndOf;  // dump_map_for said yes: not reached
  uint16_t want = static_cast<uint16_t>(item - 1);
  vcore::PanelDecoder::HeldRange r;
  for (size_t n = 0; dec.dump_range(n, &r); n++) {
    const uint16_t lines = static_cast<uint16_t>((r.len + kEpromLineBytes - 1) / kEpromLineBytes);
    if (want >= lines) {
      want = static_cast<uint16_t>(want - lines);
      continue;
    }
    const uint16_t off = static_cast<uint16_t>(want * kEpromLineBytes);
    const uint16_t count = static_cast<uint16_t>(r.len - off < kEpromLineBytes ? r.len - off : kEpromLineBytes);
    const uint32_t addr = static_cast<uint32_t>(r.addr) + off;
    l.frame(dump_eprom_frame(map.value, addr, r.data + off, count));
    return kShown;
  }
  return kEndOf;
}

R frames(uint16_t item, Line &l) {
  if (item != 0)
    return kEndOf;
  l.word("frames: none, this firmware keeps no ring of recent frames");
  return kShown;
}

}  // namespace

vcore::RedactedFrame dump_eprom_frame(const vcore::PanelMap &map, uint32_t addr, const uint8_t *data, uint16_t count) {
  if (count > kEpromLineBytes)
    return vcore::Redactor::length_only(count);
  // The bytes the map's gate hides, as ranges for the Redactor's settings rule. That rule
  // hides every data byte of a frame that touches one, and its checksum. A map that is not
  // valid hides every address.
  vcore::AddrRange secret[kEpromLineBytes];
  size_t secrets = 0;
  for (uint16_t i = 0; i < count; i++) {
    if (map.is_secret_address(addr + i, 1))
      secret[secrets++] = vcore::AddrRange{addr + i, addr + i};
  }
  uint8_t body[3 + kEpromLineBytes];
  body[0] = static_cast<uint8_t>(addr & 0xFF);
  body[1] = static_cast<uint8_t>(addr >> 8);
  body[2] = static_cast<uint8_t>(count);
  std::memcpy(body + 3, data, count);
  uint8_t frame[3 + kEpromLineBytes + 4];
  const vcore::Result<size_t> built = vcore::msg_build(0x3F, vcore::ByteView(body, 3u + count), frame, sizeof(frame));
  std::memset(body, 0, sizeof(body));
  if (!built.ok())
    return vcore::Redactor::length_only(count);
  const vcore::RedactedFrame shown = vcore::Redactor::settings_frame(vcore::ByteView(frame, built.value), secret, secrets, true);
  std::memset(frame, 0, sizeof(frame));
  return shown;
}

bool dump_map_for(uint8_t panel_type, uint8_t revision, bool details_known) {
  if (!details_known)
    return false;
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::find(panel_type, revision);
  return map.ok() && map.value.valid() && map.value.panel_type() == panel_type && map.value.revision() == revision;
}

size_t DumpWriter::next(const DumpParts &parts, char *out, size_t cap) {
  if (!open_ || out == nullptr || cap < kDumpLineMax) {
    open_ = false;
    return 0;
  }
  size_t used = 0;
  while (section_ < kSections && cap - used >= kDumpLineMax) {
    Line l;
    R have = kEndOf;
    // A section's title is its item 0; its lines follow from item 1.
    const char *title = kSectionTitle[section_];
    if (title != nullptr && item_ == 0) {
      l.word(title);
      have = kShown;
    } else {
      const uint16_t item = static_cast<uint16_t>(title != nullptr ? item_ - 1 : item_);
      uint16_t at = item;
      switch (static_cast<Section>(section_)) {
        case kHeader: have = header(item, l); break;
        case kBuild: have = build(parts, item, l); break;
        case kDevice: have = device(parts, item, l); break;
        case kPanel: have = panel(parts, item, l); break;
        case kLine: have = line(parts, item, l); break;
        case kCloud: have = cloud(parts, item, l); break;
        case kConfig: have = config(parts, item, l); break;
        case kEndpoint: have = endpoint(parts, item, l); break;
        case kZones:
          // Zones skip the slots with nothing to say: the cursor moves past them.
          have = zones(parts, &at, l);
          item_ = static_cast<uint16_t>(title != nullptr ? at + 1 : at);
          break;
        case kEprom: have = eprom(parts, item, l); break;
        case kFrames: have = frames(item, l); break;
        case kEnd:
          have = item == 0 ? kShown : kEndOf;
          if (have == kShown)
            l.word("# end");
          break;
        case kSections: break;
      }
    }
    if (have == kEndOf) {
      section_++;
      item_ = 0;
      continue;
    }
    if (have == kSkip) {
      item_++;
      continue;
    }
    used += l.finish(out + used);
    item_++;
  }
  if (section_ >= kSections)
    open_ = false;
  return used;
}

}  // namespace esphome::visonic
