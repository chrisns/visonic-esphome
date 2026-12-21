#include "vt_trace.h"

#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace vt {

using vcore::ByteView;
using vcore::Status;

namespace {

void to_hex(ByteView bytes, char *out, size_t cap) {
  static const char kDigits[] = "0123456789abcdef";
  size_t used = 0;
  for (size_t i = 0; i < bytes.size && used + 3 <= cap; i++) {
    out[used++] = kDigits[bytes[i] >> 4];
    out[used++] = kDigits[bytes[i] & 0x0F];
  }
  out[used < cap ? used : cap - 1] = '\0';
}

bool starts_with(const char *text, const char *prefix) { return std::strncmp(text, prefix, std::strlen(prefix)) == 0; }

void copy_text(char *out, size_t cap, const char *text) { std::snprintf(out, cap, "%s", text); }

bool is_ack(ByteView bytes) { return bytes.size >= 4 && bytes[0] == 0x0D && bytes[1] == 0x02; }

int hex_value(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

// Does a frame have one of the types in a list such as "24 09 3e" or "f407"? Two digits
// name the type byte, four name the type and the byte after it.
bool type_in(const char *list, ByteView frame) {
  if (frame.size < 3)
    return false;
  const char *at = list;
  while (*at != '\0') {
    while (*at == ' ')
      at++;
    size_t len = 0;
    while (at[len] != '\0' && at[len] != ' ')
      len++;
    if (len == 2 || len == 4) {
      const int type = hex_value(at[0]) * 16 + hex_value(at[1]);
      const int sub = len == 4 ? hex_value(at[2]) * 16 + hex_value(at[3]) : -1;
      if (type == frame[1] && (sub < 0 || sub == frame[2]))
        return true;
    }
    at += len;
  }
  return false;
}

// The frame a host command turns into, as a list for type_in. Empty: the command has no gate.
const char *command_frames(const char *cmd) {
  if (starts_with(cmd, "arm_") || std::strcmp(cmd, "disarm") == 0 || std::strcmp(cmd, "mute") == 0)
    return "a1";
  if (std::strcmp(cmd, "bypass") == 0)
    return "b000 b004";
  if (std::strcmp(cmd, "image") == 0)
    return "ad0b";
  if (std::strcmp(cmd, "trigger") == 0 || std::strcmp(cmd, "panic") == 0 || std::strcmp(cmd, "fire") == 0 ||
      std::strcmp(cmd, "emergency") == 0)
    return "b000";
  return "";
}

}  // namespace

const char *divergence_name(Divergence kind) {
  switch (kind) {
    case Divergence::kNone:
      return "none";
    case Divergence::kMissing:
      return "missing frame";
    case Divergence::kExtra:
      return "extra frame";
    case Divergence::kContent:
      return "frame content";
    case Divergence::kEarly:
      return "frame early";
    case Divergence::kLate:
      return "frame late";
    case Divergence::kFrameRate:
      return "frame at the wrong rate";
    case Divergence::kRate:
      return "rate change";
    case Divergence::kState:
      return "state";
    case Divergence::kEvent:
      return "host event";
    case Divergence::kResult:
      return "command result";
    case Divergence::kForbidden:
      return "forbidden frame";
    case Divergence::kCausal:
      return "acknowledgement with no cause";
    case Divergence::kRequired:
      return "required and not done";
    case Divergence::kGate:
      return "gate";
    case Divergence::kObserver:
      return "observer wrote";
    case Divergence::kTrace:
      return "unusable trace";
  }
  return "?";
}

const char *origin_name(CommandOrigin origin) {
  switch (origin) {
    case CommandOrigin::kHomeAssistant:
      return "ha";
    case CommandOrigin::kCloud:
      return "cloud";
    case CommandOrigin::kInternal:
      return "internal";
  }
  return "?";
}

// ---------------------------------------------------------------------------- TraceLog, TraceSerial

void TraceLog::clear() {
  frame_count_ = 0;
  rate_count_ = 0;
  used_ = 0;
  overflowed_ = false;
}

bool TraceLog::add_frame(us_t at, ByteView bytes, uint32_t baud, int line, int n) {
  if (frame_count_ >= kTraceFrames || bytes.size > kTraceMaxFrame || used_ + bytes.size > kTraceBytes) {
    overflowed_ = true;
    return false;
  }
  TraceItem &item = frames_[frame_count_++];
  item.at = at;
  item.offset = static_cast<uint32_t>(used_);
  item.len = static_cast<uint16_t>(bytes.size);
  item.baud = baud;
  item.line = line;
  item.n = n;
  if (bytes.size != 0)
    std::memcpy(arena_ + used_, bytes.data, bytes.size);
  used_ += bytes.size;
  return true;
}

bool TraceLog::add_rate(us_t at, uint32_t baud, int line) {
  if (rate_count_ >= kTraceRates) {
    overflowed_ = true;
    return false;
  }
  TraceItem &item = rates_[rate_count_++];
  item = TraceItem{};
  item.at = at;
  item.baud = baud;
  item.line = line;
  return true;
}

void TraceSerial::reset() {
  now = 0;
  baud_ = 0;
  log_.clear();
}

Status TraceSerial::set_baud(uint32_t baud) {
  if (baud == 0)
    return Status::kBadArgument;
  if (baud != baud_) {  // only a change is an act on the line
    baud_ = baud;
    (void) log_.add_rate(now, baud, 0);
  }
  return Status::kOk;
}

#if !VCORE_OBSERVER
Status TraceSerial::transmit(ByteView bytes) {
  (void) log_.add_frame(now, bytes, baud_, 0, 0);
  return Status::kOk;
}
#endif

// ---------------------------------------------------------------------------- the rules

const TraceWindowRule *TraceWalker::window(const char *rule) const {
  for (size_t i = 0; i < window_count_; i++) {
    if (std::strcmp(windows_[i].rule, rule) == 0)
      return &windows_[i];
  }
  return nullptr;
}

us_t TraceWalker::limit(const char *name) const {
  for (size_t i = 0; i < limit_count_; i++) {
    if (std::strcmp(limits_[i].name, name) == 0)
      return limits_[i].value;
  }
  return -1;
}

const TraceWalker::StateKey *TraceWalker::state_key(const char *kind, const char *key) const {
  for (size_t i = 0; i < state_key_count_; i++) {
    if (std::strcmp(state_keys_[i].kind, kind) == 0 && std::strcmp(state_keys_[i].key, key) == 0)
      return &state_keys_[i];
  }
  return nullptr;
}

const TraceWalker::Tolerance *TraceWalker::tolerance(const char *by) const {
  for (size_t i = 0; i < tolerance_count_; i++) {
    if (std::strcmp(tolerances_[i].by, by) == 0)
      return &tolerances_[i];
  }
  return nullptr;
}

bool TraceWalker::event_counts(const char *ev) const {
  for (size_t i = 0; i < event_kind_count_; i++) {
    if (std::strcmp(event_kinds_[i].ev, ev) == 0)
      return event_kinds_[i].compare;
  }
  // A kind of event that the table does not know counts: nothing is left out by default.
  return true;
}

bool TraceWalker::event_key_counts(const char *key) const {
  for (size_t i = 0; i < event_key_off_count_; i++) {
    if (std::strcmp(event_keys_off_[i], key) == 0)
      return false;
  }
  return true;
}

bool TraceWalker::load_rules(const char *path) {
  window_count_ = state_key_count_ = event_kind_count_ = event_key_off_count_ = tolerance_count_ = limit_count_ = 0;
  widest_early_ = 0;
  alignas(JsonFile) static char storage[sizeof(JsonFile)];
  JsonFile *reader = new (storage) JsonFile(path);
  JsonLine line;
  bool ok = reader->is_open() && reader->next(&line) && is_fixture_header(line, "parity_rules");
  int64_t number = 0;
  while (ok && reader->next(&line)) {
    char row[16] = "";
    (void) line.get_str("row", row, sizeof(row));
    if (std::strcmp(row, "window") == 0 && window_count_ < kWindows) {
      TraceWindowRule &rule = windows_[window_count_++];
      rule = TraceWindowRule{};
      ok = line.get_str("rule", rule.rule, sizeof(rule.rule)) && line.get_int("early_us", &rule.early) &&
           line.get_int("late_us", &rule.late) && rule.early >= 0 && rule.late >= 0;
      if (line.has("prompt_late_us")) {
        rule.prompt = true;
        ok = ok && line.get_int("prompt_early_us", &rule.prompt_early) && line.get_int("prompt_late_us", &rule.prompt_late);
      }
      if (line.has("anchor"))
        ok = ok && line.get_str("anchor", rule.anchor, sizeof(rule.anchor)) && line.get_int("after_us", &rule.after);
    } else if (std::strcmp(row, "state") == 0 && state_key_count_ < kStateKeys) {
      StateKey &key = state_keys_[state_key_count_++];
      ok = line.get_str("kind", key.kind, sizeof(key.kind)) && line.get_str("key", key.key, sizeof(key.key)) &&
           line.get_bool("must", &key.must) && line.get_bool("observer", &key.observer);
    } else if (std::strcmp(row, "event") == 0 && event_kind_count_ < kEventKinds) {
      EventKind &kind = event_kinds_[event_kind_count_++];
      ok = line.get_str("ev", kind.ev, sizeof(kind.ev)) && line.get_bool("compare", &kind.compare);
    } else if (std::strcmp(row, "event_key") == 0 && event_key_off_count_ < 8) {
      ok = line.get_str("key", event_keys_off_[event_key_off_count_++], sizeof(event_keys_off_[0]));
    } else if (std::strcmp(row, "tolerance") == 0 && tolerance_count_ < 8) {
      Tolerance &entry = tolerances_[tolerance_count_++];
      ok = line.get_str("by", entry.by, sizeof(entry.by)) && line.get_int("early_us", &entry.early) &&
           line.get_int("late_us", &entry.late) && entry.early >= 0 && entry.late >= 0;
      if (ok && entry.early > widest_early_)
        widest_early_ = entry.early;
    } else if (std::strcmp(row, "limit") == 0 && limit_count_ < kLimits) {
      Limit &entry = limits_[limit_count_++];
      ok = line.get_str("name", entry.name, sizeof(entry.name)) && line.get_int("value", &number);
      entry.value = number;
    } else {
      ok = false;  // a row this walker does not know is not skipped: the two would disagree
    }
  }
  ok = ok && !reader->failed();
  reader->~JsonFile();
  // Every anchor names a rule of the table, and nothing a walk needs is missing.
  for (size_t i = 0; ok && i < window_count_; i++)
    ok = windows_[i].anchor[0] == '\0' || window(windows_[i].anchor) != nullptr;
  for (const char *by : {"rx", "tx", "cmd", "script", "timer"})
    ok = ok && tolerance(by) != nullptr;
  for (const char *name : {"ack_owed_us", "ack_never_later_us", "gate_quiet_us", "state_sample_us", "state_offset_us"})
    ok = ok && limit(name) > 0;
  return ok && window_count_ > 0 && state_key_count_ > 0 && window("T17") != nullptr;
}

// ---------------------------------------------------------------------------- the walk

void TraceWalker::diverge(Divergence kind, int index, int trace_n, int line, us_t expected_at, us_t got_at) {
  // The first one stands. Later ones follow from it.
  if (report_->kind != Divergence::kNone)
    return;
  report_->kind = kind;
  report_->index = index;
  report_->trace_n = trace_n;
  report_->line = line;
  report_->expected_at = expected_at;
  report_->got_at = got_at;
}

bool TraceWalker::failed() const { return report_->kind != Divergence::kNone; }

bool TraceWalker::is_not_copied(ByteView bytes, char *rule, size_t cap) const {
  for (const NotCopied &entry : not_copied_) {
    if (entry.len != 0 && entry.len == bytes.size && std::memcmp(entry.bytes, bytes.data, bytes.size) == 0) {
      copy_text(rule, cap, entry.rule);
      return true;
    }
  }
  return false;
}

// An acknowledgement the oracle left out and the subject owes. `required_only`: only the
// ones a ruling makes it send.
bool TraceWalker::take_credit(bool required_only, us_t at) {
  for (Credit &credit : credits_) {
    if (credit.used && at <= credit.until && (credit.required || !required_only)) {
      credit.used = false;
      return true;
    }
  }
  return false;
}

// Look at what the subject has done since the last call: frames it wrote, events it raised.
void TraceWalker::after_subject() {
  const TraceLog &log = serial_->log();
  while (scanned_ < log.frames() && !failed()) {
    const size_t index = scanned_++;
    const TraceItem &sent = log.frame(index);
    const ByteView bytes = log.bytes(sent);
    if (options_->observer) {
      diverge(Divergence::kObserver, static_cast<int>(index) + 1, 0, 0, sent.at, sent.at);
      to_hex(bytes, report_->got, sizeof(report_->got));
      return;
    }
    if (is_ack(bytes)) {
      // The count rule: an acknowledgement answers the oldest good frame that still wants
      // one. With none waiting it answers nothing.
      const us_t never_later = limit("ack_never_later_us");
      while (owing_count_ != 0 && sent.at - owing_[owing_head_] > never_later) {
        owing_head_ = (owing_head_ + 1) % kOwing;
        owing_count_--;
      }
      if (owing_count_ == 0) {
        diverge(Divergence::kCausal, static_cast<int>(index) + 1, 0, 0, sent.at, sent.at);
        to_hex(bytes, report_->got, sizeof(report_->got));
        copy_text(report_->expected, sizeof(report_->expected), "no acknowledgement: no frame from the panel is waiting for one");
        return;
      }
      owing_head_ = (owing_head_ + 1) % kOwing;
      owing_count_--;
      if (take_credit(true, sent.at)) {
        taken_[index] = 1;  // the one a ruling requires: it has no line in the trace
        report_->acks_added++;
      }
    }
    if (in_region_) {
      taken_[index] = 1;  // no oracle here: it is not matched against a frame of the trace
      if (region_forbid_[0] != '\0' && type_in(region_forbid_, bytes)) {
        diverge(Divergence::kForbidden, static_cast<int>(index) + 1, 0, region_line_, sent.at, sent.at);
        to_hex(bytes, report_->got, sizeof(report_->got));
        copy_text(report_->rule, sizeof(report_->rule), region_id_);
        std::snprintf(report_->expected, sizeof(report_->expected), "no frame of type %s", region_forbid_);
        return;
      }
      if (region_expect_[0] != '\0' && type_in(region_expect_, bytes))
        region_saw_expected_ = true;
      char most_type[8] = "";
      int most = 0;
      if (region_most(most_type, sizeof(most_type), &most) && type_in(most_type, bytes) && ++region_most_seen_ > most) {
        diverge(Divergence::kForbidden, static_cast<int>(index) + 1, 0, region_line_, sent.at, sent.at);
        to_hex(bytes, report_->got, sizeof(report_->got));
        copy_text(report_->rule, sizeof(report_->rule), region_id_);
        std::snprintf(report_->expected, sizeof(report_->expected), "no more than %d frames of type %s", most, most_type);
        return;
      }
    }
  }
  report_->frames_sent = static_cast<int>(log.frames());
  if (options_->frames_only)
    return;
  if (in_region_) {
    // No oracle for events here either. They are taken and not judged.
    static char dropped[kEventText];
    while (subject_->next_event(dropped, sizeof(dropped)))
      report_->events_ignored++;
    return;
  }
  while (raised_count_ < kEvents && subject_->next_event(raised_[raised_count_].text, kEventText)) {
    raised_[raised_count_].at = now_;
    raised_[raised_count_].line = 0;
    raised_count_++;
  }
  match_events();
}

// Events are a sequence. The head of what the trace wants and the head of what the subject
// raised must be the same event, and near enough in time.
void TraceWalker::match_events() {
  while (wanted_count_ != 0 && raised_count_ != 0 && !failed()) {
    const Event &want = wanted_[0];
    const Event &got = raised_[0];
    if (std::strcmp(want.text, got.text) != 0) {
      diverge(Divergence::kEvent, 0, 0, want.line, want.at, got.at);
      copy_text(report_->expected, sizeof(report_->expected), want.text);
      copy_text(report_->got, sizeof(report_->got), got.text);
      return;
    }
    report_->events_matched++;
    std::memmove(&wanted_[0], &wanted_[1], (wanted_count_ - 1) * sizeof(Event));
    std::memmove(&raised_[0], &raised_[1], (raised_count_ - 1) * sizeof(Event));
    wanted_count_--;
    raised_count_--;
  }
}

void TraceWalker::check_deadlines() {
  if (failed())
    return;
  for (Credit &credit : credits_) {
    if (!credit.used || now_ <= credit.until)
      continue;
    credit.used = false;
    if (credit.required) {
      diverge(Divergence::kRequired, 0, 0, credit.line, credit.until, now_);
      copy_text(report_->rule, sizeof(report_->rule), "R-35");
      copy_text(report_->expected, sizeof(report_->expected),
                "an acknowledgement of the frame that the oracle's probe left unanswered (ruling R-35)");
      return;
    }
  }
  if (options_->frames_only)
    return;
  if (wanted_count_ != 0 && now_ > wanted_[0].until) {
    diverge(Divergence::kEvent, 0, 0, wanted_[0].line, wanted_[0].at, now_);
    copy_text(report_->expected, sizeof(report_->expected), wanted_[0].text);
    copy_text(report_->got, sizeof(report_->got), "no event");
    return;
  }
  if (raised_count_ != 0 && now_ > raised_[0].at + widest_early_) {
    diverge(Divergence::kEvent, 0, 0, 0, raised_[0].at, raised_[0].at);
    copy_text(report_->expected, sizeof(report_->expected), "no event");
    copy_text(report_->got, sizeof(report_->got), raised_[0].text);
    return;
  }
  for (Suspect &suspect : suspects_) {
    if (!suspect.used || now_ <= suspect.at + widest_early_)
      continue;
    // Nothing in the trace came to make that value right.
    diverge(Divergence::kState, 0, 0, suspect.line, suspect.at, suspect.at);
    const int zone = suspect.slot;
    if (zone != 0)
      std::snprintf(report_->expected, sizeof(report_->expected), "zone %d %s=%s", zone, suspect.key, suspect.want);
    else
      std::snprintf(report_->expected, sizeof(report_->expected), "master %s=%s", suspect.key, suspect.want);
    std::snprintf(report_->got, sizeof(report_->got), "%s=%s", suspect.key, suspect.got);
    return;
  }
}

void TraceWalker::sample_slot(int slot_index) {
  Slot &slot = slots_[slot_index];
  static JsonLine line, before;
  if (!slot.used || !line.parse(slot.text, slot.len))
    return;
  // The value before a change is accepted only while the change's tolerance lasts. A change
  // that came with a panel frame has none: it shows in the instant of the frame.
  const bool have_before = slot.prev_len != 0 && now_ < slot.late_until && before.parse(slot.prev, slot.prev_len);
  const char *kind = slot_index == 0 ? "master" : "zone";
  for (size_t i = 0; i < line.field_count() && !failed(); i++) {
    char key[48], want[160], got[160], old[160];
    if (!line.key_at(i, key, sizeof(key)) || !line.get_text(key, want, sizeof(want)))
      continue;
    if (std::strcmp(key, "t_ms") == 0 || std::strcmp(key, "t_us") == 0 || std::strcmp(key, "ch") == 0 || std::strcmp(key, "k") == 0 ||
        std::strcmp(key, "zone") == 0 || std::strcmp(key, "by") == 0)
      continue;
    const StateKey *rule = state_key(kind, key);
    if (options_->observer && rule != nullptr && !rule->observer)
      continue;
    if (!subject_->state(kind, slot_index, key, got, sizeof(got))) {
      if (rule != nullptr && rule->must) {
        diverge(Divergence::kState, 0, 0, slot.line, now_, now_);
        if (slot_index != 0)
          std::snprintf(report_->expected, sizeof(report_->expected), "zone %d %s=%s", slot_index, key, want);
        else
          std::snprintf(report_->expected, sizeof(report_->expected), "master %s=%s", key, want);
        std::snprintf(report_->got, sizeof(report_->got), "%s is not shown", key);
        return;
      }
      report_->states_not_exposed++;
      continue;
    }
    report_->states_compared++;
    if (std::strcmp(want, got) == 0)
      continue;
    // Still the value from before the change, inside the time the change may take to show.
    if (have_before && before.get_text(key, old, sizeof(old)) && std::strcmp(old, got) == 0)
      continue;
    // A value the trace does not have now. It may be one the trace is about to have: a
    // change the subject made a little sooner than the oracle. It is held until the trace
    // either gets there inside the tolerance or does not.
    Suspect *free_one = nullptr;
    bool known = false;
    for (Suspect &suspect : suspects_) {
      if (suspect.used && suspect.slot == slot_index && std::strcmp(suspect.key, key) == 0)
        known = true;
      else if (!suspect.used && free_one == nullptr)
        free_one = &suspect;
    }
    if (known)
      continue;
    if (free_one == nullptr || widest_early_ == 0) {
      diverge(Divergence::kState, 0, 0, slot.line, now_, now_);
      std::snprintf(report_->expected, sizeof(report_->expected), "%s %s=%s", kind, key, want);
      std::snprintf(report_->got, sizeof(report_->got), "%s=%s", key, got);
      return;
    }
    free_one->used = true;
    free_one->slot = slot_index;
    free_one->line = slot.line;
    free_one->at = now_;
    copy_text(free_one->key, sizeof(free_one->key), key);
    copy_text(free_one->want, sizeof(free_one->want), want);
    copy_text(free_one->got, sizeof(free_one->got), got);
  }
}

// Compare the decoded state with what the trace says it is at this moment.
void TraceWalker::sample() {
  if (options_->frames_only || failed())
    return;
  report_->samples++;
  if (in_region_) {
    // No oracle here. What the region requires is all that is asked.
    const char *at = region_require_;
    while (*at != '\0' && !failed()) {
      while (*at == ' ')
        at++;
      char key[32] = "", want[64] = "", got[64] = "";
      size_t used = 0;
      while (*at != '\0' && *at != '=' && *at != ' ' && used + 1 < sizeof(key))
        key[used++] = *at++;
      key[used] = '\0';
      if (*at != '=')
        break;
      at++;
      used = 0;
      while (*at != '\0' && *at != ' ' && used + 1 < sizeof(want))
        want[used++] = *at++;
      want[used] = '\0';
      const bool shown = subject_->state("master", 0, key, got, sizeof(got));
      report_->states_compared++;
      if (!shown || std::strcmp(want, got) != 0) {
        diverge(Divergence::kState, 0, 0, region_line_, now_, now_);
        copy_text(report_->rule, sizeof(report_->rule), region_id_);
        std::snprintf(report_->expected, sizeof(report_->expected), "master %s=%s", key, want);
        if (shown)
          std::snprintf(report_->got, sizeof(report_->got), "%s=%s", key, got);
        else
          std::snprintf(report_->got, sizeof(report_->got), "%s is not shown", key);
      }
    }
    return;
  }
  for (size_t slot = 0; slot < kSlots && !failed(); slot++)
    sample_slot(static_cast<int>(slot));
}

void TraceWalker::leave_instant() {
  if (instant_dirty_) {
    instant_dirty_ = false;
    sample();
  }
}

// One step of the subject's own time, no later than `limit`: a tick at the moment it asks
// for, or a look at the state on the cadence. False when nothing is due by then.
bool TraceWalker::step(us_t limit) {
  if (failed())
    return false;
  us_t wake = 0;
  const bool has_wake = subject_->next_wake(&wake);
  const bool wake_due = has_wake && wake <= limit;
  const bool sample_due = !options_->frames_only && next_sample_ <= limit;
  if (!wake_due && !sample_due) {
    if (limit > now_) {
      leave_instant();
      now_ = limit;
      serial_->now = now_;
      check_deadlines();
    }
    return false;
  }
  const bool do_wake = wake_due && (!sample_due || wake <= next_sample_);
  const us_t when = do_wake ? wake : next_sample_;
  if (when > now_) {
    leave_instant();
    now_ = when;
  }
  serial_->now = now_;
  if (do_wake) {
    subject_->tick(now_);
    after_subject();
    instant_dirty_ = true;
  } else {
    instant_dirty_ = false;
    sample();
    next_sample_ += sample_every_;
  }
  check_deadlines();
  return true;
}

void TraceWalker::advance(us_t to) {
  int guard = 0;
  while (step(to)) {
    if (++guard > 400000) {
      // A subject that keeps asking for a tick at a moment that has passed would hold the walk for ever.
      diverge(Divergence::kTrace, 0, 0, 0, now_, now_);
      copy_text(report_->got, sizeof(report_->got), "the subject asks for a tick again and again and does not move on");
      break;
    }
  }
}

void TraceWalker::apply_state(const JsonLine &line, int file_line) {
  int64_t zone = 0, t_us = 0;
  (void) line.get_int("zone", &zone);
  (void) line.get_int("t_us", &t_us);
  const size_t index = line.str_equals("k", "master") ? 0 : static_cast<size_t>(zone);
  if (index >= kSlots)
    return;
  char by[8] = "timer";
  (void) line.get_str("by", by, sizeof(by));
  const Tolerance *allowed = tolerance(by);
  if (!options_->frames_only) {
    // Inside a stretch with no oracle too: the clock moves with the trace, so that the
    // state taken in here is judged at its own time once the stretch is over.
    advance(t_us + shift_);
    if (now_ > floor_)
      floor_ = now_;
  }
  Slot &slot = slots_[index];
  std::memcpy(slot.prev, slot.text, slot.len);
  slot.prev_len = slot.used ? slot.len : 0;
  slot.used = true;
  slot.line = file_line;
  slot.late_until = now_ + (allowed != nullptr ? allowed->late : 0);
  instant_dirty_ = true;
  if (options_->frames_only || in_region_)
    return;
  // A value the subject showed a little early is right from now on.
  for (Suspect &suspect : suspects_) {
    char value[160];
    if (suspect.used && static_cast<size_t>(suspect.slot) == index && line.get_text(suspect.key, value, sizeof(value)) &&
        std::strcmp(value, suspect.got) == 0 && now_ - suspect.at <= (allowed != nullptr ? allowed->early : 0))
      suspect.used = false;
  }
}

void TraceWalker::expect_event(const JsonLine &line, int file_line) {
  char ev[24] = "";
  (void) line.get_str("ev", ev, sizeof(ev));
  if (!event_counts(ev)) {
    report_->events_ignored++;
    return;
  }
  report_->events_expected++;
  if (options_->frames_only || in_region_)
    return;
  int64_t t_us = 0;
  (void) line.get_int("t_us", &t_us);
  char by[8] = "timer";
  (void) line.get_str("by", by, sizeof(by));
  const Tolerance *allowed = tolerance(by);
  advance(t_us + shift_);
  if (now_ > floor_)
    floor_ = now_;
  if (wanted_count_ >= kEvents) {
    diverge(Divergence::kEvent, 0, 0, wanted_[0].line, wanted_[0].at, now_);
    copy_text(report_->expected, sizeof(report_->expected), wanted_[0].text);
    copy_text(report_->got, sizeof(report_->got), "no event");
    return;
  }
  Event &want = wanted_[wanted_count_++];
  want.at = now_;
  want.until = now_ + (allowed != nullptr ? allowed->late : 0);
  want.line = file_line;
  // The canonical form: every key that counts, in the order of the line, which is alphabetical.
  size_t used = 0;
  want.text[0] = '\0';
  for (size_t i = 0; i < line.field_count(); i++) {
    char key[48], value[200];
    if (!line.key_at(i, key, sizeof(key)) || !line.get_text(key, value, sizeof(value)))
      continue;
    if (std::strcmp(key, "t_ms") == 0 || std::strcmp(key, "t_us") == 0 || std::strcmp(key, "ch") == 0 || std::strcmp(key, "dir") == 0 ||
        std::strcmp(key, "k") == 0 || !event_key_counts(key))
      continue;
    const int wrote = std::snprintf(want.text + used, kEventText - used, "%s%s=%s", used != 0 ? " " : "", key, value);
    if (wrote < 0 || static_cast<size_t>(wrote) >= kEventText - used)
      break;
    used += static_cast<size_t>(wrote);
  }
  // An event the subject raised a little early is right if it was not too early.
  if (raised_count_ != 0 && now_ - raised_[0].at > (allowed != nullptr ? allowed->early : 0) && std::strcmp(raised_[0].text, want.text) == 0) {
    diverge(Divergence::kEvent, 0, 0, file_line, now_, raised_[0].at);
    copy_text(report_->expected, sizeof(report_->expected), want.text);
    std::snprintf(report_->got, sizeof(report_->got), "the same event, %lld ms before the trace has it",
                  static_cast<long long>((now_ - raised_[0].at) / 1000));
    return;
  }
  match_events();
}

// The first frame of the subject from `from` on that is not accounted for yet. With the
// prompt policy acknowledgements and other frames are two sequences, so only a frame of
// the wanted sort is a candidate.
int TraceWalker::candidate(bool want_ack, size_t from) const {
  const TraceLog &log = serial_->log();
  for (size_t i = from; i < log.frames(); i++) {
    if (taken_[i] != 0)
      continue;
    if (options_->ack_policy == AckPolicy::kPrompt && is_ack(log.bytes(log.frame(i))) != want_ack)
      continue;
    return static_cast<int>(i);
  }
  return -1;
}

// A frame the trace says a correct master sends here. Find it among what the subject sent,
// judge its bytes, its rate and its time, and re-base the rest of the trace on it.
void TraceWalker::expect_frame(const JsonLine &line, int file_line) {
  (void) line;
  if (next_expected_ >= expected_.frames() || expected_.frame(next_expected_).line != file_line) {
    diverge(Divergence::kTrace, 0, 0, file_line, 0, 0);
    copy_text(report_->got, sizeof(report_->got), "the two passes over the trace do not agree on which frames are expected");
    return;
  }
  const size_t e = next_expected_;
  const TraceItem &want = expected_.frame(e);
  const ByteView want_bytes = expected_.bytes(want);
  const TraceWindowRule &rule = windows_[expected_rule_[e]];
  const bool ack = is_ack(want_bytes);
  const bool prompt_ack = ack && options_->ack_policy == AckPolicy::kPrompt && rule.prompt;
  const us_t early = prompt_ack ? rule.prompt_early : rule.early;
  const us_t late = prompt_ack ? rule.prompt_late : rule.late;
  us_t due = want.at + shift_;
  if (rule.anchor[0] != '\0') {
    // Counted from the subject's own frame, not from the oracle's.
    const TraceWindowRule *anchor = window(rule.anchor);
    const us_t since = anchor_at_[anchor - windows_];
    if (since >= 0)
      due = since + rule.after;
  }
  const auto fill = [&](int index, us_t got_at) {
    report_->index = index;
    report_->trace_n = want.n;
    report_->line = want.line;
    report_->expected_at = due;
    report_->got_at = got_at;
    copy_text(report_->rule, sizeof(report_->rule), rule.rule);
  };

  int found = candidate(ack, 0);
  int guard = 0;
  while (found < 0 && step(due + late) && ++guard < 400000)
    found = candidate(ack, 0);
  if (found < 0 && !failed()) {
    // Not in its window. Run on a little: late is not the same finding as missing.
    while (found < 0 && step(due + late + options_->tail) && ++guard < 400000)
      found = candidate(ack, 0);
  }
  if (failed())
    return;
  if (found < 0) {
    diverge(Divergence::kMissing, static_cast<int>(e) + 1, want.n, want.line, due, due);
    fill(static_cast<int>(e) + 1, due);
    to_hex(want_bytes, report_->expected, sizeof(report_->expected));
    return;
  }
  const TraceLog &log = serial_->log();
  for (;;) {
    const TraceItem &sent = log.frame(static_cast<size_t>(found));
    const ByteView sent_bytes = log.bytes(sent);
    if (want_bytes.equals(sent_bytes)) {
      Divergence kind = Divergence::kNone;
      const us_t fed = expected_ack_of_[e] > 0 && static_cast<size_t>(expected_ack_of_[e]) < kTraceNumbers ? fed_at_[expected_ack_of_[e]] : -1;
      if (want.baud != 0 && sent.baud != want.baud)
        kind = Divergence::kFrameRate;
      else if (ack && expected_ack_of_[e] > 0 && (fed < 0 || sent.at < fed))
        kind = Divergence::kCausal;  // it left before the frame it answers had arrived
      else if (early >= 0 && sent.at < due - early)
        kind = Divergence::kEarly;
      else if (sent.at > due + late)
        kind = Divergence::kLate;
      else if (ack && fed >= 0 && sent.at - fed > limit("ack_never_later_us"))
        kind = Divergence::kLate;
      if (kind != Divergence::kNone) {
        diverge(kind, static_cast<int>(e) + 1, want.n, want.line, due, sent.at);
        fill(static_cast<int>(e) + 1, sent.at);
        to_hex(want_bytes, report_->expected, sizeof(report_->expected));
        to_hex(sent_bytes, report_->got, sizeof(report_->got));
        if (kind == Divergence::kFrameRate) {
          std::snprintf(report_->expected, sizeof(report_->expected), "%u baud", static_cast<unsigned>(want.baud));
          std::snprintf(report_->got, sizeof(report_->got), "%u baud", static_cast<unsigned>(sent.baud));
        } else if (kind == Divergence::kCausal) {
          std::snprintf(report_->expected, sizeof(report_->expected), "the acknowledgement of frame n=%d, after that frame has arrived",
                        expected_ack_of_[e]);
        }
        return;
      }
      taken_[found] = 1;
      report_->frames_matched++;
      next_expected_++;
      anchor_at_[expected_rule_[e]] = sent.at;
      if (!prompt_ack) {
        // The chain: what follows in the trace follows this frame as the subject sent it.
        const us_t at = sent.at > floor_ ? sent.at : floor_;
        shift_ = at - want.at;
        floor_ = at;
      }
      instant_dirty_ = true;
      return;
    }
    // Not the frame the trace has here.
    char named[28] = "";
    if (is_not_copied(sent_bytes, named, sizeof(named))) {
      diverge(Divergence::kForbidden, static_cast<int>(e) + 1, 0, want.line, sent.at, sent.at);
      fill(static_cast<int>(e) + 1, sent.at);
      copy_text(report_->rule, sizeof(report_->rule), named);
      to_hex(sent_bytes, report_->got, sizeof(report_->got));
      return;
    }
    if (is_ack(sent_bytes) && take_credit(false, sent.at)) {
      // An acknowledgement the oracle left out. The subject owed it, so it is no extra frame.
      taken_[found] = 1;
      report_->acks_added++;
      found = candidate(ack, 0);
      while (found < 0 && step(due + late + options_->tail) && ++guard < 400000)
        found = candidate(ack, 0);
      if (failed())
        return;
      if (found < 0) {
        diverge(Divergence::kMissing, static_cast<int>(e) + 1, want.n, want.line, due, due);
        fill(static_cast<int>(e) + 1, due);
        to_hex(want_bytes, report_->expected, sizeof(report_->expected));
        return;
      }
      continue;
    }
    const bool is_next = e + 1 < expected_.frames() && expected_.bytes(expected_.frame(e + 1)).equals(sent_bytes);
    int after = candidate(ack, static_cast<size_t>(found) + 1);
    // Whether the frame the trace wants comes right after this one decides between a frame
    // too many and a frame with other bytes. Wait for it inside its window.
    while (after < 0 && !failed() && step(due + late) && ++guard < 400000)
      after = candidate(ack, static_cast<size_t>(found) + 1);
    if (failed())
      return;
    const bool next_is = after >= 0 && log.bytes(log.frame(static_cast<size_t>(after))).equals(want_bytes);
    Divergence kind = Divergence::kContent;
    if (is_next && !next_is)
      kind = Divergence::kMissing;  // what came is the frame after: this one was left out
    else if (next_is)
      kind = Divergence::kExtra;  // the expected frame comes right after: this one is one too many
    diverge(kind, static_cast<int>(e) + 1, want.n, want.line, due, kind == Divergence::kMissing ? due : sent.at);
    fill(static_cast<int>(e) + 1, kind == Divergence::kMissing ? due : sent.at);
    if (kind == Divergence::kExtra) {
      report_->expected_at = sent.at;
      report_->trace_n = 0;
    } else {
      to_hex(want_bytes, report_->expected, sizeof(report_->expected));
    }
    if (kind != Divergence::kMissing)
      to_hex(sent_bytes, report_->got, sizeof(report_->got));
    if (kind == Divergence::kContent) {
      size_t at = 0;
      while (at < want_bytes.size && at < sent_bytes.size && want_bytes[at] == sent_bytes[at])
        at++;
      report_->byte_offset = static_cast<int>(at);
    }
    return;
  }
}

void TraceWalker::feed_frame(const JsonLine &line, int file_line, bool from_panel) {
  static uint8_t bytes[kTraceMaxFrame];
  size_t len = 0;
  int64_t t_us = 0, n = 0;
  (void) line.get_int("t_us", &t_us);
  (void) line.get_int("n", &n);
  if (!line.get_hex("hex", bytes, sizeof(bytes), &len)) {
    diverge(Divergence::kTrace, 0, 0, file_line, 0, 0);
    copy_text(report_->got, sizeof(report_->got), "a frame the walker cannot hold");
    return;
  }
  if (from_panel) {
    // fixm (MO-20): input first, then timers (core-contracts.md section 1, rule 3, "Order
    // in one loop pass"; visonic_hub.cpp polls the serial port before Core::tick). A frame
    // from the panel at the instant of the subject's wake is fed before that wake's tick.
    advance(t_us + shift_ - 1);
    if (!failed() && t_us + shift_ > now_) {
      leave_instant();
      now_ = t_us + shift_;
      check_deadlines();
    }
  } else {
    advance(t_us + shift_);
  }
  if (failed())
    return;
  if (now_ > floor_)
    floor_ = now_;
  serial_->now = now_;
  if (!from_panel) {
    subject_->on_master_frame(now_, ByteView(bytes, len));
    subject_->tick(now_);
    after_subject();
    instant_dirty_ = true;
    return;
  }
  bool flag = false;
  if (n > 0 && static_cast<size_t>(n) < kTraceNumbers)
    fed_at_[n] = now_;
  bool may = false;
  if (!options_->observer && line.get_bool("may_ack", &may) && may && owing_count_ < kOwing) {
    // It lost bytes on the wire: the subject's reader may complete it from what follows and
    // answer it, or not (ruling R-33). An answer to it is not one with no cause.
    owing_[(owing_head_ + owing_count_) % kOwing] = now_;
    owing_count_++;
  }
  if (!options_->observer && line.get_bool("wants_ack", &flag) && flag) {
    if (owing_count_ < kOwing) {
      owing_[(owing_head_ + owing_count_) % kOwing] = now_;
      owing_count_++;
    }
    char how[12] = "";
    if (line.get_str("unacked", how, sizeof(how))) {
      // The oracle never answered this frame. `handover`: the firmware must (ruling R-35).
      // Otherwise it may: an acknowledgement of it is not an extra frame.
      for (Credit &credit : credits_) {
        if (credit.used)
          continue;
        credit.used = true;
        credit.required = std::strcmp(how, "handover") == 0;
        credit.until = now_ + (credit.required ? limit("ack_owed_us") : limit("ack_never_later_us"));
        credit.line = file_line;
        break;
      }
    }
  }
  report_->frames_fed++;
  subject_->on_frame(now_, ByteView(bytes, len));
  subject_->tick(now_);
  after_subject();
  instant_dirty_ = true;
}

void TraceWalker::play_command(const JsonLine &line, int file_line) {
  static char cmd[64], args[200], wanted[64], origin_text[16];
  int64_t t_us = 0;
  (void) line.get_int("t_us", &t_us);
  if (!line.get_str("cmd", cmd, sizeof(cmd)))
    return;
  args[0] = '\0';
  (void) line.get_str("args", args, sizeof(args));
  CommandOrigin origin = CommandOrigin::kHomeAssistant;
  if (line.get_str("origin", origin_text, sizeof(origin_text)) && std::strcmp(origin_text, "cloud") == 0)
    origin = CommandOrigin::kCloud;
  advance(t_us + shift_);
  if (failed())
    return;
  if (now_ > floor_)
    floor_ = now_;
  serial_->now = now_;
  report_->commands++;
  if (options_->observer)
    return;  // the commands went to the master on the tapped line, not to an observer
  const char *frames = command_frames(cmd);
  const bool gated = frames[0] != '\0';
  if (gated)
    gated_commands_++;
  if (gated && options_->gate_off_command == gated_commands_) {
    // The same command with the gate of its origin off. No frame of it may leave, from the
    // instant of the command on: one sent in that instant before the call is no better.
    size_t mark = serial_->log().frames();
    while (mark > 0 && serial_->log().frame(mark - 1).at >= now_)
      mark--;
    const char *answered = subject_->command(now_, cmd, args, origin, false);
    subject_->tick(now_);
    after_subject();
    if (answered == nullptr || std::strcmp(answered, kGateOff) != 0) {
      diverge(Divergence::kGate, 0, 0, file_line, now_, now_);
      copy_text(report_->rule, sizeof(report_->rule), cmd);
      copy_text(report_->expected, sizeof(report_->expected), kGateOff);
      copy_text(report_->got, sizeof(report_->got), answered != nullptr ? answered : "no answer");
      return;
    }
    const us_t quiet_until = now_ + limit("gate_quiet_us");
    // From here the trace is no reference for state or events: the oracle's command went
    // through. Only the frames of this command are watched.
    in_region_ = true;
    region_id_[0] = region_forbid_[0] = region_expect_[0] = region_require_[0] = region_most_[0] = '\0';
    for (Suspect &suspect : suspects_)
      suspect.used = false;
    wanted_count_ = raised_count_ = 0;
    advance(quiet_until);
    const TraceLog &log = serial_->log();
    for (size_t i = mark; i < log.frames() && !failed(); i++) {
      if (!type_in(frames, log.bytes(log.frame(i))))
        continue;
      diverge(Divergence::kGate, static_cast<int>(i) + 1, 0, file_line, log.frame(i).at, log.frame(i).at);
      copy_text(report_->rule, sizeof(report_->rule), cmd);
      copy_text(report_->expected, sizeof(report_->expected), "no frame of this command: its gate is off");
      to_hex(log.bytes(log.frame(i)), report_->got, sizeof(report_->got));
    }
    report_->gate_checked = true;
    stop_ = true;
    return;
  }
  const char *answered = subject_->command(now_, cmd, args, origin, true);
  subject_->tick(now_);
  after_subject();
  instant_dirty_ = true;
  if (options_->frames_only || in_region_ || failed())
    return;
  if (!line.get_str("result", wanted, sizeof(wanted)))
    return;
  if (answered == nullptr || std::strcmp(wanted, answered) != 0) {
    diverge(Divergence::kResult, 0, 0, file_line, now_, now_);
    copy_text(report_->rule, sizeof(report_->rule), cmd);
    copy_text(report_->expected, sizeof(report_->expected), wanted);
    copy_text(report_->got, sizeof(report_->got), answered != nullptr ? answered : "no answer");
  }
}

// The region's `most`, "TT=N": the type and the count. False when the region has none.
bool TraceWalker::region_most(char *type, size_t cap, int *most) const {
  const char *eq = std::strchr(region_most_, '=');
  if (region_most_[0] == '\0' || eq == nullptr || static_cast<size_t>(eq - region_most_) + 1 > cap)
    return false;
  std::memcpy(type, region_most_, static_cast<size_t>(eq - region_most_));
  type[eq - region_most_] = '\0';
  *most = std::atoi(eq + 1);
  return true;
}

void TraceWalker::begin_region(const JsonLine &line, int file_line) {
  int64_t t_us = 0, frames = 0;
  (void) line.get_int("t_us", &t_us);
  (void) line.get_int("frames", &frames);
  // Up to the instant before: what the subject sends in the instant the stretch begins is
  // judged by the stretch's rules.
  advance(t_us + shift_ - 1);
  leave_instant();  // the state up to here is still the oracle's to judge
  if (failed())
    return;
  in_region_ = true;
  region_line_ = file_line;
  region_saw_expected_ = false;
  region_id_[0] = region_forbid_[0] = region_expect_[0] = region_require_[0] = '\0';
  (void) line.get_str("id", region_id_, sizeof(region_id_));
  (void) line.get_str("forbid", region_forbid_, sizeof(region_forbid_));
  (void) line.get_str("expect", region_expect_, sizeof(region_expect_));
  (void) line.get_str("require", region_require_, sizeof(region_require_));
  region_most_[0] = '\0';
  region_most_seen_ = 0;
  (void) line.get_str("most", region_most_, sizeof(region_most_));
  region_stop_ = line.str_equals("then", "stop");
  report_->regions++;
  report_->region_frames += static_cast<int>(frames);
  // What the subject sent up to now and the trace has not asked for yet stays to be judged.
  for (Suspect &suspect : suspects_)
    suspect.used = false;
  wanted_count_ = 0;
  raised_count_ = 0;
}

void TraceWalker::end_region(us_t at, int file_line) {
  (void) file_line;
  if (!in_region_)
    return;
  // The stretch ends at its own time, not at the last line that moved the clock inside it.
  if (at >= 0)
    advance(at + shift_ - 1);
  leave_instant();
  if (!failed() && region_expect_[0] != '\0' && !region_saw_expected_) {
    diverge(Divergence::kRequired, 0, 0, region_line_, now_, now_);
    copy_text(report_->rule, sizeof(report_->rule), region_id_);
    std::snprintf(report_->expected, sizeof(report_->expected), "at least one frame of type %s", region_expect_);
    copy_text(report_->got, sizeof(report_->got), "none");
  }
  in_region_ = false;
  // Frames and events of the stretch are done with. The state is compared again from the
  // next line on that changes it.
  for (size_t i = 0; i < serial_->log().frames(); i++)
    taken_[i] = 1;
  wanted_count_ = 0;
  raised_count_ = 0;
  for (Suspect &suspect : suspects_)
    suspect.used = false;
  for (Slot &slot : slots_)
    slot.prev_len = 0;
  instant_dirty_ = false;
  if (region_stop_)
    stop_ = true;
}

// Changes of the UART rate, as a sequence of their own, each against its window.
void TraceWalker::compare_rates() {
  const TraceLog &got = serial_->log();
  const TraceWindowRule *rule = window("T17");
  report_->rates_expected = static_cast<int>(rates_.rates());
  for (size_t i = 0; !failed() && (i < rates_.rates() || i < got.rates()); i++) {
    const bool have_want = i < rates_.rates();
    const bool have_sent = i < got.rates();
    if (!have_want && stop_)
      break;  // the walk ended early: what the subject did after that is not judged
    const TraceItem want = have_want ? rates_.rate(i) : TraceItem{};
    const TraceItem sent = have_sent ? got.rate(i) : TraceItem{};
    if (have_want && have_sent && want.baud == sent.baud && sent.at >= want.at - rule->early && sent.at <= want.at + rule->late)
      continue;
    diverge(Divergence::kRate, static_cast<int>(i) + 1, 0, want.line, have_want ? want.at : sent.at, have_sent ? sent.at : want.at);
    copy_text(report_->rule, sizeof(report_->rule), "T17");
    if (have_want)
      std::snprintf(report_->expected, sizeof(report_->expected), "%u baud", static_cast<unsigned>(want.baud));
    else
      copy_text(report_->expected, sizeof(report_->expected), "no change of rate");
    if (have_sent)
      std::snprintf(report_->got, sizeof(report_->got), "%u baud", static_cast<unsigned>(sent.baud));
    else
      copy_text(report_->got, sizeof(report_->got), "no change of rate");
  }
}

// The end of the file, or of what is walked of it.
void TraceWalker::finish() {
  if (failed())
    return;
  if (!stop_) {
    // Run on a little: a frame that is only late must be seen as late, and a state that
    // goes wrong after the last line must be seen at all.
    advance(floor_ + options_->tail);
    leave_instant();
    if (failed())
      return;
    const TraceLog &log = serial_->log();
    for (size_t i = 0; i < log.frames(); i++) {
      if (taken_[i] != 0)
        continue;
      const TraceItem &sent = log.frame(i);
      const ByteView bytes = log.bytes(sent);
      if (is_ack(bytes) && take_credit(false, sent.at)) {
        report_->acks_added++;
        continue;
      }
      char named[28] = "";
      const bool forbidden = is_not_copied(bytes, named, sizeof(named));
      diverge(forbidden ? Divergence::kForbidden : Divergence::kExtra, static_cast<int>(next_expected_) + 1, 0, 0, sent.at, sent.at);
      copy_text(report_->rule, sizeof(report_->rule), named);
      to_hex(bytes, report_->got, sizeof(report_->got));
      return;
    }
    if (!options_->frames_only) {
      if (wanted_count_ != 0) {
        diverge(Divergence::kEvent, 0, 0, wanted_[0].line, wanted_[0].at, now_);
        copy_text(report_->expected, sizeof(report_->expected), wanted_[0].text);
        copy_text(report_->got, sizeof(report_->got), "no event");
        return;
      }
      if (raised_count_ != 0) {
        diverge(Divergence::kEvent, 0, 0, 0, raised_[0].at, raised_[0].at);
        copy_text(report_->expected, sizeof(report_->expected), "no event");
        copy_text(report_->got, sizeof(report_->got), raised_[0].text);
        return;
      }
      for (const Suspect &suspect : suspects_) {
        if (!suspect.used)
          continue;
        diverge(Divergence::kState, 0, 0, suspect.line, suspect.at, suspect.at);
        std::snprintf(report_->expected, sizeof(report_->expected), "%s %s=%s", suspect.slot == 0 ? "master" : "zone", suspect.key,
                      suspect.want);
        std::snprintf(report_->got, sizeof(report_->got), "%s=%s", suspect.key, suspect.got);
        return;
      }
    }
  }
  compare_rates();
}

void TraceWalker::describe() {
  TraceReport &r = *report_;
  const double want_s = static_cast<double>(r.expected_at) / 1e6;
  const double got_s = static_cast<double>(r.got_at) / 1e6;
  const long long off_ms = static_cast<long long>((r.got_at - r.expected_at) / 1000);
  switch (r.kind) {
    case Divergence::kNone:
      std::snprintf(r.text, sizeof(r.text),
                    "%s: no divergence: %d of %d frames sent as the trace has them, %d fed, %d state values in %d looks, %d of %d events%s",
                    r.id, r.frames_matched, r.frames_expected, r.frames_fed, r.states_compared, r.samples, r.events_matched,
                    r.events_expected, r.parity ? "" : ". NOT A PARITY PASS: part of the judging was switched off");
      return;
    case Divergence::kMissing:
      std::snprintf(r.text, sizeof(r.text), "%s: MISSING frame %d (trace n=%d, line %d, rule %s), expected at %.6f s: %s. It was never sent",
                    r.id, r.index, r.trace_n, r.line, r.rule, want_s, r.expected);
      return;
    case Divergence::kExtra:
      std::snprintf(r.text, sizeof(r.text),
                    "%s: EXTRA frame at place %d, sent at %.6f s: %s. The trace has no such frame there", r.id, r.index, got_s,
                    r.got);
      return;
    case Divergence::kContent:
      std::snprintf(r.text, sizeof(r.text),
                    "%s: CONTENT of frame %d (trace n=%d, line %d) at %.6f s differs from byte %d: expected %s, got %s", r.id,
                    r.index, r.trace_n, r.line, want_s, r.byte_offset, r.expected, r.got);
      return;
    case Divergence::kEarly:
    case Divergence::kLate:
      std::snprintf(r.text, sizeof(r.text),
                    "%s: %s frame %d (trace n=%d, line %d, rule %s): due at %.6f s, sent at %.6f s, %lld ms %s, outside its window: %s",
                    r.id, r.kind == Divergence::kLate ? "LATE" : "EARLY", r.index, r.trace_n, r.line, r.rule, want_s, got_s,
                    off_ms < 0 ? -off_ms : off_ms, off_ms < 0 ? "early" : "late", r.expected);
      return;
    case Divergence::kFrameRate:
      std::snprintf(r.text, sizeof(r.text), "%s: RATE of frame %d (trace n=%d, line %d) at %.6f s: expected %s, sent at %s", r.id,
                    r.index, r.trace_n, r.line, want_s, r.expected, r.got);
      return;
    case Divergence::kRate:
      std::snprintf(r.text, sizeof(r.text), "%s: RATE CHANGE %d (line %d): expected %s at %.6f s, got %s at %.6f s", r.id, r.index,
                    r.line, r.expected, want_s, r.got, got_s);
      return;
    case Divergence::kState:
      std::snprintf(r.text, sizeof(r.text), "%s: STATE at %.6f s (line %d%s%s): expected %s, got %s", r.id, got_s, r.line,
                    r.rule[0] != '\0' ? ", " : "", r.rule, r.expected, r.got);
      return;
    case Divergence::kEvent:
      std::snprintf(r.text, sizeof(r.text), "%s: EVENT at %.6f s (line %d): expected %s, got %s", r.id, want_s, r.line, r.expected, r.got);
      return;
    case Divergence::kResult:
      std::snprintf(r.text, sizeof(r.text), "%s: RESULT of the command %s at %.6f s (line %d): expected %s, got %s", r.id, r.rule, want_s,
                    r.line, r.expected, r.got);
      return;
    case Divergence::kForbidden:
      std::snprintf(r.text, sizeof(r.text),
                    "%s: FORBIDDEN frame sent at %.6f s: %s. %s%s. A correct master does not send it (tests/scenarios/parity/not_copied.jsonl)",
                    r.id, got_s, r.got, r.expected[0] != '\0' ? "The region allows " : "It breaks the rule ",
                    r.expected[0] != '\0' ? r.expected : r.rule);
      return;
    case Divergence::kCausal:
      std::snprintf(r.text, sizeof(r.text), "%s: ACKNOWLEDGEMENT WITH NO CAUSE, frame %d of the subject, sent at %.6f s: %s. Expected %s",
                    r.id, r.index, got_s, r.got, r.expected);
      return;
    case Divergence::kRequired:
      std::snprintf(r.text, sizeof(r.text), "%s: REQUIRED and not done by %.6f s (line %d, %s): %s", r.id, got_s, r.line, r.rule,
                    r.expected);
      return;
    case Divergence::kGate:
      std::snprintf(r.text, sizeof(r.text), "%s: GATE of the command %s at %.6f s (line %d) was off: expected %s, got %s", r.id, r.rule,
                    want_s, r.line, r.expected, r.got);
      return;
    case Divergence::kObserver:
      std::snprintf(r.text, sizeof(r.text), "%s: AN OBSERVER WROTE to the line at %.6f s: %s", r.id, got_s, r.got);
      return;
    case Divergence::kTrace:
      std::snprintf(r.text, sizeof(r.text), "%s: the trace cannot be walked (line %d): %s", r.id, r.line, r.got);
      return;
  }
}

// What the trace expects of a correct master, read before the walk: the frames that are
// neither oracle only, nor marked as not to be copied, nor inside a stretch with no oracle.
bool TraceWalker::first_pass(const char *path) {
  alignas(JsonFile) static char storage[sizeof(JsonFile)];
  JsonFile *reader = new (storage) JsonFile(path);
  JsonLine line;
  static uint8_t bytes[kTraceMaxFrame];
  bool ok = reader->is_open() && reader->next(&line);
  bool region = false, stopped = false;
  while (ok && reader->next(&line)) {
    if (line.str_equals("ch", "note") && line.str_equals("k", "region")) {
      if (line.str_equals("ctl", "begin")) {
        region = true;
        stopped = stopped || line.str_equals("then", "stop");
      } else {
        region = false;
      }
      continue;
    }
    if (region || stopped || !line.str_equals("ch", "panel") || !line.str_equals("dir", "tx") || !line.has("hex"))
      continue;
    bool flag = false;
    if ((line.get_bool("oracle_only", &flag) && flag) || line.has("nc"))
      continue;
    int64_t t_us = 0, n = 0, baud = 0, ack_of = 0;
    size_t len = 0;
    char rule[12] = "";
    (void) line.get_int("t_us", &t_us);
    (void) line.get_int("n", &n);
    (void) line.get_int("baud", &baud);
    (void) line.get_int("ack_of", &ack_of);
    const size_t index = expected_.frames();
    // A B0 request whose tags the oracle sent in another order: compare the sorted form.
    ok = line.get_hex(line.has("cmp_hex") ? "cmp_hex" : "hex", bytes, sizeof(bytes), &len) &&
         expected_.add_frame(t_us, ByteView(bytes, len), static_cast<uint32_t>(baud), reader->line_number(), static_cast<int>(n));
    const TraceWindowRule *window_rule = line.get_str("w", rule, sizeof(rule)) ? window(rule) : nullptr;
    if (ok && window_rule == nullptr) {
      // Every frame is under a rule of the table. One that is not cannot be judged.
      diverge(Divergence::kTrace, 0, 0, reader->line_number(), 0, 0);
      std::snprintf(report_->got, sizeof(report_->got), "a frame with no timing rule, or with one that rules.jsonl does not have: '%s'", rule);
      ok = false;
      break;
    }
    if (ok) {
      expected_rule_[index] = static_cast<uint8_t>(window_rule - windows_);
      expected_ack_of_[index] = static_cast<int>(ack_of);
    }
  }
  ok = ok && !reader->failed();
  reader->~JsonFile();
  return ok;
}

bool TraceWalker::walk(const char *path, TraceSubject &subject, TraceSerial &serial, const TraceOptions &options,
                       TraceReport *report) {
  *report = TraceReport{};
  subject_ = &subject;
  serial_ = &serial;
  options_ = &options;
  report_ = report;
  now_ = shift_ = floor_ = 0;
  instant_dirty_ = false;
  stop_ = false;
  expected_.clear();
  rates_.clear();
  serial.reset();
  next_expected_ = scanned_ = 0;
  owing_head_ = owing_count_ = 0;
  not_copied_next_ = 0;
  expected_baud_ = 0;
  in_region_ = false;
  gated_commands_ = 0;
  wanted_count_ = raised_count_ = 0;
  std::memset(taken_, 0, sizeof(taken_));
  for (us_t &at : fed_at_)
    at = -1;
  for (us_t &at : anchor_at_)
    at = -1;
  for (Credit &credit : credits_)
    credit.used = false;
  for (NotCopied &entry : not_copied_)
    entry.len = 0;
  for (Slot &slot : slots_) {
    slot.used = false;
    slot.len = slot.prev_len = 0;
  }
  for (Suspect &suspect : suspects_)
    suspect.used = false;
  std::snprintf(report->id, sizeof(report->id), "trace");

  if (!load_rules(options.rules_path)) {
    diverge(Divergence::kTrace, 0, 0, 0, 0, 0);
    std::snprintf(report->got, sizeof(report->got), "the rules in %s cannot be used", options.rules_path);
    describe();
    return false;
  }
  sample_every_ = limit("state_sample_us");
  next_sample_ = limit("state_offset_us");

  alignas(JsonFile) static char storage[sizeof(JsonFile)];
  static FixtureCheck check;
  check = FixtureCheck{};
  JsonLine line;
  int64_t master_baud = 0;
  bool code_given = true;
  static uint8_t bytes[kTraceMaxFrame];
  static char text[400];

  if (!first_pass(path) && !failed()) {
    diverge(Divergence::kTrace, 0, 0, 0, 0, 0);
    copy_text(report->got, sizeof(report->got), "the file cannot be read as a trace, or holds more than the walker does");
  }
  report->frames_expected = static_cast<int>(expected_.frames());
  JsonFile *reader = new (storage) JsonFile(path);
  const auto unusable = [&](const char *why) {
    diverge(Divergence::kTrace, 0, 0, reader->line_number(), 0, 0);
    copy_text(report->got, sizeof(report->got), why);
  };
  if (!failed()) {
    if (!reader->is_open() || !reader->next(&line) || !check.header(line) || !line.str_equals("kind", "scenario")) {
      unusable(reader->is_open() ? "it has no scenario header" : "the file cannot be opened");
    } else {
      (void) line.get_str("id", report->id, sizeof(report->id));
      (void) line.get_int("master_baud", &master_baud);
      (void) line.get_bool("download_code_given", &code_given);
      // The cadence the oracle looked at its state on is the trace's to say.
      int64_t every = 0, offset = 0;
      if (line.get_int("state_sample_us", &every) && line.get_int("state_offset_us", &offset) && every > 0) {
        if (every != sample_every_ || offset != next_sample_)
          unusable("the trace was sampled on another cadence than rules.jsonl gives");
      } else {
        unusable("the header does not say on what cadence the state was sampled: record the trace again");
      }
    }
  }
  while (!failed() && !stop_ && reader->next(&line)) {
    if (!check.body(line)) {
      unusable(check.error());
      break;
    }
    report->lines++;
    const int file_line = reader->line_number();
    int64_t t_us = 0;
    (void) line.get_int("t_us", &t_us);
    report->length = t_us;
    bool flag = false;
    const bool oracle_only = line.get_bool("oracle_only", &flag) && flag;
    const bool not_copied = line.has("nc");
    const bool is_tx = line.str_equals("dir", "tx");
    size_t len = 0;

    if (line.str_equals("ch", "panel")) {
      if (line.str_equals("k", "link")) {
        // The master's own acts on its port. A close is not an act a UART of the firmware
        // has: from a close to the next open the trace simply holds no frame.
        int64_t baud = 0;
        (void) line.get_int("baud", &baud);
        if (line.str_equals("ctl", "open")) {
          for (us_t &at : anchor_at_)
            at = -1;  // a new start: nothing of the start before is an anchor
          owing_count_ = 0;
          for (Credit &credit : credits_)
            credit.used = false;
        }
        // An observer follows the rate of the line too: a tap at the wrong rate decodes nothing.
        if ((line.str_equals("ctl", "open") || line.str_equals("ctl", "baud")) && baud != 0 &&
            static_cast<uint32_t>(baud) != expected_baud_) {
          expected_baud_ = static_cast<uint32_t>(baud);
          if (!rates_.add_rate(t_us + shift_, expected_baud_, file_line))
            unusable("more changes of rate than the walker holds");
        }
        continue;
      }
      if (!line.has("hex"))
        continue;
      if (options.observer) {
        // A tap sees everything that is on the line, whoever sent it and whatever a master
        // of ours would have done instead.
        if (is_tx) {
          feed_frame(line, file_line, false);
        } else if (line.get_bool("heard", &flag) && !flag) {
          report->not_heard++;
        } else {
          feed_frame(line, file_line, true);
        }
        continue;
      }
      if (oracle_only) {
        report->oracle_only++;  // not expected, and its reply is not fed: the firmware never asks
        continue;
      }
      if (not_copied) {
        // The oracle broke a rule here. A correct master does not send this frame, so the
        // panel does not answer it. Remember the frame: a subject that does send it has failed.
        report->not_copied++;
        if (is_tx && line.get_hex("hex", bytes, sizeof(bytes), &len) && len > 2 && !is_ack(ByteView(bytes, len))) {
          NotCopied &entry = not_copied_[not_copied_next_++ % kNotCopied];
          entry.len = len;
          std::memcpy(entry.bytes, bytes, len);
          entry.rule[0] = '\0';
          (void) line.get_str("nc", entry.rule, sizeof(entry.rule));
        }
        continue;
      }
      if (is_tx) {
        if (!in_region_)
          expect_frame(line, file_line);
        continue;
      }
      if (line.get_bool("heard", &flag) && !flag) {
        report->not_heard++;  // the master's port was closed: it never saw this frame
        continue;
      }
      if (in_region_ && line.has("re"))
        continue;  // the answer to a frame of the oracle's that nobody is held to send here
      feed_frame(line, file_line, true);
      continue;
    }
    if (line.str_equals("ch", "note")) {
      if (line.str_equals("k", "region")) {
        if (options.observer)
          continue;  // an observer sends nothing, so the oracle is a reference all the way
        if (line.str_equals("ctl", "begin"))
          begin_region(line, file_line);
        else
          end_region(t_us, file_line);
        continue;
      }
      if (!line.str_equals("k", "script") || !line.get_str("text", text, sizeof(text)))
        continue;
      if (starts_with(text, "host: start the master")) {
        const char *saved = std::strstr(text, "saved baud ");
        const uint32_t baud = saved != nullptr ? static_cast<uint32_t>(std::strtoul(saved + 11, nullptr, 10))
                                               : static_cast<uint32_t>(master_baud);
        advance(t_us + shift_);
        if (now_ > floor_)
          floor_ = now_;
        report->starts++;
        serial.now = now_;
        subject.start(now_, baud, code_given);
        subject.tick(now_);
        after_subject();
        instant_dirty_ = true;
      } else if (starts_with(text, "host: stop the master")) {
        advance(t_us + shift_);
        if (now_ > floor_)
          floor_ = now_;
        serial.now = now_;
        subject.stop(now_);
        after_subject();
        instant_dirty_ = true;
      }
      continue;
    }
    if (line.str_equals("ch", "host")) {
      if (oracle_only) {
        report->oracle_only++;  // a command the firmware does not have, or an event of one
        continue;
      }
      if (is_tx)
        expect_event(line, file_line);
      else if (line.str_equals("k", "command"))
        play_command(line, file_line);
      continue;
    }
    if (line.str_equals("ch", "state") && (line.str_equals("k", "master") || line.str_equals("k", "zone"))) {
      if (reader->text_len() >= kLineText) {
        unusable("a state line longer than the walker holds");
        break;
      }
      int64_t zone = 0;
      (void) line.get_int("zone", &zone);
      const size_t index = line.str_equals("k", "master") ? 0 : static_cast<size_t>(zone);
      if (index >= kSlots) {
        unusable("a zone number the walker does not hold");
        break;
      }
      apply_state(line, file_line);
      // apply_state has moved the line before into `prev`. Now take this one in.
      std::memcpy(slots_[index].text, reader->text(), reader->text_len());
      slots_[index].len = reader->text_len();
    }
  }
  if (!failed() && reader->failed())
    unusable(reader->error());
  if (!failed() && in_region_)
    end_region(-1, 0);
  finish();
  reader->~JsonFile();
  report->shift = shift_;
  report->frames_sent = static_cast<int>(serial.log().frames());
  report->parity = report->kind == Divergence::kNone && !options.frames_only && !report->gate_checked;
  describe();
  return report->ok();
}

}  // namespace vt

#endif  // !VT_BAREMETAL
