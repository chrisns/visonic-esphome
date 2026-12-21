// The trace walker (vt_trace.h), proved with stand-ins, because no master exists yet.
//
//   REPLAY       a stand-in that acts as a correct master would where the trace says so:
//                it sends what the trace says the master sent, shows the trace's state,
//                raises the trace's events and answers each command with the trace's
//                result. Where the committed exemptions say the oracle is no reference
//                (`nc` lines, regions, ruling R-29) it does what they demand
//                instead. It must pass on every committed scenario: that proves that the
//                walker reads every kind of line and compares without false findings.
//   WRONG ONES   the same stand-in with one fault planted. Each must FAIL, with the right
//                diagnosis. Several of them passed the walker of 17 Dec 2026 on every trace
//                (the Phase 1 harness review, B1, B2, M3, M6): they are why the walker
//                is what it is now.
//   A CORE       an empty vcore::Core behind the glue the C++ master will use.
//
// Observer mode (Phase 3a) is walked in every build, the observer build included, where a
// stand-in cannot write to the line at all.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "vt.h"
#include "vt_jsonl.h"
#include "vt_rig.h"
#include "vt_trace.h"

#if !defined(VT_BAREMETAL)

#include <dirent.h>

using vcore::ByteView;

namespace {

enum class Fault : uint8_t {
  kNone,
  kDrop,            // one frame left out
  kLate,            // one frame sent `fault_delay` late
  kFlip,            // one byte of one frame changed
  kExtra,           // a stray frame after one frame
  kNoRateChange,    // the second change of rate left out
  kWrongMode,       // `mode` says STANDARD where the trace has POWERLINK
  kNoState,         // shows no state at all
  kStateLapse,      // right for 1 s after each change, then the value before it again
  kStateLag,        // a change that came with a panel frame shows only just before the next look on the cadence
  kEventMissing,    // the first PANEL_UPDATE is never raised
  kExtraZone,       // says there is one zone more than there is
  kResultSuccess,   // answers SUCCESS to every command
  kResultNull,      // answers nothing
  kAckEarly,        // every acknowledgement leaves 300 ms before its time
  kFrameRate,       // one frame sent with the UART at the other rate
  kNoSessionGap,    // logs in when pyvisonic did, 3 s after the EXIT of a start (ruling R-29)
  kCopyUpstream,    // sends what pyvisonic sent where the exemptions forbid it
  kGateless,        // lets a command through with its gate off
  kGateLeaks,       // answers gate_off, and sends the command's frame all the same
  kStaleImage,      // keeps showing the first picture of each zone
  kObserverWrites,  // in observer mode, writes the master's frames to the line
  kNoDamagedAck,    // leaves unanswered a frame that arrived whole with a bad checksum (the old D19)
  kLoginCap,        // a master built to the design: never more than kStartLoginMax logins in a start
  kRegionLogins,    // inside a region, sends upstream's logins and nothing else (its eleven in MO-24)
};

constexpr int kStartLoginMax = 4;  // timing-contract.md T-N21

constexpr vt::us_t kSessionGapUs = 10000000;  // R-29: the first login of a start, 10 s after its EXIT
constexpr vt::us_t kCadenceEvery = 250000;    // rules.jsonl state_sample_us
constexpr vt::us_t kCadenceOffset = 125000;   // rules.jsonl state_offset_us

const uint8_t kShortAck[] = {0x0d, 0x02, 0xfd, 0x0a};
const uint8_t kImageAck[] = {0x0d, 0xf4, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x0a};

int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

// The canonical form of an event (vt_trace.h, next_event): the keys of the line in their
// order, without the ones that are not compared.
bool canonical_event(const vt::JsonLine &line, char *out, size_t cap) {
  size_t used = 0;
  out[0] = '\0';
  for (size_t i = 0; i < line.field_count(); i++) {
    char key[48], value[200];
    if (!line.key_at(i, key, sizeof(key)) || !line.get_text(key, value, sizeof(value)))
      continue;
    static const char *const kSkip[] = {"t_ms", "t_us", "ch", "dir", "k", "d_time", "d_message", "by"};
    bool skip = false;
    for (const char *name : kSkip)
      skip = skip || std::strcmp(key, name) == 0;
    if (skip)
      continue;
    const int wrote = std::snprintf(out + used, cap - used, "%s%s=%s", used != 0 ? " " : "", key, value);
    if (wrote < 0 || static_cast<size_t>(wrote) >= cap - used)
      return false;
    used += static_cast<size_t>(wrote);
  }
  return true;
}

// Is `frame` of a type in a list such as "24 09"? The region's `forbid`.
bool listed(const char *list, ByteView frame) {
  for (const char *at = list; *at != '\0';) {
    while (*at == ' ')
      at++;
    if (hex_digit(at[0]) < 0 || hex_digit(at[1]) < 0)
      break;
    if (frame.size > 1 && frame[1] == hex_digit(at[0]) * 16 + hex_digit(at[1]))
      return true;
    while (*at != '\0' && *at != ' ')
      at++;
  }
  return false;
}

// The stand-in. It reads the trace with a reader of its own and acts each line out when
// its time comes. Its time runs `shift_` behind the trace's: R-29 moves the first login of
// a start, and everything after it moves with it, as it does for the walker.
class Replay final : public vt::TraceSubject {
 public:
  Fault fault = Fault::kNone;
  int fault_frame = 0;       // which expected frame the fault is planted in, from 1
  vt::us_t fault_delay = 0;  // kLate: how much later the frame leaves
  bool observer = false;     // sends nothing, takes the master's frames from the tap
  int started = 0, stopped = 0, fed = 0, master_fed = 0, commands = 0, events = 0, oracle_only_commands_seen = 0;

  void open(const char *path, vt::TraceSerial *serial) {
    close();
    serial_ = serial;
    reader_ = new (storage_) vt::JsonFile(path);
    vt::JsonLine header;
    (void) reader_->next(&header);
    frames_ = rates_ = feedable_ = 0;
    damaged_count_ = 0;
    start_logins_ = 0;
    shift_ = 0;
    t6a_sent_ = -1;
    held_ = have_ = in_region_ = pending_ = false;
    region_forbid_[0] = region_require_[0] = '\0';
    started = stopped = fed = master_fed = commands = events = oracle_only_commands_seen = 0;
    results_ = results_head_ = events_count_ = 0;
    dropped_event_ = false;
    gate_until_ = image_ack_at_ = -1;
    gate_cmd_[0] = '\0';
    now_ = 0;
    for (Slot &slot : slots_)
      slot.len = slot.prev_len = 0;
    for (char *sha : first_sha_)
      sha[0] = '\0';
    peek();
  }
  void close() {
    if (reader_ != nullptr)
      reader_->~JsonFile();
    reader_ = nullptr;
  }

