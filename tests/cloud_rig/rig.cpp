// The cloud rig: the Phase 4 uplink against the strict mock cloud and the mock panel, on this
// machine, before Phase 3b's master exists.
//
// What is real here: the whole portable core (Core, the Phase 3a line scheduler, the Phase 4
// cloud link, cloud role and HTTPS jobs), and the adapters' own host sources for the panel
// line (va_serial_host.cpp), the TCP client (va_tcp.cpp) and the HTTPS worker (va_https.cpp),
// compiled against the small ESPHome stand-in headers of tests/native/tsan/shim. The loop is
// the hub's: input first, then the scheduler and the core's tick, then the serial flush.
//
// What is a STAND-IN, and is replaced by Phase 3b:
//   * the master: it reads the panel state (A2) when the scheduler asks for a fresh one, and
//     every 20 s, decodes what comes back with the Phase 3a decoder, and claims PowerLink. It
//     never enrols and never downloads. So the panel line carries only what the cloud asks and
//     these state reads;
//   * the capture arena: it rebuilds F4 files with the core's F4Assembler, acknowledges each
//     file once, and hands files of a capture the cloud asked for to the film poster as soon
//     as the count is known (film-streaming.md section 5). It keeps no Home Assistant side.
//
// The runner (tests/e2e/runner.py) starts it as the "host program": it reads VCORE_PANEL_PORT,
// VCORE_CLOUD_PORT and VCORE_HTTPS_PORT (the TLS shim), and VCORE_RIG_ALLOW (the allow flags,
// comma separated: arm, write, download, images, code_reads, mute, dry_run) and
// VCORE_RIG_SECONDS (how long to run). Loopback only: the adapters refuse anything else, and
// the runner's net_fence is loaded into this process.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "va_https.h"
#include "va_serial.h"
#include "va_tcp.h"
#include "vc_cloud_uplink.h"
#include "vc_core.h"
#include "vc_decode.h"
#include "vc_film.h"
#include "vc_line.h"
#include "vc_panel_state.h"
#include "vc_records.h"

#include "esphome/core/application.h"

namespace esphome {
Application App;  // NOLINT: the shim's stand-in, woken by the HTTPS worker
}  // namespace esphome

namespace {

using vcore::ByteView;
using vcore::ms_t;
using vcore::Status;

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

ms_t now_ms() {
  static const auto start = std::chrono::steady_clock::now();
  return static_cast<ms_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()) + 1000;
}

class RigClock final : public vcore::Clock {
 public:
  ms_t now_ms() override { return ::now_ms(); }
  vcore::WallTime wall() override {
    return vcore::WallTime{static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                                    std::chrono::system_clock::now().time_since_epoch())
                                                    .count()),
                           true};
  }
};

class RigRandom final : public vcore::Random {
 public:
  uint32_t next_u32() override { return arc4random(); }
};

class RigLog final : public vcore::Log {
 public:
  void text(vcore::LogLevel, const char *message) override { std::printf("[%llu] %s\n", (unsigned long long) now_ms(), message); }
  void number(vcore::LogLevel, const char *what, int64_t value) override {
    std::printf("[%llu] %s %lld\n", (unsigned long long) now_ms(), what, (long long) value);
  }
  void frame(vcore::LogLevel, const char *what, const vcore::RedactedFrame &frame) override {
    char text[vcore::RedactedFrame::kMaxText];
    (void) frame.render(text, sizeof(text));
    std::printf("[%llu] %s: %s\n", (unsigned long long) now_ms(), what, text);
  }
};

