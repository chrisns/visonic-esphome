#pragma once
// The alarm narrator: turns changes of the panel state into the bus event
// `esphome.visonic_alarm_event` (ha-surface.md 8.8), one per thing a person is told about:
// an exit or entry delay starting, an arm or disarm and who did it, an alarm and its cause,
// the end of an alarm, the siren. It also keeps the three `Alarm cause` entities, so that
// a push sent on the alarm state can still name the cause when the event was missed.
//
// What it reads: the panel view the surface reads, the raw panel events before the
// surface's 1 s coalescing (so the cause is latched the moment it arrives, whichever of
// the status and the event frame came first), the firmware's own commands, and zone
// openings. It holds a few fixed records and no heap.
//
// The rules (each pinned by tests/ha6/test_narrator.cpp):
//   * The first panel word after the link comes up is the baseline: nothing is told about
//     it. A restart while armed is not an arm.
//   * Who: the firmware's own arm or disarm of the last 20 s wins (`ha` or `cloud`). Then a
//     panel event of the same kind with a named source (User NN, Fob NN, Pad NN) from the
//     last 3 s, or the next 2 s: an arm or disarm waits up to 2 s for one. An exit delay
//     never waits (the panel names its user only when the delay ends).
//   * Cause: the first alarm-class event of an alarm. One latched in the 30 s before the
//     alarm counts, except a Delay Alarm that came with the end of an exit delay (the panel
//     sends one when nothing was breached, MO-10). With no fresh cause the alarm waits up to
//     3 s for one, then is told with cause `Unknown`.
//   * An alarm is the word `triggered`, or an alarm type other than intruder (fire, panic,
//     emergency, gas, flood: the panel never shows those as triggered, MO-11 and MO-38), or
//     an alarm-class event while armed or in an entry delay that is not the exit delay's own
//     Delay Alarm (MO-08: when the event leaves first, triggered waits for the status).
//     It ends when none holds (that last one at the disarm): `alarm_cancelled`, with the reason.
//   * With no alarm-class event by the end of the cause wait, the cause is the alarm type
//     (`Panic`, `Fire`, ...) or a zone trigger report from the 10 s before (`Zone triggered`).

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_panel_model.h"
#include "vh_text.h"

namespace esphome::visonic {

class EntitySink;
class EventSink;

struct NarratorOptions {
  // The panel's delays in seconds, from the build's YAML. 0: not known, sent empty. The
  // delays the start-up download read win over these (attach_model).
  uint16_t exit_delay_s = 0;
  uint16_t entry_delay_s = 0;
};

class AlarmNarrator {
 public:
  static constexpr vcore::ms_t kOwnCommandMs = 20000;
  static constexpr vcore::ms_t kWhoBeforeMs = 3000;
  static constexpr vcore::ms_t kWhoWaitMs = 2000;
  static constexpr vcore::ms_t kCauseFreshMs = 30000;
  static constexpr vcore::ms_t kCauseWaitMs = 3000;
  static constexpr vcore::ms_t kExitEndDelayAlarmMs = 3000;
  static constexpr vcore::ms_t kEntryZoneMs = 10000;

  AlarmNarrator(EventSink &events, EntitySink &entities) : events_(events), entities_(entities) {}

  void configure(const NarratorOptions &options) { options_ = options; }
  // Start-up download: the model whose download gives the delays and the zones' own names. The
  // `seconds` of a countdown is the downloaded delay when known, else the YAML's; the `name`
  // of a zone is the panel's text for it when known, else its device name (Z01).
  void attach_model(const vcore::PanelModel *model) { model_ = model; }
  // The wall clock of this pass (the `time` field). Not valid: sent empty.
  void set_wall(vcore::WallTime wall) { wall_ = wall; }

  // A command of the firmware's own went to the panel (the desk took it), or failed.
  void note_command(const vcore::CommandRequest &request, vcore::ms_t now);
  void drop_command(const vcore::CommandRequest &request);
  // A raw panel event, before coalescing.
  void note_panel_event(const vcore::PanelEvent &event, vcore::ms_t now);
  // A zone opened or was tripped.
  void note_zone_open(uint8_t zone, vcore::ms_t now);
  // A zone trigger report (B0 13): the cause of an alarm that brings no event (MO-35).
  void note_zone_trigger(uint8_t zone, vcore::ms_t now);
  // Once per loop pass, after the surface has published the panel entities.
  void step(const vcore::PanelView &view, bool link, vcore::ms_t now);