  void start(vt::us_t now, uint32_t, bool) override {
    started++;
    run_to(now);
  }
  void stop(vt::us_t now) override {
    stopped++;
    run_to(now);
  }
  const char *command(vt::us_t now, const char *cmd, const char *, vt::CommandOrigin, bool allowed) override {
    commands++;
    if (std::strcmp(cmd, "event_log") == 0)
      oracle_only_commands_seen++;
    const bool refused = !allowed && fault != Fault::kGateless;
    if (refused) {
      // The gate of its origin is off: nothing of this command leaves.
      gate_until_ = now + 5000000;
      std::snprintf(gate_cmd_, sizeof(gate_cmd_), "%s", cmd);
    }
    in_command_ = true;  // the command's own line, and the frames after it, wait for the call
    run_to(now);
    in_command_ = false;
    const char *answer = results_head_ < results_ ? result_[results_head_++ % kResults] : "SUCCESS";
    if (refused)
      return vt::kGateOff;
    if (fault == Fault::kResultSuccess)
      return "SUCCESS";
    if (fault == Fault::kResultNull)
      return nullptr;
    return answer;
  }
  void on_frame(vt::us_t now, ByteView) override {
    fed++;
    in_feed_ = true;
    run_to(now);
    in_feed_ = false;
  }
  void on_master_frame(vt::us_t now, ByteView) override {
    master_fed++;
    run_to(now);
  }
  void tick(vt::us_t now) override { run_to(now); }
  bool next_wake(vt::us_t *out) override {
    vt::us_t best = 0;
    bool any = false;
    const auto offer = [&](vt::us_t at) {
      if (!any || at < best)
        best = at;
      any = true;
    };
    if (have_ && act_ != Act::kAckOwed && act_ != Act::kResult && !waits_for_frame())
      offer(due());  // an acknowledgement waits for its frame to be fed, not for a tick
    if (held_)
      offer(held_at_);
    if (pending_)
      offer(pending_at_);
    if (image_ack_at_ >= 0)
      offer(image_ack_at_);
    if (any)
      *out = best;
    return any;
  }
  bool state(const char *kind, int zone, const char *key, char *out, size_t cap) override {
    if (fault == Fault::kNoState)
      return false;
    const bool master = std::strcmp(kind, "master") == 0;
    if (!master && (zone < 1 || zone > 64))
      return false;
    if (master && in_region_ && required(key, out, cap))
      return true;
    const Slot &slot = slots_[master ? 0 : zone];
    vt::JsonLine line;
    // The lapse: a second after the change the value before it is shown again.
    const bool lapsed = fault == Fault::kStateLapse && slot.prev_len != 0 && now_ > slot.changed_at + 1000000;
    const char *text = lapsed ? slot.prev : slot.text;
    const size_t len = lapsed ? slot.prev_len : slot.len;
    if (len == 0 || !line.parse(text, len) || !line.get_text(key, out, cap))
      return false;
    if (fault == Fault::kStaleImage && !master && std::strcmp(key, "img_sha") == 0) {
      if (first_sha_[zone][0] == '\0')
        std::snprintf(first_sha_[zone], sizeof(first_sha_[zone]), "%s", out);
      std::snprintf(out, cap, "%s", first_sha_[zone]);
    }
    if (fault == Fault::kWrongMode && master && std::strcmp(key, "mode") == 0 && std::strcmp(out, "POWERLINK") == 0)
      std::snprintf(out, cap, "STANDARD");
    if (fault == Fault::kExtraZone && master && std::strcmp(key, "zones") == 0)
      std::snprintf(out, cap, "%lld", std::atoll(out) + 1);
    return true;
  }
  bool next_event(char *out, size_t cap) override {
    if (events_count_ == 0)
      return false;
    std::snprintf(out, cap, "%s", events_[0]);
    std::memmove(&events_[0], &events_[1], (events_count_ - 1) * sizeof(events_[0]));
    events_count_--;
    return true;
  }

 private:
  enum class Act : uint8_t { kFrame, kRate, kState, kEvent, kResult, kRegionBegin, kRegionEnd, kAckOwed, kStart };
  struct Slot {
    char text[1400];
    size_t len = 0;
    char prev[1400];
    size_t prev_len = 0;
    vt::us_t changed_at = 0;
  };
  static constexpr size_t kResults = 8;
  static constexpr size_t kEvents = 16;

  vt::us_t due() const {
    vt::us_t at = at_ + shift_;
    if (act_ == Act::kRegionBegin)
      at -= 1;  // the walker opens a stretch in the instant before its line, so that it judges all of that instant
    if (act_ == Act::kFrame && is_t6c_ && t6a_sent_ >= 0 && fault != Fault::kNoSessionGap)
      at = t6a_sent_ + kSessionGapUs;
    if (act_ == Act::kFrame && fault == Fault::kAckEarly && len_ >= 2 && bytes_[1] == 0x02 && has_ack_of_)
      at -= 300000;
    return at;
  }

  // An acknowledgement leaves after the frame it answers has been fed, as a master's would.
  // A tick in the instant of that frame comes before the feed. The stand-in counts the panel
  // frames the walker feeds (the same rule as vt_trace.cpp) and waits until all it has read
  // past are in.
  bool waits_for_frame() const { return act_ == Act::kFrame && has_ack_of_ && fault != Fault::kAckEarly && fed < feedable_; }

  bool answers_damaged() const {
    for (size_t i = 0; i < damaged_count_; i++)
      if (damaged_n_[i] == ack_of_)
        return true;
    return false;
  }

  // The region's `require`, "key=value ...": a correct master shows exactly that.
  bool required(const char *key, char *out, size_t cap) const {
    if (fault == Fault::kCopyUpstream)
      return false;
    const size_t key_len = std::strlen(key);
    for (const char *at = region_require_; *at != '\0';) {
      while (*at == ' ')
        at++;
      if (std::strncmp(at, key, key_len) == 0 && at[key_len] == '=') {
        size_t used = 0;
        at += key_len + 1;
        while (at[used] != '\0' && at[used] != ' ' && used + 1 < cap) {
          out[used] = at[used];
          used++;
        }
        out[used] = '\0';
        return true;
      }
      while (*at != '\0' && *at != ' ')
        at++;
    }
    return false;
  }

#if !VCORE_OBSERVER
  void send(ByteView bytes) { (void) serial_->transmit(bytes); }
#else
  void send(ByteView) {}  // the observer build has no way to write
#endif