// The store in RAM: each run is a first boot.
class RigStore final : public vcore::Store {
 public:
  Status read(uint32_t key, uint8_t *out, size_t len) override {
    for (const Entry &e : entries_) {
      if (e.used && e.key == key) {
        if (e.len != len)
          return Status::kBlank;
        std::memcpy(out, e.bytes, len);
        return Status::kOk;
      }
    }
    return Status::kBlank;
  }
  Status write(uint32_t key, const uint8_t *data, size_t len) override {
    Entry *free_entry = nullptr;
    for (Entry &e : entries_) {
      if (e.used && e.key == key) {
        free_entry = &e;
        break;
      }
      if (!e.used && free_entry == nullptr)
        free_entry = &e;
    }
    if (free_entry == nullptr || len > sizeof(free_entry->bytes))
      return Status::kNoMemory;
    free_entry->used = true;
    free_entry->key = key;
    free_entry->len = len;
    std::memcpy(free_entry->bytes, data, len);
    return Status::kOk;
  }
  Status sync() override { return Status::kOk; }

 private:
  struct Entry {
    bool used = false;
    uint32_t key = 0;
    size_t len = 0;
    uint8_t bytes[vcore::Store::kMaxBytes] = {};
  };
  Entry entries_[16];
};

// The stand-in master and capture arena (see the top of this file).
class StandIn final : public vcore::LineUser, public esphome::visonic::RxTap, public vcore::FilmSource {
 public:
  StandIn(vcore::LineScheduler &line, vcore::PanelState &state, vcore::CloudUplink &uplink)
      : line_(line), decoder_(state, arena_), uplink_(uplink) {}

  void on_rx(ByteView bytes) override { line_.on_bytes(bytes, ::now_ms()); }

  void on_line(const vcore::LineNote &note) override {
    const ms_t now = ::now_ms();
    if (note.kind == vcore::LineNoteKind::kSettlePoll) {
      poll(now);
    } else if (note.kind == vcore::LineNoteKind::kFrame && note.status == Status::kOk) {
      decoder_.on_panel_frame(note.frame, now);
      if (note.frame.size > 2 && note.frame[1] == 0xF4)
        film(note.frame, now);
    }
  }

