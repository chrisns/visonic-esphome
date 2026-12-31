#include "vh_narrator.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "vh_surface.h"

namespace esphome::visonic {

using vcore::AlarmKind;
using vcore::Command;
using vcore::CommandRequest;
using vcore::ms_t;
using vcore::Origin;
using vcore::PanelEvent;
using vcore::PanelView;
using vcore::PanelWord;

namespace {

// The start of the window in which a named panel event explains a change at `at`. The
// clock starts near 0 at boot: never below it.
ms_t before_(ms_t at) { return at > AlarmNarrator::kWhoBeforeMs ? at - AlarmNarrator::kWhoBeforeMs : 0; }

bool arming(PanelWord w) { return w == PanelWord::kArmingHome || w == PanelWord::kArmingAway; }
bool entry(PanelWord w) { return w == PanelWord::kEntryDelay || w == PanelWord::kEntryDelayInstant; }
bool armed_home(PanelWord w) {
  return w == PanelWord::kArmedHome || w == PanelWord::kArmedHomeBypass || w == PanelWord::kArmedHomeInstant;
}
bool armed_away(PanelWord w) {
  return w == PanelWord::kArmedAway || w == PanelWord::kArmedAwayBypass || w == PanelWord::kArmedAwayInstant;
}
bool armed(PanelWord w) { return armed_home(w) || armed_away(w); }

const char *mode_of(PanelWord w) {
  if (w == PanelWord::kArmingHome || armed_home(w))
    return "home";
  if (w == PanelWord::kArmingAway || armed_away(w))
    return "away";
  return "";
}

// An alarm-class event that is an alarm in itself (MO-08's rule): the burglary codes, the
// tamper alarm (8, 9), panic, fire, emergency, gas and flood. Not a plain tamper report
// (6, 7, PIR mask, repeater and keypad tamper) nor a temperature alert: the panel reports
// those while armed without sounding, and they would hold an alarm open until the disarm.
bool sounds_(unsigned code) {
  const EventClassOf cls = event_class(code);
  if (cls.cls == EventClass::kTamper)
    return code == 8 || code == 9;
  return cls.cls != EventClass::kTemperature;
}

}  // namespace

const char *who_of_device(uint8_t name_code) {
  char name[24];
  unsigned zone = 0;
  device_name(name_code, name, sizeof(name), &zone);
  if (std::strncmp(name, "User", 4) == 0)
    return "user";
  if (std::strncmp(name, "Fob", 3) == 0)
    return "keyfob";
  if (std::strncmp(name, "Pad", 3) == 0 || std::strncmp(name, "2Pad", 4) == 0)
    return "keypad";
  if (std::strncmp(name, "PTag", 4) == 0)
    return "tag";
  if (std::strncmp(name, "P-LINK", 6) == 0)
    return "powerlink";
  if (zone != 0)
    return "zone";
  return "panel";
}

// ---------------------------------------------------------------------------- inputs

void AlarmNarrator::note_command(const CommandRequest &request, ms_t now) {
  Own *own = vcore::is_arm(request.command) ? &own_arm_ : request.command == Command::kDisarm ? &own_disarm_ : nullptr;
  if (own == nullptr)
    return;
  own->have = true;
  own->origin = request.origin;
  own->at = now;
}

void AlarmNarrator::drop_command(const CommandRequest &request) {
  if (vcore::is_arm(request.command))
    own_arm_.have = false;
  else if (request.command == Command::kDisarm)
    own_disarm_.have = false;
}

void AlarmNarrator::note_panel_event(const PanelEvent &event, ms_t now) {
  const EventClassOf cls = event_class(event.event_code);
  if (event.name_code != 0 && (cls.cls == EventClass::kArm || cls.cls == EventClass::kDisarm)) {
    Named &named = cls.cls == EventClass::kArm ? named_arm_ : named_disarm_;
    named.have = true;
    named.name_code = event.name_code;
    named.at = now;
  }
  if (!event_is_alarm_cause(event.event_code))
    return;
  latched_.have = true;
  latched_.code = event.event_code;
  latched_.name_code = event.name_code;
  latched_.at = now;
  latched_.wall = event.time.valid ? event.time : wall_;
  // MO-10: the panel sends a Delay Alarm with the end of an exit delay when nothing was
  // breached. It is no alarm's cause.
  latched_suspect_ = event.event_code == 3 && armed_seen_ && now - armed_at_ <= kExitEndDelayAlarmMs;
  // MO-08: when the event leaves before the status at the end of an entry delay, the word
  // reads triggered only once the status follows (parity.md D21; pyvisonic never shows it).
  // An alarm-class event in an entry delay, or while armed, is an alarm all the same: the
  // push must not wait for the word, which may never come. Not a Delay Alarm
  // while plainly armed: a delay zone starts the entry delay first, and a real panel may send
  // the exit delay's own Delay Alarm later than the 3 s the mock shows (MO-10).
  // Nor a report that is no alarm in itself: a zone or keypad tamper, a PIR mask, a
  // temperature alert. The panel shows triggered when it sounds for one.
  if (!latched_suspect_ && sounds_(event.event_code) && (entry(word_) || (armed(word_) && event.event_code != 3)))
    event_alarm_ = true;
}

void AlarmNarrator::note_zone_open(uint8_t zone, ms_t now) {
  open_zone_ = zone;
  open_at_ = now;
}

void AlarmNarrator::note_zone_trigger(uint8_t zone, ms_t now) {
  trigger_zone_ = zone;
  trigger_at_ = now;
}

AlarmNarrator::Cause AlarmNarrator::fallback_cause_(const Told &told) const {
  Cause cause;
  const char *kind = "";
  switch (told.alarm) {
    case AlarmKind::kPanic:
      kind = "Panic";
      break;
    case AlarmKind::kFire:
      kind = "Fire";
      break;
    case AlarmKind::kEmergency:
      kind = "Emergency";
      break;
    case AlarmKind::kGas:
      kind = "Gas";
      break;
    case AlarmKind::kFlood:
      kind = "Flood";
      break;
    case AlarmKind::kNone:
    case AlarmKind::kIntruder:
    case AlarmKind::kTamper:
      break;
  }
  if (kind[0] != '\0') {
    cause.have = true;
    cause.text = kind;
  } else if (trigger_zone_ != 0 && trigger_at_ + kEntryZoneMs >= told.at) {
    cause.have = true;
    cause.text = "Zone triggered";
    cause.name_code = trigger_zone_;  // device numbers 1 to 64 are the zones
    cause.at = trigger_at_;
  }
  return cause;
}

// ---------------------------------------------------------------------------- the pass

bool AlarmNarrator::alarm_on_(const PanelView &view) const {
  if (view.word == PanelWord::kTriggered || event_alarm_)
    return true;
  switch (view.alarm) {
    case AlarmKind::kPanic:
    case AlarmKind::kFire:
    case AlarmKind::kEmergency:
    case AlarmKind::kGas:
    case AlarmKind::kFlood:
      return true;
    case AlarmKind::kNone:
    case AlarmKind::kIntruder:  // MO-10: kept after a Delay Alarm with no breach
    case AlarmKind::kTamper:
      return false;
  }
  return false;
}

AlarmNarrator::Told AlarmNarrator::make_(Kind kind, const PanelView &view, ms_t now) const {
  Told t;
  t.kind = kind;
  t.at = now;
  t.word = view.word;
  t.from = word_;
  t.alarm = view.alarm;
  t.wall = wall_;
  return t;
}

void AlarmNarrator::step(const PanelView &view, bool link, ms_t now) {
  if (!link) {
    // Tell what waits, as it stands, and start again from a new baseline.
    if (based_)
      resolve_(now, true);
    based_ = false;
    event_alarm_ = false;
    return;
  }
  if (!based_) {
    if (view.word == PanelWord::kUnknown)
      return;
    based_ = true;
    word_ = view.word;
    siren_ = view.siren;
    alarm_ = alarm_on_(view);
    return;
  }

  // An alarm told from its event alone is handed to the word once the panel shows triggered
  // (it then ends when the siren stops, like any other), else it ends with the disarm.
  if (view.word == PanelWord::kDisarmed || view.word == PanelWord::kTriggered)
    event_alarm_ = false;
  // The siren first, then the alarm, then the panel word: a disarm during an alarm reads
  // siren_off, alarm_cancelled, disarmed.
  if (view.siren != siren_) {
    siren_ = view.siren;
    queue_(make_(siren_ ? Kind::kSirenOn : Kind::kSirenOff, view, now));
  }
  const bool on = alarm_on_(view);
  if (on && !alarm_) {
    alarm_ = true;
    Told t = make_(Kind::kTriggered, view, now);
    if (latched_.have && !latched_suspect_ && now - latched_.at <= kCauseFreshMs) {
      t.cause = latched_;
    } else {
      t.need = Need::kCause;
      t.until = now + kCauseWaitMs;
    }
    queue_(t);
  } else if (!on && alarm_) {
    alarm_ = false;
    Told t = make_(Kind::kAlarmCancelled, view, now);
    t.reason = view.word == PanelWord::kDisarmed ? "disarmed" : !view.siren ? "siren_stopped" : "cleared";
    t.cause = episode_;
    queue_(t);
  }

  const PanelWord was = word_;
  const PanelWord w = view.word;
  if (w != was) {
    word_ = w;
    if (arming(w) && !arming(was)) {
      Told t = make_(Kind::kExitDelay, view, now);
      t.from = was;
      if (!own_who_(true, now, &t.who))
        (void) panel_who_(true, before_(now), &t.who);
      exit_who_ = t.who;
      queue_(t);
    } else if (entry(w) && !entry(was)) {
      Told t = make_(Kind::kEntryDelay, view, now);
      t.from = was;
      if (open_zone_ != 0 && now - open_at_ <= kEntryZoneMs)
        t.zone = open_zone_;
      queue_(t);
    } else if (armed(w) && (was == PanelWord::kDisarmed || arming(was) ||
                            (armed(was) && armed_home(w) != armed_home(was)))) {
      armed_seen_ = true;
      armed_at_ = now;
      // A Delay Alarm that came just before the armed status is the exit delay's, too.
      if (latched_.have && latched_.code == 3 && now - latched_.at <= kExitEndDelayAlarmMs)
        latched_suspect_ = true;
      Told t = make_(Kind::kArmed, view, now);
      t.from = was;
      t.arm = true;
      // The end of our own exit delay: the arm was ours (the panel names the build's user
      // slot, as for a keypad arm with that code).
      const bool ours =
          arming(was) && (std::strcmp(exit_who_.who, "ha") == 0 || std::strcmp(exit_who_.who, "cloud") == 0 ||
                             std::strcmp(exit_who_.who, "apple_home") == 0 || std::strcmp(exit_who_.who, "web") == 0);
      if (ours)
        t.who = exit_who_;
      else if (!own_who_(true, now, &t.who) && !panel_who_(true, before_(now), &t.who)) {
        t.need = Need::kWho;
        t.until = now + kWhoWaitMs;
      }
      queue_(t);
    } else if (w == PanelWord::kDisarmed &&
               (armed(was) || arming(was) || entry(was) || was == PanelWord::kTriggered)) {
      Told t = make_(Kind::kDisarmed, view, now);
      t.from = was;
      t.arm = false;
      if (!own_who_(false, now, &t.who) && !panel_who_(false, before_(now), &t.who)) {
        t.need = Need::kWho;
        t.until = now + kWhoWaitMs;
      }
      queue_(t);
    }
  }
  resolve_(now, false);
}

bool AlarmNarrator::own_who_(bool arm, ms_t now, Who *out) {
  Own &own = arm ? own_arm_ : own_disarm_;
  if (!own.have || now - own.at > kOwnCommandMs)
    return false;
  out->who = own.origin == Origin::kCloud  ? "cloud"
             : own.origin == Origin::kHome ? "apple_home"
             : own.origin == Origin::kWeb  ? "web"
                                           : "ha";
  out->origin = origin_text(own.origin);
  out->named = false;
  // Used once: a keypad disarm a few seconds later is not ours.
  own.have = false;
  return true;
}

void AlarmNarrator::who_name_(const Who &who, char *out, size_t cap) {
  out[0] = '\0';
  if (who.origin != nullptr)
    std::snprintf(out, cap, "%s", who.origin);
  else if (who.named)
    device_name(who.name_code, out, cap, nullptr);
}

bool AlarmNarrator::panel_who_(bool arm, ms_t since, Who *out) const {
  const Named &named = arm ? named_arm_ : named_disarm_;
  if (!named.have || named.at < since)
    return false;
  out->who = who_of_device(named.name_code);
  out->origin = nullptr;
  out->named = true;
  out->name_code = named.name_code;
  return true;
}

// ---------------------------------------------------------------------------- telling

void AlarmNarrator::queue_(const Told &told) {
  if (count_ == kCap) {
    // Full: the oldest is told as it stands to make room. Not reached in practice: at most
    // one record waits at a time, for 3 s.
    tell_(queue_buf_[head_]);
    head_ = (head_ + 1) % kCap;
    count_--;
  }
  queue_buf_[(head_ + count_) % kCap] = told;
  count_++;
}

void AlarmNarrator::resolve_(ms_t now, bool flush) {
  while (count_ > 0) {
    Told &t = queue_buf_[head_];
    if (t.need == Need::kWho) {
      if (panel_who_(t.arm, before_(t.at), &t.who) || own_who_(t.arm, now, &t.who) || flush || now >= t.until)
        t.need = Need::kNone;
    } else if (t.need == Need::kCause) {
      if (latched_.have && !latched_suspect_ && latched_.at + kCauseFreshMs >= t.at) {
        t.cause = latched_;
        t.need = Need::kNone;
      } else if (flush || now >= t.until) {
        t.cause = fallback_cause_(t);
        t.need = Need::kNone;
      }
    }
    if (t.need != Need::kNone)
      return;  // in order: nothing behind it is told first
    if (t.kind == Kind::kTriggered) {
      episode_ = t.cause;
      publish_cause_(t.cause);
    } else if (t.kind == Kind::kAlarmCancelled) {
      // The end of the alarm told just before it in the queue: its cause may have come
      // after this record was queued (a disarm during the cause wait).
      t.cause = episode_;
    }
    tell_(t);
    head_ = (head_ + 1) % kCap;
    count_--;
  }
}

void AlarmNarrator::publish_cause_(const Cause &cause) {
  unsigned zone = 0;
  if (cause.have) {
    device_name(cause.name_code, source_text_, sizeof(source_text_), &zone);
    std::snprintf(cause_text_, sizeof(cause_text_), "%s", cause.text != nullptr ? cause.text : event_text(cause.code));
  } else {
    std::snprintf(source_text_, sizeof(source_text_), "%s", "");
    std::snprintf(cause_text_, sizeof(cause_text_), "%s", "Unknown");
  }
  // The zone and the source first: an automation on the cause sees them already.
  entities_.number(Ent::kAlarmZone, zone != 0 ? static_cast<float>(zone) : NAN);
  entities_.text(Ent::kAlarmSource, source_text_);
  entities_.text(Ent::kAlarmCause, cause_text_);
}

void AlarmNarrator::zone_name_(uint8_t zone, char *out, size_t cap) const {
  if (model_ != nullptr && model_->zone_label(zone, out, cap))
    return;
  device_name(zone, out, cap, nullptr);
}

void AlarmNarrator::tell_(const Told &t) {
  static const char *const kTypes[] = {"exit_delay",     "entry_delay", "armed",    "disarmed",
                                       "triggered", "alarm_cancelled", "siren_on", "siren_off"};
  char seconds[12] = "";
  char zone[12] = "";
  char name[40] = "";
  char code[12] = "";
  char when[32] = "";
  const char *who = "";
  const char *cause = "";
  const char *mode = "";
  vcore::WallTime wall = t.wall;
  switch (t.kind) {
    case Kind::kExitDelay: {
      mode = mode_of(t.word);
      uint16_t s = 0;
      if (model_ != nullptr && model_->exit_delay_s(&s))
        std::snprintf(seconds, sizeof(seconds), "%u", static_cast<unsigned>(s));
      else if (options_.exit_delay_s != 0)
        std::snprintf(seconds, sizeof(seconds), "%u", static_cast<unsigned>(options_.exit_delay_s));
      who = t.who.who;
      who_name_(t.who, name, sizeof(name));
      break;
    }
    case Kind::kEntryDelay: {
      uint16_t s = 0;
      if (model_ != nullptr && model_->zone_entry_delay_s(t.zone, &s))
        std::snprintf(seconds, sizeof(seconds), "%u", static_cast<unsigned>(s));
      else if (options_.entry_delay_s != 0)
        std::snprintf(seconds, sizeof(seconds), "%u", static_cast<unsigned>(options_.entry_delay_s));
      if (t.zone != 0) {
        std::snprintf(zone, sizeof(zone), "%u", static_cast<unsigned>(t.zone));
        zone_name_(t.zone, name, sizeof(name));
      }
      break;
    }
    case Kind::kArmed:
      mode = mode_of(t.word);
      who = t.who.who;
      who_name_(t.who, name, sizeof(name));
      break;
    case Kind::kDisarmed:
      who = t.who.who;
      who_name_(t.who, name, sizeof(name));
      break;
    case Kind::kTriggered:
    case Kind::kAlarmCancelled:
      if (t.cause.have) {
        unsigned z = 0;
        device_name(t.cause.name_code, name, sizeof(name), &z);
        if (z != 0) {
          std::snprintf(zone, sizeof(zone), "%u", z);
          zone_name_(static_cast<uint8_t>(z), name, sizeof(name));
        }
        if (t.cause.text != nullptr) {
          cause = t.cause.text;
        } else {
          std::snprintf(code, sizeof(code), "%u", static_cast<unsigned>(t.cause.code));
          cause = event_text(t.cause.code);
        }
        if (t.kind == Kind::kTriggered && t.cause.wall.valid)
          wall = t.cause.wall;
      } else {
        cause = "Unknown";
      }
      break;
    case Kind::kSirenOn:
    case Kind::kSirenOff:
      break;
  }
  iso_time(wall, when, sizeof(when));
  const EventField fields[] = {
      {"type", kTypes[static_cast<size_t>(t.kind)]},
      {"state", panel_word_text(t.word)},
      {"from", panel_word_text(t.from)},
      {"mode", mode},
      {"seconds", seconds},
      {"zone", zone},
      {"name", name},
      {"who", who},
      {"cause", cause},
      {"cause_code", code},
      {"alarm_type", alarm_kind_text(t.alarm)},
      {"reason", t.reason},
      {"time", when},
  };
  events_.fire("esphome.visonic_alarm_event", fields, sizeof(fields) / sizeof(fields[0]));
}

}  // namespace esphome::visonic