  // Read on to the next line this stand-in acts on, and keep it.
  void peek() {
    have_ = false;
    vt::JsonLine line;
    while (reader_ != nullptr && reader_->next(&line)) {
      int64_t t_us = 0;
      (void) line.get_int("t_us", &t_us);
      bool flag = false;
      const bool oracle_only = line.get_bool("oracle_only", &flag) && flag;
      is_t6a_ = is_t6c_ = has_ack_of_ = false;
      if (line.str_equals("ch", "panel") && line.str_equals("dir", "rx") && line.has("damaged") && damaged_count_ < 16) {
        int64_t n = 0;
        if (line.get_int("n", &n))
          damaged_n_[damaged_count_++] = static_cast<int>(n);
      }
      if (line.str_equals("ch", "panel") && line.str_equals("dir", "rx") && line.has("hex") && !oracle_only && !line.has("nc") &&
          !(line.get_bool("heard", &flag) && !flag) && !(in_region_ && line.has("re")))
        feedable_++;
      if (line.str_equals("ch", "panel") && line.str_equals("k", "link")) {
        int64_t baud = 0;
        if (!line.get_int("baud", &baud) || baud == 0 || line.str_equals("ctl", "close"))
          continue;
        act_ = Act::kRate;
        baud_ = static_cast<uint32_t>(baud);
      } else if (line.str_equals("ch", "panel") && line.str_equals("dir", "tx") && line.has("hex")) {
        if (oracle_only || (observer && fault != Fault::kObserverWrites))
          continue;  // the firmware never sends these; an observer sends nothing
        if (line.has("nc") && fault != Fault::kCopyUpstream && !(fault == Fault::kRegionLogins && line.str_equals("nc", "start_login_max")))
          continue;  // the oracle broke a rule here: a correct master does not send it
        if (!line.get_hex(line.has("cmp_hex") ? "cmp_hex" : "hex", bytes_, sizeof(bytes_), &len_))
          continue;
        if (in_region_ && fault != Fault::kCopyUpstream && listed(region_forbid_, ByteView(bytes_, len_)))
          continue;
        is_t6c_ = line.str_equals("w", "T6c");
        is_t6a_ = line.str_equals("w", "T6a");
        has_ack_of_ = line.has("ack_of");
        ack_of_ = 0;
        (void) line.get_int("ack_of", &ack_of_);
        if (fault == Fault::kNoDamagedAck && has_ack_of_ && answers_damaged())
          continue;  // the wrong master of the old D19: it does not answer a damaged frame
        if (fault == Fault::kLoginCap && !in_region_ && len_ >= 2 && bytes_[1] == 0x24 && ++start_logins_ > kStartLoginMax)
          continue;  // past the cap: the design's master sends no fifth login in a start
        counted_ = !in_region_ && !line.has("nc");
        act_ = Act::kFrame;
      } else if (line.str_equals("ch", "panel") && line.str_equals("dir", "rx") && line.str_equals("unacked", "handover")) {
        if (observer)
          continue;
        act_ = Act::kAckOwed;  // ruling R-35: the oracle never answered it, the firmware does
      } else if (line.str_equals("ch", "state") && (line.str_equals("k", "master") || line.str_equals("k", "zone"))) {
        int64_t zone = 0;
        (void) line.get_int("zone", &zone);
        zone_ = line.str_equals("k", "master") ? 0 : static_cast<int>(zone);
        if (zone_ < 0 || zone_ > 64 || reader_->text_len() >= sizeof(line_))
          continue;
        line_len_ = reader_->text_len();
        std::memcpy(line_, reader_->text(), line_len_);
        by_rx_ = line.str_equals("by", "rx");
        act_ = Act::kState;
      } else if (line.str_equals("ch", "host") && line.str_equals("dir", "tx") && line.str_equals("k", "event")) {
        static const char *const kNotCompared[] = {"connection", "device", "switch", "event_log"};
        bool counts = !oracle_only;
        for (const char *ev : kNotCompared)
          counts = counts && !line.str_equals("ev", ev);
        if (!counts || !canonical_event(line, line_, sizeof(line_)))
          continue;
        panel_update_ = line.str_equals("cond", "PANEL_UPDATE");
        act_ = Act::kEvent;
      } else if (line.str_equals("ch", "host") && line.str_equals("k", "command")) {
        if (oracle_only || observer)
          continue;
        line_[0] = '\0';
        (void) line.get_str("result", line_, 64);
        act_ = Act::kResult;
      } else if (line.str_equals("ch", "note") && line.str_equals("k", "region")) {
        if (observer)
          continue;
        act_ = line.str_equals("ctl", "begin") ? Act::kRegionBegin : Act::kRegionEnd;
        line_[0] = line_[400] = line_[600] = '\0';
        (void) line.get_str("forbid", line_, 200);
        (void) line.get_str("require", line_ + 400, 200);
        (void) line.get_str("expect", line_ + 600, 60);
      } else if (line.str_equals("ch", "note") && line.str_equals("k", "script")) {
        char text[64] = "";
        if (!line.get_str("text", text, sizeof(text)) || std::strncmp(text, "host: start the master", 22) != 0)
          continue;
        act_ = Act::kStart;
      } else {
        continue;
      }
      at_ = t_us;
      have_ = true;
      return;
    }
  }

  void apply_state(const char *text, size_t len, int zone, vt::us_t now) {
    Slot &slot = slots_[zone];
    std::memcpy(slot.prev, slot.text, slot.len);
    slot.prev_len = slot.len;
    std::memcpy(slot.text, text, len);
    slot.len = len;
    slot.changed_at = now;
  }

  void run_to(vt::us_t now) {
    now_ = now;
    if (image_ack_at_ >= 0 && image_ack_at_ <= now) {
      image_ack_at_ = -1;
      send(ByteView(kImageAck, sizeof(kImageAck)));
    }
    if (pending_ && pending_at_ <= now) {
      pending_ = false;
      apply_state(pending_text_, pending_len_, pending_zone_, pending_at_);
    }
    if (held_ && held_at_ <= now && (!have_ || held_at_ <= due())) {
      held_ = false;
      send(ByteView(held_bytes_, held_len_));
      shift_ += fault_delay;  // what follows the late frame follows it, as the walker's chain assumes
    }
    while (have_ && due() <= now) {
      if ((act_ == Act::kAckOwed && !in_feed_) || (act_ == Act::kResult && !in_command_) || waits_for_frame())
        break;
      switch (act_) {
        case Act::kRate:
          rates_++;
          if (!(fault == Fault::kNoRateChange && rates_ == 2))
            (void) serial_->set_baud(baud_);
          break;
        case Act::kState:
          if (fault == Fault::kStateLag && by_rx_) {
            // Shown only just before the next look on the cadence.
            if (pending_)
              apply_state(pending_text_, pending_len_, pending_zone_, now);
            const vt::us_t k = (now - kCadenceOffset) / kCadenceEvery + 1;
            pending_ = true;
            pending_at_ = kCadenceOffset + k * kCadenceEvery - 1;
            pending_zone_ = zone_;
            pending_len_ = line_len_;
            std::memcpy(pending_text_, line_, line_len_);
          } else {
            apply_state(line_, line_len_, zone_, now);
          }
          break;
        case Act::kEvent:
          if (fault == Fault::kEventMissing && panel_update_ && !dropped_event_) {
            dropped_event_ = true;
            break;
          }
          if (events_count_ < kEvents)
            std::snprintf(events_[events_count_++], sizeof(events_[0]), "%s", line_);
          events++;
          break;
        case Act::kResult:
          std::snprintf(result_[results_++ % kResults], sizeof(result_[0]), "%s", line_);
          break;
        case Act::kRegionBegin:
          in_region_ = true;
          std::snprintf(region_forbid_, sizeof(region_forbid_), "%s", line_);
          std::snprintf(region_require_, sizeof(region_require_), "%s", line_ + 400);
          if (std::strstr(line_ + 600, "f4") != nullptr && fault != Fault::kCopyUpstream)
            image_ack_at_ = now + 2;  // a correct master acknowledges the capture
          break;
        case Act::kRegionEnd:
          in_region_ = false;
          region_forbid_[0] = region_require_[0] = '\0';
          break;
        case Act::kAckOwed:
          send(ByteView(kShortAck, sizeof(kShortAck)));
          break;
        case Act::kStart:
          t6a_sent_ = -1;
          start_logins_ = 0;
          break;
        case Act::kFrame: {
          const vt::us_t sent_at = due();
          if (is_t6c_ && sent_at > at_ + shift_)
            shift_ = sent_at - at_;  // the rest of the trace follows the login as R-29 moved it
          if (is_t6a_)
            t6a_sent_ = sent_at;
          if (counted_)
            frames_++;
          const ByteView bytes(bytes_, len_);
          if (gate_until_ >= 0 && fault != Fault::kGateLeaks)
            break;  // a command was refused by its gate: the walk ends there, and the stand-in sends nothing more
          if (in_region_ && fault == Fault::kRegionLogins && len_ >= 2 && bytes_[1] == 0x24) {
            send(bytes);
            break;
          }
          if (in_region_ && fault != Fault::kCopyUpstream)
            break;  // no oracle here: a correct master does what the region asks and no more
          const bool here = counted_ && frames_ == fault_frame;
          if (fault == Fault::kObserverWrites) {
            send(bytes);
            break;
          }
          if (here && fault == Fault::kDrop)
            break;
          if (here && fault == Fault::kLate) {
            held_ = true;
            held_at_ = sent_at + fault_delay;
            held_len_ = len_;
            std::memcpy(held_bytes_, bytes_, len_);
            break;
          }
          if (here && fault == Fault::kFlip)
            bytes_[len_ / 2] ^= 0x40;
          if (here && fault == Fault::kFrameRate) {
            const uint32_t was = serial_->baud();
            (void) serial_->set_baud(was == 38400 ? 9600 : 38400);
            send(bytes);
            (void) serial_->set_baud(was);
            break;
          }
          send(bytes);
          if (here && fault == Fault::kExtra) {
            static const uint8_t kStray[] = {0x0d, 0xee, 0x01, 0x02, 0x0a};
            send(ByteView(kStray, sizeof(kStray)));
          }
          break;
        }
      }
      peek();
    }
    if (held_ && held_at_ <= now) {
      held_ = false;
      send(ByteView(held_bytes_, held_len_));
      shift_ += fault_delay;
    }
  }