  void poll(ms_t now) {
    static const uint8_t kStatus[] = {0x0D, 0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
    vcore::LineRequest r;
    r.owner = vcore::LineOwner::kMaster;
    r.origin = vcore::LineOrigin::kInternal;
    r.kind = vcore::LineKind::kMUrg;
    r.frame = ByteView(kStatus, sizeof(kStatus));
    r.matcher = [](const void *, ByteView f) { return f.size > 1 && f[1] == 0xA5; };
    (void) line_.submit(r, now);
    last_poll_ = now;
    polls++;
  }

  void tick(ms_t now) {
    decoder_.tick(now);
    if (now - last_poll_ >= 20000)
      poll(now);
  }

  // ---- the capture arena (FilmSource)
  ByteView film_bytes(uint8_t slot) override { return ByteView(slots_[slot].bytes, slots_[slot].size); }
  uint8_t *film_tail(uint8_t slot) override { return slots_[slot].bytes + slots_[slot].size; }
  void film_done(uint8_t slot, vcore::FilmOutcome outcome) override {
    slots_[slot].used = false;
    std::printf("[%llu] rig arena: slot %u released, cloud outcome %d\n", (unsigned long long) ::now_ms(), slot, (int) outcome);
  }

  unsigned polls = 0;
  unsigned files_done = 0;
  unsigned files_posted = 0;

 private:
  struct Slot {
    bool used = false;
    uint16_t size = 0;
    uint8_t bytes[16384 + 2] = {};
  };
  struct Held {
    bool used = false;
    uint8_t slot = 0;
    uint8_t image_id = 0;
    bool audio = false;
  };

  void film(ByteView frame, ms_t now) {
    if (frame[2] == 0x03 && frame.size >= 17) {
      const uint8_t zone = frame[7], uid = frame[8], total = frame[16];
      if (!have_capture_ || zone != zone_ || uid != uid_) {
        have_capture_ = true;
        zone_ = zone;
        uid_ = uid;
        count_ = 0;
        seen_ = 0;
        held_.used = false;
        cloud_ = uplink_.take_capture_tag(static_cast<uint8_t>(10 * (zone / 16) + zone % 16), now);  // the tag is binary, the header BCD
        std::printf("[%llu] rig arena: capture zone %02x uid %02x, %s\n", (unsigned long long) now, zone, uid, cloud_ ? "the cloud's" : "not the cloud's");
      }
      if (total != 0xFF && count_ == 0) {
        count_ = total;
        if (held_.used) {
          post(held_.slot, held_.image_id, held_.audio, now);
          held_.used = false;
        }
      }
    }
    vcore::FilmFile done;
    const vcore::FilmStep step = assembler_.feed(frame, &done);
    if (step != vcore::FilmStep::kDone && step != vcore::FilmStep::kBadCrc && step != vcore::FilmStep::kTooLarge)
      return;
    // Acknowledge every file (G0 ruling): good, a bad CRC asked for again only as pyvisonic does.
    (void) line_.submit_image_ack(done.zone_bcd, done.uid, done.image_id, step == vcore::FilmStep::kBadCrc ? 1 : 0, done.last, now);
    if (step != vcore::FilmStep::kDone)
      return;
    const uint32_t bit = 1u << (done.image_id & 0x1F);
    if ((seen_ & bit) != 0)
      return;  // a resend of a file already in hand or posted: acknowledged, not stored again
    seen_ |= bit;
    files_done++;
    if (!cloud_)
      return;
    uint8_t slot = 0xFF;
    for (uint8_t s = 0; s < 2; s++) {
      if (!slots_[s].used) {
        slot = s;
        break;
      }
    }
    if (slot == 0xFF || done.data.size > 16384)
      return;  // no room: lost for the cloud (the master's pacing is Phase 3b's)
    slots_[slot].used = true;
    slots_[slot].size = static_cast<uint16_t>(done.data.size);
    std::memcpy(slots_[slot].bytes, done.data.data, done.data.size);
    if (count_ == 0) {
      held_ = Held{true, slot, done.image_id, done.audio};
      return;
    }
    post(slot, done.image_id, done.audio, now);
  }

  void post(uint8_t slot, uint8_t image_id, bool audio, ms_t now) {
    vcore::FilmPost p;
    p.slot = slot;
    p.zone_bcd = zone_;
    p.uid = uid_;
    p.count = count_;
    p.index = static_cast<uint16_t>(audio || image_id == 0 ? count_ - 1 : image_id - 1);
    p.audio = audio;
    if (uplink_.post_film(p, now))
      files_posted++;
    else
      slots_[slot].used = false;
  }

  vcore::LineScheduler &line_;
  vcore::CaptureArena arena_;  // the 3b decoder takes the arena; this stand-in's film path keeps its own slots
  vcore::PanelDecoder decoder_;
  vcore::CloudUplink &uplink_;
  ms_t last_poll_ = 0;
  uint8_t assembly_[16384] = {};
  vcore::F4Assembler assembler_{assembly_, sizeof(assembly_)};
  Slot slots_[2];
  bool have_capture_ = false;
  bool cloud_ = false;
  uint8_t zone_ = 0, uid_ = 0;
  uint16_t count_ = 0;
  uint32_t seen_ = 0;
  Held held_;
};

uint16_t env_port(const char *name) {
  const char *v = std::getenv(name);
  const long n = v != nullptr ? std::strtol(v, nullptr, 10) : 0;
  return n > 0 && n < 65536 ? static_cast<uint16_t>(n) : 0;
}

bool has_flag(const char *list, const char *flag) {
  if (list == nullptr)
    return false;
  const size_t n = std::strlen(flag);
  for (const char *p = list; *p != '\0';) {
    const char *end = std::strchr(p, ',');
    const size_t len = end != nullptr ? static_cast<size_t>(end - p) : std::strlen(p);
    if (len == n && std::strncmp(p, flag, n) == 0)
      return true;
    p = end != nullptr ? end + 1 : p + len;
  }
  return false;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::signal(SIGTERM, on_signal);
  std::signal(SIGINT, on_signal);
  const uint16_t panel_port = env_port("VCORE_PANEL_PORT");
  const uint16_t cloud_port = env_port("VCORE_CLOUD_PORT");
  const uint16_t https_port = env_port("VCORE_HTTPS_PORT");
  const char *allow = std::getenv("VCORE_RIG_ALLOW");
  const char *seconds_text = std::getenv("VCORE_RIG_SECONDS");
  const long seconds = seconds_text != nullptr ? std::strtol(seconds_text, nullptr, 10) : 40;
  if (panel_port == 0 || cloud_port == 0 || https_port == 0) {
    std::printf("cloud rig: VCORE_PANEL_PORT, VCORE_CLOUD_PORT and VCORE_HTTPS_PORT are needed\n");
    return 2;
  }

  static RigClock clock;
  static RigRandom random;
  static RigLog log;
  static RigStore store;
  static esphome::visonic::TcpSerial serial;
  static esphome::visonic::HttpsWorker https;
  static esphome::visonic::TcpLink tcp;
  serial.configure("127.0.0.1", panel_port);
  https.set_stub_port(https_port);
  https.setup();
  static vcore::Core core(vcore::Ports{clock, random, store, log, serial, https, tcp});
  static vcore::PanelState state;
  static vcore::LineScheduler line(serial, store, state);
  static vcore::CloudUplink uplink(core, line);
  static StandIn master(line, state, uplink);
  serial.tap_rx(&master);
  line.set_user(vcore::LineOwner::kMaster, &master);
  (void) vcore::mark_first_boot(store);
  line.load_budget();
  line.set_line_up(true);
  line.set_panel_type_known(true);
  state.set_up(true);
  state.set_mode(vcore::MasterMode::kPowerlink);  // the stand-in's claim: Phase 3b's master earns it

  vcore::CloudUplinkConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = cloud_port;
  cfg.https_port = https_port;
  cfg.panel_id = "1a2b3c";
  cfg.flags.allow_arm = has_flag(allow, "arm");
  cfg.flags.allow_write = has_flag(allow, "write");
  cfg.flags.allow_download = has_flag(allow, "download");
  cfg.flags.allow_images = has_flag(allow, "images");
  cfg.flags.allow_code_reads = has_flag(allow, "code_reads");
  cfg.flags.allow_mute = has_flag(allow, "mute");
  cfg.flags.dry_run = has_flag(allow, "dry_run");
  // The mock cloud's stand-in mute body (the fixture user code, then 14 zeros), for the profile
  // that models a firmware with a body on its list. The firmware's own list is empty.
  static const uint8_t kStandIn[16] = {0x12, 0x34};
  static const uint8_t kStandInCare[16] = {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  static const vcore::CloudMuteBody kStandInList[1] = {{kStandIn, kStandInCare, 16}};
  if (std::getenv("VCORE_RIG_MUTE_STAND_IN") != nullptr)
    cfg.flags.mute_bodies = vcore::CloudMuteList{kStandInList, 1};
  uplink.set_film_source(&master);
  core.attach_cloud(&uplink);
  core.tick(now_ms());
  if (uplink.start(cfg, now_ms()) != Status::kOk) {
    std::printf("cloud rig: the uplink did not start\n");
    return 2;
  }
  std::printf("cloud rig: started, allow=%s, %ld s\n", allow != nullptr ? allow : "none", seconds);
  master.poll(now_ms());

  // The run ends once the mock cloud has gone: every scenario starts it with --until-met, so it
  // stops by itself when every requirement is met and nothing is in flight. After the minimum
  // time the rig waits for two dials in a row to be refused, at most 120 s past the minimum.
  const ms_t until = now_ms() + static_cast<ms_t>(seconds) * 1000;
  ms_t worst_gap = 0, last = now_ms();
  uint32_t sessions_seen = 0, failures_at_session = 0;
  const auto quiet = [&](ms_t) {
    const vcore::CloudLink &link = uplink.link();
    if (link.stats().sessions != sessions_seen) {
      sessions_seen = link.stats().sessions;
      failures_at_session = link.stats().connect_failures;
    }
    if (cfg.flags.dry_run)
      return true;
    return !link.up() && link.stats().connect_failures >= failures_at_session + 2;
  };
  while (!g_stop && (now_ms() < until || !quiet(now_ms())) && now_ms() < until + 120000) {
    const ms_t now = now_ms();
    (void) quiet(now);
    if (now - last > worst_gap)
      worst_gap = now - last;
    last = now;
    serial.poll(core, now);
    tcp.poll(core, now);
    https.poll(core, now);
    line.tick(now);
    master.tick(now);
    core.tick(now);
    serial.flush(now);
    // Trace for a person reading the log: why a request was not admitted, and the cloud's
    // session mode as the scheduler holds it.
    {
      static uint32_t drops_seen[static_cast<size_t>(vcore::CloudDrop::kCount)] = {};
      static bool held_seen = false;
      const vcore::CloudRole::Stats &st = uplink.role().stats();
      for (size_t i = 0; i < static_cast<size_t>(vcore::CloudDrop::kCount); i++) {
        if (st.drops[i] != drops_seen[i]) {
          drops_seen[i] = st.drops[i];
          std::printf("[%llu] rig trace: a cloud request was not admitted, reason %u\n", (unsigned long long) now, (unsigned) i);
        }
      }
      if (line.session_held() != held_seen) {
        held_seen = line.session_held();
        if (held_seen)
          std::printf("[%llu] rig trace: the scheduler's session mode is held\n", (unsigned long long) now);
        else
          std::printf("[%llu] rig trace: the scheduler's session mode is released (%s, held %llu ms)\n", (unsigned long long) now,
                      vcore::line_release_name(line.last_release().why), (unsigned long long) line.last_release().held_ms);
      }
    }
    esphome::App.wait_for_wake(2000);  // at most 2 ms, less when the worker finishes a job
  }
  const vcore::CloudLink::Stats &ls = uplink.link().stats();
  const vcore::CloudRole::Stats &rs = uplink.role().stats();
  const vcore::UplinkJobs::Stats &js = uplink.jobs().stats();
  std::printf(
      "cloud rig RESULT: sessions=%u hellos=%u hangups=%u fast_redials=%u resends=%u requests=%u admitted=%u written=%u "
      "replies_up=%u withheld=%u acks_relayed=%u acks_synth=%u acks_again=%u acks_no_data=%u cache_answers=%u cloud_sessions=%u "
      "refused=%u polls=%u polls_ok=%u max_poll_gap_ms=%llu posts=%u posts_ok=%u files=%u files_posted=%u logins=%u "
      "panel_written=%u state_polls=%u worst_loop_gap_ms=%llu\n",
      ls.sessions, ls.hellos, ls.hangups, ls.redials_fast, ls.resends, rs.requests, rs.admitted, rs.written, rs.replies_up,
      rs.replies_withheld, rs.acks_relayed, rs.acks_synth, rs.acks_again, rs.acks_no_data, rs.cache_answers, rs.sessions,
      rs.drops[static_cast<size_t>(vcore::CloudDrop::kNotAllowed)] + rs.drops[static_cast<size_t>(vcore::CloudDrop::kFlag)], js.polls,
      js.polls_ok, (unsigned long long) js.max_poll_gap_ms, js.posts, js.posts_ok, master.files_done, master.files_posted,
      line.stats().logins, line.stats().written, master.polls, (unsigned long long) worst_gap);
  core.attach_cloud(nullptr);
  std::fflush(stdout);
  std::_Exit(0);  // the HTTPS worker's thread is not joined: nothing of it is wanted any more
}