  // For the tests.
  size_t pending() const { return count_; }

 private:
  enum class Kind : uint8_t {
    kExitDelay,
    kEntryDelay,
    kArmed,
    kDisarmed,
    kTriggered,
    kAlarmCancelled,
    kSirenOn,
    kSirenOff,
  };
  enum class Need : uint8_t { kNone, kWho, kCause };
  // Who, kept small for the queue: the name is made when the event is told, from our own
  // command's origin text or the panel's device number.
  struct Who {
    const char *who = "unknown";
    const char *origin = nullptr;  // our own command: origin_text()
    bool named = false;            // else the panel's device `name_code`
    uint8_t name_code = 0;
  };
  struct Cause {
    bool have = false;
    uint8_t code = 0;
    uint8_t name_code = 0;
    const char *text = nullptr;  // no event: "Zone triggered" or the alarm type, no code
    vcore::ms_t at = 0;
    vcore::WallTime wall{};
  };
  struct Told {
    Kind kind = Kind::kExitDelay;
    Need need = Need::kNone;
    vcore::ms_t at = 0;
    vcore::ms_t until = 0;
    vcore::PanelWord word = vcore::PanelWord::kUnknown;
    vcore::PanelWord from = vcore::PanelWord::kUnknown;
    vcore::AlarmKind alarm = vcore::AlarmKind::kNone;
    bool arm = false;  // Need::kWho: an arm (true) or a disarm
    uint8_t zone = 0;
    const char *reason = "";
    Who who{};
    Cause cause{};
    vcore::WallTime wall{};
  };
  static constexpr size_t kCap = 6;

  void queue_(const Told &told);
  void resolve_(vcore::ms_t now, bool flush);
  void tell_(const Told &told);
  bool own_who_(bool arm, vcore::ms_t now, Who *out);
  bool panel_who_(bool arm, vcore::ms_t since, Who *out) const;
  static void who_name_(const Who &who, char *out, size_t cap);
  Told make_(Kind kind, const vcore::PanelView &view, vcore::ms_t now) const;
  void publish_cause_(const Cause &cause);
  bool alarm_on_(const vcore::PanelView &view) const;
  void zone_name_(uint8_t zone, char *out, size_t cap) const;
  Cause fallback_cause_(const Told &told) const;

  EventSink &events_;
  EntitySink &entities_;
  NarratorOptions options_{};
  const vcore::PanelModel *model_ = nullptr;
  vcore::WallTime wall_{};

  // The baseline: nothing is told until the first word after the link came up.
  bool based_ = false;
  vcore::PanelWord word_ = vcore::PanelWord::kUnknown;
  bool siren_ = false;
  bool alarm_ = false;  // an alarm is under way (told)
  bool event_alarm_ = false;  // an alarm-class event came while armed (MO-08)
  vcore::ms_t armed_at_ = 0;
  bool armed_seen_ = false;

  // The firmware's own last arm and disarm.
  struct Own {
    bool have = false;
    vcore::Origin origin = vcore::Origin::kHaEntity;
    vcore::ms_t at = 0;
  } own_arm_, own_disarm_;
  // The last arm and disarm events of the panel with a named source.
  struct Named {
    bool have = false;
    uint8_t name_code = 0;
    vcore::ms_t at = 0;
  } named_arm_, named_disarm_;
  Cause latched_{};   // the last alarm-class event
  Cause episode_{};   // the cause told with the alarm under way
  bool latched_suspect_ = false;  // a Delay Alarm at the end of an exit delay
  Who exit_who_{};  // who began the last exit delay
  uint8_t open_zone_ = 0;
  vcore::ms_t open_at_ = 0;
  uint8_t trigger_zone_ = 0;
  vcore::ms_t trigger_at_ = 0;

  Told queue_buf_[kCap]{};
  size_t head_ = 0;
  size_t count_ = 0;
  char cause_text_[64] = "";
  char source_text_[16] = "";
};

// The `who` word for a panel device number: `user`, `keyfob`, `keypad`, `tag`,
// `powerlink` or `panel`. Exposed for the tests.
const char *who_of_device(uint8_t name_code);

}  // namespace esphome::visonic