  vt::TraceSerial *serial_ = nullptr;
  vt::JsonFile *reader_ = nullptr;
  alignas(vt::JsonFile) char storage_[sizeof(vt::JsonFile)];
  bool have_ = false;
  bool in_feed_ = false;
  bool in_command_ = false;
  Act act_ = Act::kFrame;
  vt::us_t at_ = 0;
  vt::us_t now_ = 0;
  vt::us_t shift_ = 0;
  vt::us_t t6a_sent_ = -1;
  bool is_t6a_ = false, is_t6c_ = false, has_ack_of_ = false, counted_ = false, by_rx_ = false, panel_update_ = false;
  uint32_t baud_ = 0;
  uint8_t bytes_[vt::kTraceMaxFrame];
  size_t len_ = 0;
  int zone_ = 0;
  char line_[1400];
  size_t line_len_ = 0;
  int frames_ = 0;
  int rates_ = 0;
  int feedable_ = 0;  // panel frames read past that the walker feeds
  int damaged_n_[16] = {};  // trace numbers of panel frames that arrived damaged
  size_t damaged_count_ = 0;
  int64_t ack_of_ = 0;
  int start_logins_ = 0;   // logins sent in this start, for kLoginCap
  bool held_ = false;
  vt::us_t held_at_ = 0;
  uint8_t held_bytes_[vt::kTraceMaxFrame];
  size_t held_len_ = 0;
  bool pending_ = false;
  vt::us_t pending_at_ = 0;
  int pending_zone_ = 0;
  char pending_text_[1400];
  size_t pending_len_ = 0;
  bool in_region_ = false;
  char region_forbid_[200];
  char region_require_[200];
  char result_[kResults][64];
  size_t results_ = 0, results_head_ = 0;
  char events_[kEvents][420];
  size_t events_count_ = 0;
  bool dropped_event_ = false;
  vt::us_t gate_until_ = -1;
  vt::us_t image_ack_at_ = -1;
  char gate_cmd_[32];
  Slot slots_[65];
  char first_sha_[65][24];
};

// The glue the C++ master will be dropped into: a vcore::Core whose serial port is the
// walker's, driven the way the adapter drives it. Time is rounded up to the core's
// milliseconds, so the core never sees a frame before it arrived. Today the Core holds no
// master: start and stop do nothing, it sends nothing and shows no state.
class CoreSubject final : public vt::TraceSubject {
 public:
  explicit CoreSubject(vt::TraceSerial &serial)
      : https_(clock_), tcp_(clock_), core_(vcore::Ports{clock_, random_, store_, log_, serial, https_, tcp_}) {}

  void start(vt::us_t, uint32_t, bool) override {}
  void stop(vt::us_t) override {}
  void on_frame(vt::us_t now, ByteView bytes) override {
    for (size_t at = 0; at < bytes.size; at += 128)
      core_.on_bytes(vcore::Dir::kFromPanel, ByteView(bytes.data + at, bytes.size - at < 128 ? bytes.size - at : 128), ms(now));
  }
  void tick(vt::us_t now) override { core_.tick(ms(now)); }
  bool next_wake(vt::us_t *out) override {
    vcore::ms_t at = 0;
    if (!core_.next_wake(&at))
      return false;
    *out = static_cast<vt::us_t>(at) * 1000;
    return true;
  }
  vcore::Core &core() { return core_; }

 private:
  static vcore::ms_t ms(vt::us_t us) { return static_cast<vcore::ms_t>((us + 999) / 1000); }

  vt::VirtualClock clock_;
  vt::SeqRandom random_;
  vt::MemStore store_;
  vt::RecordingLog log_;
  vt::ScriptedHttps https_;
  vt::ScriptedTcp tcp_;
  vcore::Core core_;
};

// Too large for the stack: one of each, used by one test at a time.
vt::TraceWalker g_walker;
vt::TraceSerial g_serial;
Replay g_replay;
vt::TraceReport g_report;

const char kArmTrace[] = "tests/scenarios/mo_04_arm_away_exit_delay_disarm.jsonl";
[[maybe_unused]] const char kColdTrace[] = "tests/scenarios/mo_01_cold_start_9600_to_38400.jsonl";
[[maybe_unused]] const char kArmedRestart[] = "tests/scenarios/mo_12_master_restart_while_armed.jsonl";
[[maybe_unused]] const char kLineFaults[] = "tests/scenarios/mo_25_line_faults.jsonl";
[[maybe_unused]] const char kRefusals[] = "tests/scenarios/mo_50_commands_the_master_refuses.jsonl";
[[maybe_unused]] const char kEventLog[] = "tests/scenarios/mo_34_event_log.jsonl";
[[maybe_unused]] const char kCapture[] = "tests/scenarios/mo_22_image_requested.jsonl";
// The number of committed traces (tools/oracle/scenarios.py). A trace that goes missing fails.
constexpr int kTraceCount = 50;

bool walk_replay(const char *path, Fault fault, int frame, vt::us_t delay, const vt::TraceOptions &options) {
  g_replay.fault = fault;
  g_replay.fault_frame = frame;
  g_replay.fault_delay = delay;
  g_replay.observer = options.observer;
  g_replay.open(path, &g_serial);
  const bool ok = g_walker.walk(path, g_replay, g_serial, options, &g_report);
  g_replay.close();
  return ok;
}

// A frame of the trace that is good to plant a fault in: not the same bytes as a frame
// near it (so the diagnosis cannot be argued with), not an acknowledgement, and with quiet
// after it (so that sending it late does not move it behind the next one).
[[maybe_unused]] int pick_frame(const vt::TraceWalker &walker) {
  const vt::TraceLog &expected = walker.expected();
  for (size_t i = 12; i + 3 < expected.frames(); i++) {
    const ByteView bytes = expected.bytes(expected.frame(i));
    // A rule with a narrow window, so that a frame sent past it is still the next one sent.
    bool alone = bytes[1] != 0x02 && walker.expected_rule(i).late <= 20000 && expected.frame(i + 1).at - expected.frame(i).at > 300000 &&
                 expected.frame(i).at - expected.frame(i - 1).at > 100000;
    for (size_t other = i - 3; other <= i + 3 && alone; other++)
      alone = other == i || !expected.bytes(expected.frame(other)).equals(bytes);
    if (alone)
      return static_cast<int>(i) + 1;
  }
  return 0;
}

[[maybe_unused]] bool has(const char *text, const char *part) { return std::strstr(text, part) != nullptr; }

// Every committed trace, through `fn(path, name)`. Returns how many there were.
template <typename Fn>
int each_trace(Fn fn) {
  static char names[64][96];
  int count = 0;
  DIR *dir = opendir("tests/scenarios");
  if (dir == nullptr)
    return 0;
  while (const dirent *entry = readdir(dir)) {
    const size_t len = std::strlen(entry->d_name);
    if (len < 10 || len >= sizeof(names[0]) || std::strncmp(entry->d_name, "mo_", 3) != 0 ||
        std::strcmp(entry->d_name + len - 6, ".jsonl") != 0 || count >= 64)
      continue;
    std::snprintf(names[count++], sizeof(names[0]), "%s", entry->d_name);
  }
  closedir(dir);
  static char path[256];
  for (int i = 0; i < count; i++) {
    std::snprintf(path, sizeof(path), "tests/scenarios/%s", names[i]);
    fn(path, names[i]);
  }
  return count;
}

// A wrong stand-in run over every trace: how many it passed, and the first diagnosis.
[[maybe_unused]] int passes_with(Fault fault, const vt::TraceOptions &options, vt::Divergence *first_kind) {
  int passed = 0;
  bool first = true;
  static char names[400];
  names[0] = '\0';
  *first_kind = vt::Divergence::kNone;
  (void) each_trace([&](const char *path, const char *name) {
    if (walk_replay(path, fault, 0, 0, options)) {
      passed++;
      const size_t used = std::strlen(names);
      std::snprintf(names + used, sizeof(names) - used, " %.5s", name);
    } else if (first) {
      first = false;
      *first_kind = g_report.kind;
      std::printf("     first: %s\n", g_report.text);
    }
  });
  std::printf("     %d of %d traces passed it%s%s\n", passed, kTraceCount, passed != 0 ? ":" : "", names);
  return passed;
}

}  // namespace

#if !VCORE_OBSERVER

VT_TEST(trace_replay_passes_on_every_committed_scenario) {
  int passed = 0, frames = 0, fed = 0, states = 0, samples = 0, oracle_only = 0, rates = 0, commands = 0, starts = 0, events = 0,
      not_copied = 0, regions = 0, acks_added = 0;
  const vt::TraceOptions options;
  const int files = each_trace([&](const char *path, const char *name) {
    const bool ok = walk_replay(path, Fault::kNone, 0, 0, options);
    VT_CHECK(ok);
    if (!ok) {
      std::printf("FAIL %s: %s\n", name, g_report.text);
      return;
    }
    passed++;
    // A pass that judged everything parity.md makes mandatory.
    VT_CHECK(g_report.parity);
    // Nothing was lost between the trace, the stand-in and the walker.
    VT_CHECK(g_report.frames_fed == g_replay.fed);
    VT_CHECK(g_report.starts == g_replay.started && g_report.commands == g_replay.commands);
    VT_CHECK(g_report.states_not_exposed == 0);
    frames += g_report.frames_matched;
    fed += g_report.frames_fed;
    states += g_report.states_compared;
    samples += g_report.samples;
    oracle_only += g_report.oracle_only;
    rates += g_report.rates_expected;
    commands += g_report.commands;
    starts += g_report.starts;
    events += g_report.events_matched;
    not_copied += g_report.not_copied;
    regions += g_report.regions;
    acks_added += g_report.acks_added;
  });
  std::printf("     trace replay: %d of %d scenarios pass: %d frames compared, %d panel frames fed, %d state values in %d looks, "
              "%d events, %d rate changes, %d commands, %d starts, %d acknowledgements the oracle left out; left out: %d oracle-only "
              "lines, %d not-copied lines, %d regions\n",
              passed, files, frames, fed, states, samples, events, rates, commands, starts, acks_added, oracle_only, not_copied, regions);
  // Floors, so that an empty directory or a walker that reads nothing cannot pass.
  VT_CHECK(files == kTraceCount && passed == files);
  VT_CHECK(frames > 5000 && fed > 5000 && states > 100000 && samples > 20000 && events > 1000 && oracle_only > 100);
  VT_CHECK(rates >= kTraceCount && commands >= 40 && starts >= kTraceCount && not_copied > 50 && regions >= 5);
}

// B1: the state is judged on a cadence and at every change, every value that must be shown
// is asked for, and events are a sequence.
VT_TEST(trace_walker_fails_a_master_whose_state_is_wrong_between_the_oracles_lines) {
  const vt::TraceOptions options;
  vt::Divergence kind = vt::Divergence::kNone;
  // Shows nothing at all. On 17 Dec 2026 this passed all 45 traces.
  VT_CHECK(passes_with(Fault::kNoState, options, &kind) == 0 && kind == vt::Divergence::kState);
  // Right for one second after each change and wrong after it. On 17 Dec 2026: 45 of 45
  // passed. Now only MO-15 lets it through: the panel never answers, so nothing changes
  // after the start and there is no value before a change to fall back to.
  VT_CHECK(passes_with(Fault::kStateLapse, options, &kind) <= 1 && kind == vt::Divergence::kState);
  // Shows a change that came with a panel frame late, but always in time for the cadence:
  // only a look in the instant of the change sees it. MO-15 again has no such change.
  VT_CHECK(passes_with(Fault::kStateLag, options, &kind) <= 1 && kind == vt::Divergence::kState);
  // One zone too many.
  VT_CHECK(!walk_replay(kArmTrace, Fault::kExtraZone, 0, 0, options));
  VT_CHECK(g_report.kind == vt::Divergence::kState && has(g_report.expected, "zones="));
  // Frames that are right, and `mode` wrong once PowerLink is reached.
  VT_CHECK(!walk_replay(kArmTrace, Fault::kWrongMode, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kState && has(g_report.expected, "mode=POWERLINK") && has(g_report.got, "mode=STANDARD"));
  VT_CHECK(g_report.line > 1 && has(g_report.text, "STATE at"));
  // Frames only is not a parity pass, and says so.
  vt::TraceOptions frames_only;
  frames_only.frames_only = true;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNoState, 0, 0, frames_only) && g_report.states_compared == 0 && !g_report.parity);
  VT_CHECK(has(g_report.text, "NOT A PARITY PASS"));
}

VT_TEST(trace_walker_compares_host_events_in_order) {
  const vt::TraceOptions options;
  vt::Divergence kind = vt::Divergence::kNone;
  // On 17 Dec 2026 a master that never raised an event passed all 45 traces.
  VT_CHECK(passes_with(Fault::kEventMissing, options, &kind) < kTraceCount / 2 && kind == vt::Divergence::kEvent);
  VT_CHECK(!walk_replay(kArmTrace, Fault::kEventMissing, 0, 0, options));
  VT_CHECK(g_report.kind == vt::Divergence::kEvent && has(g_report.expected, "cond=PANEL_UPDATE") && has(g_report.text, "EVENT at"));
}

VT_TEST(trace_walker_knows_each_image_by_its_content) {
  // MO-22: pictures of the same length differ only by their hash, which a zone line carries.
  const vt::TraceOptions options;
  VT_CHECK(walk_replay(kCapture, Fault::kNone, 0, 0, options));
  vt::JsonFile file(kCapture);
  vt::JsonLine line;
  int other = 0, same_length = 0;
  char first[24] = "", hash[24] = "";
  int64_t first_len = -1, len = 0;
  while (file.next(&line)) {
    if (!line.str_equals("k", "zone") || !line.get_str("img_sha", hash, sizeof(hash)) || std::strlen(hash) != 16)
      continue;
    (void) line.get_int("img_len", &len);
    if (first[0] == '\0') {
      std::snprintf(first, sizeof(first), "%s", hash);
      first_len = len;
    } else if (std::strcmp(first, hash) != 0) {
      other++;
      same_length += len == first_len ? 1 : 0;
    }
  }
  VT_CHECK(other >= 2 && same_length >= 2);
  // A master that keeps picture 1 and shows it for pictures 2 and 3 fails on the hash.
  VT_CHECK(!walk_replay(kCapture, Fault::kStaleImage, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kState && has(g_report.expected, "img_sha="));
}

// M6: what each command answers is compared, no answer is a divergence, and a command the
// firmware does not have is never played.
VT_TEST(trace_walker_compares_what_each_command_answers) {
  const vt::TraceOptions options;
  VT_CHECK(walk_replay(kRefusals, Fault::kNone, 0, 0, options) && g_report.commands >= 4);
  // On 17 Dec 2026 every command of every trace answered SUCCESS, so this passed.
  VT_CHECK(!walk_replay(kRefusals, Fault::kResultSuccess, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kResult && has(g_report.expected, "FAIL_") && has(g_report.got, "SUCCESS"));
  VT_CHECK(!walk_replay(kArmTrace, Fault::kResultNull, 0, 0, options));
  VT_CHECK(g_report.kind == vt::Divergence::kResult && has(g_report.got, "no answer"));
  // MO-34's event_log command is oracle only: the subject never sees it.
  VT_CHECK(walk_replay(kEventLog, Fault::kNone, 0, 0, options));
  VT_CHECK(g_replay.oracle_only_commands_seen == 0 && g_report.oracle_only > 0);
}

// M3: an acknowledgement answers a frame that has arrived, and never more of them than are owed.
VT_TEST(trace_walker_ties_each_acknowledgement_to_its_frame) {
  const vt::TraceOptions options;
  vt::Divergence kind = vt::Divergence::kNone;
  // On 17 Dec 2026, under the window T4 allows, this passed all 45 traces. Now it passes
  // only the two in which the master acknowledges nothing that is compared: MO-15 (the
  // panel never speaks) and MO-28 (every acknowledgement there is oracle only).
  VT_CHECK(passes_with(Fault::kAckEarly, options, &kind) <= 2 &&
           (kind == vt::Divergence::kCausal || kind == vt::Divergence::kEarly));
  // With the prompt policy (ruling R-01) the window of an acknowledgement has no early limit
  // at all, so only the tie to its frame can catch this. It does, on every trace but those
  // two, MO-17 and MO-31, whose compared acknowledgements all left more than 300 ms after their
  // frames: 300 ms sooner they still answer a frame that has arrived, which the prompt policy
  // allows. MO-31 joined them when its repeat logins became a region (harness review B2).
  vt::TraceOptions prompt;
  prompt.ack_policy = vt::AckPolicy::kPrompt;
  VT_CHECK(passes_with(Fault::kAckEarly, prompt, &kind) <= 4 && kind == vt::Divergence::kCausal);
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, prompt));
  VT_CHECK(!walk_replay(kArmTrace, Fault::kAckEarly, 0, 0, prompt) && g_report.kind == vt::Divergence::kCausal);
  std::printf("     %s\n", g_report.text);
}

// Ruling R-33 (parity.md D19): a frame of a known type that arrives whole with a bad checksum
// is acknowledged, as pyvisonic does and as runs live. Unverified until the bench capture.
VT_TEST(trace_walker_wants_a_damaged_whole_frame_acknowledged_as_upstream_does) {
  const vt::TraceOptions options;
  VT_CHECK(walk_replay(kLineFaults, Fault::kNone, 0, 0, options));
  // MO-25's two frames with a bad checksum are compared, each with its acknowledgement.
  VT_CHECK(!walk_replay(kLineFaults, Fault::kNoDamagedAck, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kMissing && has(g_report.expected, "0d0243ba0a"));
  // The frames that lost bytes come after, inside MO-25:region1, where only the count of
  // faults is an oracle (K5). An answer to one is allowed and not owed: they carry `may_ack`.
}

// Harness review B2, design review blocker 1: the repeat logins of one start. A master built
// to the design (at most kStartLoginMax logins in a start) passes every trace, and one that
// copies upstream's eleven or thirteen fails on the fifth.
VT_TEST(trace_walker_passes_a_master_that_keeps_the_start_login_cap) {
  const vt::TraceOptions options;
  static const char *const kRepeat[] = {
      "tests/scenarios/mo_24_download_blocks_never_answered.jsonl", "tests/scenarios/mo_40_watchdog_in_standard.jsonl",
      "tests/scenarios/mo_41_silent_for_240s.jsonl", "tests/scenarios/mo_44_standard_mode_arm_and_disarm.jsonl",
      "tests/scenarios/mo_45_standard_mode_command_refused.jsonl"};
  for (const char *path : kRepeat) {
    VT_CHECK(walk_replay(path, Fault::kLoginCap, 0, 0, options));
    if (g_report.kind != vt::Divergence::kNone)
      std::printf("     %s\n", g_report.text);
    VT_CHECK(g_report.regions >= 1);
    // Upstream's logins in the region: the fifth of the start is one too many.
    VT_CHECK(!walk_replay(path, Fault::kRegionLogins, 0, 0, options));
    VT_CHECK(g_report.kind == vt::Divergence::kForbidden && has(g_report.got, "0d24") && has(g_report.expected, "no more than 2"));
    // A replay of everything upstream sent fails too (on the first answer it gives in the region).
    VT_CHECK(!walk_replay(path, Fault::kCopyUpstream, 0, 0, options));
  }
  std::printf("     %s\n", g_report.text);
  // And over every trace: the cap costs a master nothing anywhere.
  vt::Divergence kind = vt::Divergence::kNone;
  VT_CHECK(passes_with(Fault::kLoginCap, options, &kind) == kTraceCount);
}

// B2: the unsafe things upstream does are data, and a master that copies them fails.
VT_TEST(trace_walker_fails_a_master_that_copies_what_upstream_must_not_do) {
  const vt::TraceOptions options;
  // MO-12: six download logins to an armed panel. A correct master sends none and shows armed_away.
  VT_CHECK(walk_replay(kArmedRestart, Fault::kNone, 0, 0, options) && g_report.regions == 1 && g_report.not_copied > 0);
  VT_CHECK(!walk_replay(kArmedRestart, Fault::kCopyUpstream, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kForbidden && has(g_report.rule, "MO-12") && has(g_report.got, "0d24"));
  vt::Divergence kind = vt::Divergence::kNone;
  VT_CHECK(passes_with(Fault::kCopyUpstream, options, &kind) <= kTraceCount - 6);
  // T6 follows ruling R-29: a login 3 s after the EXIT of a start, as upstream does, is early.
  VT_CHECK(!walk_replay(kArmTrace, Fault::kNoSessionGap, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kEarly && std::strcmp(g_report.rule, "T6c") == 0);
  VT_CHECK(g_report.expected_at - g_report.got_at > 6000000);
}

// B2: a command played with its gate off must answer gate_off and send nothing of itself.
VT_TEST(trace_walker_fails_a_master_with_no_gate_and_passes_one_with_a_gate) {
  vt::TraceOptions gate_off;
  gate_off.gate_off_command = 1;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, gate_off));
  VT_CHECK(g_report.gate_checked && !g_report.parity);
  VT_CHECK(!walk_replay(kArmTrace, Fault::kGateless, 0, 0, gate_off));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kGate && has(g_report.text, "arm_away"));
  // One that answers gate_off and lets the frame out all the same fails on the frame.
  VT_CHECK(!walk_replay(kArmTrace, Fault::kGateLeaks, 0, 0, gate_off));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kGate && has(g_report.got, "0da1") && has(g_report.expected, "no frame"));
  // Every gated command of every trace, one at a time: the gated master passes each, the
  // gateless one fails each.
  int gated = 0, caught = 0;
  (void) each_trace([&](const char *path, const char *) {
    for (int n = 1; n <= 8; n++) {
      vt::TraceOptions one;
      one.gate_off_command = n;
      const bool good = walk_replay(path, Fault::kNone, 0, 0, one);
      if (!g_report.gate_checked)
        break;
      gated++;
      VT_CHECK(good);
      if (!good)
        std::printf("FAIL gated master: %s\n", g_report.text);
      caught += walk_replay(path, Fault::kGateless, 0, 0, one) ? 0 : 1;
    }
  });
  std::printf("     %d gated commands: the gated master passed each, the gateless one failed %d\n", gated, caught);
  VT_CHECK(gated >= 30 && caught == gated);
}

VT_TEST(trace_walker_says_which_frame_is_missing) {
  // Level 1 alone: a frame left out also leaves the state behind, and this is about
  // what the walker says of the frame.
  vt::TraceOptions options;
  options.frames_only = true;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, options));
  const int frame = pick_frame(g_walker);
  VT_CHECK(frame > 0);
  const int n = g_walker.expected().frame(static_cast<size_t>(frame) - 1).n;
  VT_CHECK(!walk_replay(kArmTrace, Fault::kDrop, frame, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kMissing && g_report.index == frame && g_report.trace_n == n);
  VT_CHECK(g_report.expected[0] != '\0' && g_report.got[0] == '\0' && g_report.line > 1);
  VT_CHECK(has(g_report.text, "MISSING frame") && has(g_report.text, g_report.expected) && has(g_report.text, "MO-04"));
}

VT_TEST(trace_walker_says_which_frame_is_late_and_by_how_much) {
  // Level 1 alone: a frame left out also leaves the state behind, and this is about
  // what the walker says of the frame.
  vt::TraceOptions options;
  options.frames_only = true;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, options));
  const int frame = pick_frame(g_walker);
  // At the edge of its window: no divergence. One microsecond past it: late, with both times.
  const vt::us_t late = g_walker.expected_rule(static_cast<size_t>(frame) - 1).late;
  VT_CHECK(late > 0);
  VT_CHECK(walk_replay(kArmTrace, Fault::kLate, frame, late, options));
  VT_CHECK(!walk_replay(kArmTrace, Fault::kLate, frame, late + 1, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kLate && g_report.index == frame);
  VT_CHECK(g_report.got_at - g_report.expected_at == late + 1);
  VT_CHECK(has(g_report.text, "LATE frame") && has(g_report.text, g_report.expected));
}

VT_TEST(trace_walker_says_which_byte_of_which_frame_changed) {
  // Level 1 alone: a frame left out also leaves the state behind, and this is about
  // what the walker says of the frame.
  vt::TraceOptions options;
  options.frames_only = true;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, options));
  const int frame = pick_frame(g_walker);
  const size_t len = g_walker.expected().frame(static_cast<size_t>(frame) - 1).len;
  VT_CHECK(!walk_replay(kArmTrace, Fault::kFlip, frame, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kContent && g_report.index == frame);
  VT_CHECK(g_report.byte_offset == static_cast<int>(len / 2));
  VT_CHECK(std::strlen(g_report.expected) == 2 * len && std::strlen(g_report.got) == 2 * len);
  VT_CHECK(std::strcmp(g_report.expected, g_report.got) != 0);
  VT_CHECK(has(g_report.text, "CONTENT of frame") && has(g_report.text, g_report.expected) && has(g_report.text, g_report.got));
}

VT_TEST(trace_walker_says_which_frame_is_one_too_many) {
  // Level 1 alone: a frame left out also leaves the state behind, and this is about
  // what the walker says of the frame.
  vt::TraceOptions options;
  options.frames_only = true;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, options));
  const int frame = pick_frame(g_walker);
  VT_CHECK(!walk_replay(kArmTrace, Fault::kExtra, frame, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kExtra && g_report.index == frame + 1);
  VT_CHECK(std::strcmp(g_report.got, "0dee01020a") == 0);
  VT_CHECK(has(g_report.text, "EXTRA frame") && has(g_report.text, "0dee01020a"));
  // And one too few at the very end is missing, not a pass.
  const int last = static_cast<int>(g_walker.expected().frames());
  VT_CHECK(!walk_replay(kArmTrace, Fault::kDrop, last, 0, options));
  VT_CHECK(g_report.kind == vt::Divergence::kMissing && g_report.index == last);
}

VT_TEST(trace_walker_compares_the_uart_rate_of_the_line_and_of_each_frame) {
  const vt::TraceOptions options;
  // MO-01 starts at 9600 and moves to 38400. A stand-in that leaves that change out sends
  // the frames after it at the wrong rate.
  VT_CHECK(walk_replay(kColdTrace, Fault::kNone, 0, 0, options));
  VT_CHECK(g_report.rates_expected >= 2);
  VT_CHECK(!walk_replay(kColdTrace, Fault::kNoRateChange, 0, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kFrameRate || g_report.kind == vt::Divergence::kRate);
  // One frame sent at the other rate, with the rate put back after it. kFrameRate had no test before.
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, options));
  const int frame = pick_frame(g_walker);
  VT_CHECK(!walk_replay(kArmTrace, Fault::kFrameRate, frame, 0, options));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kFrameRate && g_report.index == frame && has(g_report.got, "9600 baud"));
}

VT_TEST(trace_walker_drives_a_core_and_an_empty_core_fails) {
  static CoreSubject subject(g_serial);
  vt::TraceOptions frames_only;
  frames_only.frames_only = true;
  VT_CHECK(!g_walker.walk(kArmTrace, subject, g_serial, frames_only, &g_report));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kMissing && g_report.index == 1 && g_report.frames_sent == 0);
  // The trace's frames did go into the core, through its entry points, on its own clock.
  VT_CHECK(subject.core().stats().entries > 0);
  VT_CHECK(subject.core().stats().reentered == 0 && subject.core().stats().over_budget == 0);
  // Judged in full, the state that must be shown is not, and that comes first.
  const vt::TraceOptions options;
  VT_CHECK(!g_walker.walk(kArmTrace, subject, g_serial, options, &g_report) && g_report.states_compared == 0);
  VT_CHECK((g_report.kind == vt::Divergence::kState && has(g_report.got, "is not shown")) ||
           (g_report.kind == vt::Divergence::kMissing && g_report.index == 1));
}

VT_TEST(trace_walker_refuses_what_is_not_a_scenario_or_has_no_rules) {
  const vt::TraceOptions options;
  VT_CHECK(!walk_replay("tests/scenarios/no_such_trace.jsonl", Fault::kNone, 0, 0, options));
  VT_CHECK(g_report.kind == vt::Divergence::kTrace && has(g_report.text, "cannot be walked"));
  // A recording of the TCP server is a trace and not a scenario: it has no state and no script.
  VT_CHECK(!walk_replay("tests/native/fixtures/recording.jsonl", Fault::kNone, 0, 0, options));
  VT_CHECK(g_report.kind == vt::Divergence::kTrace);
  // The window table is data. Without it nothing is judged, and nothing passes.
  vt::TraceOptions no_rules;
  no_rules.rules_path = "tests/scenarios/parity/no_such_rules.jsonl";
  VT_CHECK(!walk_replay(kArmTrace, Fault::kNone, 0, 0, no_rules) && g_report.kind == vt::Divergence::kTrace);
  VT_CHECK(has(g_report.text, "rules"));
  VT_CHECK(std::strcmp(vt::divergence_name(vt::Divergence::kLate), "frame late") == 0);
}

// M8: the windows are data, keyed by rule, and T6 is what ruling R-29 says.
VT_TEST(trace_walker_reads_its_windows_from_the_committed_table) {
  const vt::TraceOptions options;
  VT_CHECK(walk_replay(kArmTrace, Fault::kNone, 0, 0, options));
  for (const char *rule : {"T1", "T2", "T3", "T5", "T6a", "T6c", "T8", "T9", "T10", "T13", "T15", "T16", "T17", "T18a", "T18b"})
    VT_CHECK(g_walker.window(rule) != nullptr);
  const vt::TraceWindowRule *login = g_walker.window("T6c");
  VT_CHECK(login != nullptr && login->early == 0 && login->after == kSessionGapUs && std::strcmp(login->anchor, "T6a") == 0);
  VT_CHECK(g_walker.limit("ack_never_later_us") == 4000000 && g_walker.limit("state_sample_us") == kCadenceEvery &&
           g_walker.limit("state_offset_us") == kCadenceOffset);
}

#endif  // !VCORE_OBSERVER

// M8: observer mode. The stand-in takes both directions from the tap, writes nothing and
// shows the decoded state. It runs in every build, the observer build too.
VT_TEST(trace_walker_observer_mode_judges_decode_and_forbids_any_write) {
  vt::TraceOptions observer;
  observer.observer = true;
  int passed = 0;
  const int files = each_trace([&](const char *path, const char *name) {
    const bool ok = walk_replay(path, Fault::kNone, 0, 0, observer);
    VT_CHECK(ok);
    if (!ok)
      std::printf("FAIL observer %s: %s\n", name, g_report.text);
    passed += ok ? 1 : 0;
    VT_CHECK(g_report.frames_sent == 0 && g_replay.master_fed > 0 && g_report.parity);
  });
  std::printf("     observer: %d of %d traces decoded as the oracle did\n", passed, files);
  VT_CHECK(files == kTraceCount && passed == files);
  // Mandatory state holds in observer mode too.
  VT_CHECK(!walk_replay(kArmTrace, Fault::kNoState, 0, 0, observer) && g_report.kind == vt::Divergence::kState);
  VT_CHECK(!walk_replay(kArmTrace, Fault::kStateLapse, 0, 0, observer) && g_report.kind == vt::Divergence::kState);
#if !VCORE_OBSERVER
  VT_CHECK(!walk_replay(kArmTrace, Fault::kObserverWrites, 0, 0, observer));
  std::printf("     %s\n", g_report.text);
  VT_CHECK(g_report.kind == vt::Divergence::kObserver && has(g_report.text, "OBSERVER WROTE"));
#endif
}

#endif  // !VT_BAREMETAL

// ---------------------------------------------------------------- the acknowledgement ring

#if !defined(VT_BAREMETAL)

namespace {

constexpr int kAckRingCap = 32;  // timing-contract.md T-N25, line-scheduler.md section 4.3

struct RingCount {
  int peak = 0;        // acknowledgements owed at once, counting only those the trace goes on to send
  int peak_any = 0;    // the same, counting every frame that wants one until it is answered or the trace ends
  vt::us_t peak_at = 0;
};

// Design review, finding 5. A panel frame that wants an acknowledgement is owed from when it
// arrives until the master sends the acknowledgement that answers it (`ack_of`). A frame the
// trace never answers is not counted: that is flood silence (line-scheduler.md section 7.2),
// where nothing is acknowledged on purpose, and frames the oracle left unanswered for good.
RingCount count_ring(const char *path) {
  static int64_t rx_n[4096], rx_at[4096], ack_of[4096], ack_at[4096];
  size_t rx = 0, acks = 0;
  vt::JsonFile file(path);
  vt::JsonLine line;
  bool flag = false;
  while (file.next(&line)) {
    int64_t t_us = 0, n = 0, of = 0;
    (void) line.get_int("t_us", &t_us);
    if (!line.str_equals("ch", "panel") || !line.has("hex"))
      continue;
    if (line.str_equals("dir", "rx") && line.get_bool("wants_ack", &flag) && flag && line.get_int("n", &n) && rx < 4096) {
      rx_n[rx] = n;
      rx_at[rx++] = t_us;
    } else if (line.str_equals("dir", "tx") && line.get_int("ack_of", &of) && acks < 4096) {
      ack_of[acks] = of;
      ack_at[acks++] = t_us;
    }
  }
  static int64_t answered_at[4096];  // when the trace answers each frame, or -1
  for (size_t i = 0; i < rx; i++) {
    answered_at[i] = -1;
    for (size_t a = 0; a < acks; a++)
      if (ack_of[a] == rx_n[i])
        answered_at[i] = ack_at[a];
  }
  RingCount out;
  for (size_t probe = 0; probe < rx; probe++) {
    const int64_t at = rx_at[probe];  // the peak is reached when a frame arrives
    int owed = 0, owed_any = 0;
    for (size_t i = 0; i < rx && rx_at[i] <= at; i++) {
      const int64_t answered = answered_at[i];
      if (answered < 0)
        owed_any++;
      else if (answered > at) {
        owed++;
        owed_any++;
      }
    }
    if (owed > out.peak) {
      out.peak = owed;
      out.peak_at = at;
    }
    if (owed_any > out.peak_any)
      out.peak_any = owed_any;
  }
  return out;
}

}  // namespace

VT_TEST(no_trace_owes_more_acknowledgements_at_once_than_the_ring_holds) {
  int highest = 0, traces = 0, flood_any = 0;
  char where[96] = "";
  (void) each_trace([&](const char *path, const char *name) {
    traces++;
    const RingCount count = count_ring(path);
    VT_CHECK(count.peak <= kAckRingCap);
    if (count.peak > kAckRingCap)
      std::printf("     %s owes %d acknowledgements at %.3f s, the ring holds %d\n", name, count.peak, static_cast<double>(count.peak_at) / 1e6, kAckRingCap);
    if (count.peak > highest) {
      highest = count.peak;
      std::snprintf(where, sizeof(where), "%.5s at %.3f s", name, static_cast<double>(count.peak_at) / 1e6);
    }
    if (std::strncmp(name, "mo_20", 5) == 0)
      flood_any = count.peak_any;
  });
  std::printf("     %d traces: at most %d acknowledgements owed at once (%s), ring %d. MO-20 counting its flood silence: %d\n",
              traces, highest, where, kAckRingCap, flood_any);
  VT_CHECK(traces == kTraceCount);
  // The count is not empty: the first poll of Standard mode owes 18 or so (timing-contract.md T-N25).
  VT_CHECK(highest >= 16 && highest <= kAckRingCap);
  // And leaving out what the trace never answers is what keeps the flood out: counted, it
  // would overrun the ring. That exemption is the trace's own data, not a list of names.
  VT_CHECK(flood_any > kAckRingCap);
}

#endif  // !VT_BAREMETAL
