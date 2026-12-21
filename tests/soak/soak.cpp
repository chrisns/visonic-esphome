// THE VIRTUAL-TIME SOAK (the project plan, Phase 7): 60 simulated days of the core, in seconds.
//
// What runs, on the native suite's test doubles and nothing else:
//   * the Core, wired as the adapter wires it, with a log sink that renders every line it is
//     given and scans it for every encoding of the fixture codes (the core's half of the
//     log-sink scan; tests/logscan/scan.py is the half for the programs' own logs);
//   * the Phase 3a observer chain (PanelState, PanelDecoder, TapObserver), fed both
//     directions of all 50 oracle traces (tests/scenarios), one trace after another, one full
//     round every 6 hours;
//   * the cloud's keep-alive as an HTTPS job every 4 minutes, a TCP echo run every hour, and
//     the boot self-test (a coroutine with timers) once a day;
//   * fixt (test review F6): a second Core wired as the integrated firmware is: the PowerLink
//     master against the scripted panel (tests/native/vt_panel_sim.h), the cloud side (the
//     capture arena and the uplink, dialling a peer that never answers, so it redials all
//     60 days), and the config engine configured with the build's map and code. Once a day
//     Home Assistant arms and disarms and a person reads a setting. Its log goes to the same
//     scanned sink, which must see lines: a sink that saw nothing proves nothing.
// The clock starts 10 s below 2^32 ms, so that a 32-bit millisecond count would wrap twice
// (at 2^32 and at 2^33) in the 60 days.
//
// A counting allocator replaces the global operator new and delete. The first simulated day
// is the warm-up. At the end of every later day, with the core at rest, nothing may have
// grown: live allocations and their bytes, the coroutine frame pool's use and its high water,
// the timers armed, the core's largest steps and timers per entry. Every keep-alive, echo and
// self-test of every day must have completed, the same number each day, before and after
// both wraps.
//
// Output: one line per 10 days and a RESULT line. Exit 0 when every check held. A planted
// control in the same binary proves each check can fail (soak --control NAME, see main).
// Native builds only: it reads the trace files.

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include <dirent.h>

#include "vc_cloud_side.h"
#include "vc_core.h"
#include "vc_coro.h"
#include "vc_decode.h"
#include "vc_map.h"
#include "vc_master.h"
#include "vc_panel_state.h"
#include "vc_tap.h"
#include "vt.h"
#include "vt_jsonl.h"
#include "vt_panel_sim.h"
#include "vt_stubs.h"

using namespace vcore;

// ---------------------------------------------------------------------------- the counting allocator

namespace {
struct AllocCounts {
  uint64_t calls = 0;
  int64_t live = 0;
  int64_t live_bytes = 0;
};
AllocCounts g_alloc;
// A header in front of each block keeps its size, so that delete can count the bytes.
constexpr size_t kHead = 16;

void *counted_new(size_t size) {
  void *raw = std::malloc(size + kHead);
  if (raw == nullptr)
    std::abort();  // no exceptions in this build
  std::memcpy(raw, &size, sizeof(size));
  g_alloc.calls++;
  g_alloc.live++;
  g_alloc.live_bytes += static_cast<int64_t>(size);
  return static_cast<char *>(raw) + kHead;
}

void counted_delete(void *p) {
  if (p == nullptr)
    return;
  char *raw = static_cast<char *>(p) - kHead;
  size_t size = 0;
  std::memcpy(&size, raw, sizeof(size));
  g_alloc.live--;
  g_alloc.live_bytes -= static_cast<int64_t>(size);
  std::free(raw);
}
}  // namespace

void *operator new(size_t size) { return counted_new(size); }
void *operator new[](size_t size) { return counted_new(size); }
void *operator new(size_t size, const std::nothrow_t &) noexcept { return counted_new(size); }
void *operator new[](size_t size, const std::nothrow_t &) noexcept { return counted_new(size); }
void operator delete(void *p) noexcept { counted_delete(p); }
void operator delete[](void *p) noexcept { counted_delete(p); }
void operator delete(void *p, size_t) noexcept { counted_delete(p); }
void operator delete[](void *p, size_t) noexcept { counted_delete(p); }

// ---------------------------------------------------------------------------- the log sink and its scan

namespace {

// Every encoding of the fixture codes, generated from tests/logscan/scan.py (`--c-needles`) by
// the soak's make target, so that the two scans look for the same strings.
struct Needle {
  const char *what;
  const char *text;
};
const Needle kNeedles[] = {
#include "soak_needles.inc"
};

bool alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// The needle as a word of its own in `line` (not part of a longer number or hex run).
bool holds(const char *line, const char *needle) {
  const size_t n = std::strlen(needle);
  for (const char *at = std::strstr(line, needle); at != nullptr; at = std::strstr(at + 1, needle)) {
    const bool left = at == line || !alnum(at[-1]);
    const bool right = !alnum(at[n]);
    if (left && right)
      return true;
  }
  return false;
}

class ScanLog final : public Log {
 public:
  void text(LogLevel, const char *message) override { scan(message); }
  void number(LogLevel, const char *what, int64_t value) override {
    char line[160];
    std::snprintf(line, sizeof(line), "%s %" PRId64 " 0x%" PRIx64 " 0x%" PRIX64, what, value, static_cast<uint64_t>(value),
                  static_cast<uint64_t>(value));
    scan(line);
  }
  void frame(LogLevel, const char *what, const RedactedFrame &redacted) override {
    static char rendered[RedactedFrame::kMaxText];
    (void) redacted.render(rendered, sizeof(rendered));
    scan(what);
    scan(rendered);
  }
  void scan(const char *line) {
    if (deaf)
      return;  // the planted control 'silent': a sink that is handed nothing
    lines++;
    for (const Needle &needle : kNeedles) {
      if (holds(line, needle.text)) {
        hits++;
        if (hits <= 5)
          std::printf("LOG LEAK: %s in \"%s\"\n", needle.what, line);
      }
    }
  }
  uint64_t lines = 0;
  uint64_t hits = 0;
  bool deaf = false;
};

// ---------------------------------------------------------------------------- the traffic

// Both directions of every oracle trace, loaded once (before the warm-up), into fixed space.
struct Frame {
  uint32_t at_ms;  // from the start of its trace
  uint32_t offset;
  uint16_t size;
  uint8_t dir;  // 0 from the panel, 1 to the panel
  uint8_t trace;
};
constexpr size_t kMaxFrames = 20000;
constexpr size_t kMaxBytes = 600000;
Frame g_frames[kMaxFrames];
uint8_t g_bytes[kMaxBytes];
size_t g_frame_count = 0;
size_t g_byte_count = 0;
uint32_t g_round_ms = 0;  // one round of every trace, back to back with a second between
size_t g_trace_count = 0;

bool load_traces(const char *dir) {
  // Every trace of the directory, in name order.
  static char names[64][96];
  size_t count = 0;
  DIR *d = opendir(dir);
  if (d == nullptr)
    return false;
  while (const dirent *entry = readdir(d)) {
    const size_t len = std::strlen(entry->d_name);
    if (len > 6 && len < sizeof(names[0]) && std::strcmp(entry->d_name + len - 6, ".jsonl") == 0 && count < 64)
      std::memcpy(names[count++], entry->d_name, len + 1);
  }
  closedir(d);
  std::qsort(names, count, sizeof(names[0]), [](const void *a, const void *b) {
    return std::strcmp(static_cast<const char *>(a), static_cast<const char *>(b));
  });
  g_trace_count = count;
  uint32_t base = 0;
  uint8_t trace = 0;
  for (size_t i = 0; i < count; i++) {
    const char *name = names[i];
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s", dir, name);
    vt::JsonFile file(path);
    if (!file.is_open()) {
      std::printf("soak: cannot open %s\n", path);
      return false;
    }
    vt::JsonLine line;
    uint32_t last = 0;
    while (file.next(&line)) {
      int64_t t_ms = 0;
      size_t len = 0;
      if (!line.str_equals("ch", "panel") || !line.has("hex") || !line.get_int("t_ms", &t_ms))
        continue;
      bool heard = true;
      if (line.get_bool("heard", &heard) && !heard)
        continue;
      if (g_frame_count >= kMaxFrames ||
          !line.get_hex("hex", g_bytes + g_byte_count, kMaxBytes - g_byte_count, &len) || len == 0)
        return false;
      Frame &f = g_frames[g_frame_count++];
      f.at_ms = base + static_cast<uint32_t>(t_ms);
      f.offset = static_cast<uint32_t>(g_byte_count);
      f.size = static_cast<uint16_t>(len);
      f.dir = line.str_equals("dir", "rx") ? 0 : 1;
      f.trace = trace;
      g_byte_count += len;
      last = static_cast<uint32_t>(t_ms);
    }
    if (file.failed())
      return false;
    base += last + 1000;
    trace++;
  }
  g_round_ms = base;
  return g_frame_count > 0;
}

// ---------------------------------------------------------------------------- the rig

constexpr ms_t kStartMs = (static_cast<ms_t>(1) << 32) - 10000;
constexpr ms_t kDayMs = 24ull * 3600 * 1000;
constexpr uint32_t kDays = 60;
constexpr ms_t kKeepAliveMs = 240000;
constexpr ms_t kEchoMs = 3600000;
constexpr ms_t kRoundEveryMs = 6ull * 3600 * 1000;

struct Soak {
  vt::VirtualClock clock;
  vt::SeqRandom random;
  vt::MemStore store;
  ScanLog log;
  vt::ScriptedSerial serial{clock};
  vt::ScriptedHttps https{clock};
  vt::ScriptedTcp tcp{clock};
  Core core{Ports{clock, random, store, log, serial, https, tcp}};
  PanelState state;
  CaptureArena arena;
  PanelDecoder decoder{state, arena};
  TapObserver tap{state, decoder, serial};

  uint32_t self_tests_done = 0;
  uint32_t self_tests_ok = 0;

  static void self_test_done(void *ctx, Ticket, Status status) {
    auto *soak = static_cast<Soak *>(ctx);
    soak->self_tests_done++;
    if (status == Status::kOk)
      soak->self_tests_ok++;
  }

  // One pass of the adapter's loop at `now`, as vt::Rig::pass does it.
  void pass(ms_t now) {
    clock.now = now;
    serial.advance(now);
    uint8_t chunk[128];
    for (;;) {
      const size_t count = serial.read(chunk, sizeof(chunk));
      if (count == 0)
        break;
      core.on_bytes(Dir::kFromPanel, ByteView(chunk, count), now);
    }
    (void) tcp.deliver_due(core, now);
    (void) https.deliver_due(core, now);
    core.tick(now);
    tap.tick(now);
  }

  // Everything that is due up to `until`, each at its own time; then the clock at `until`.
  void run_until(ms_t until) {
    for (int guard = 0; guard < 1000000; guard++) {
      ms_t next = until;
      ms_t at = 0;
      if (serial.next_arrival(&at) && at < next)
        next = at;
      if (tcp.next_due(&at) && at < next)
        next = at;
      if (https.next_due(&at) && at < next)
        next = at;
      if (core.next_wake(&at) && at < next)
        next = at;
      if (tap.next_wake(&at) && at < next)
        next = at;
      if (next < clock.now)
        next = clock.now;
      pass(next);
      if (next >= until)
        return;
    }
    VT_CHECK(false);  // the loop never reached `until`
  }
};

// fixt (test review F6): the integrated firmware's core on the same virtual time.
constexpr uint8_t kDownloadCode[2] = {0x56, 0x78};  // the fixture code (INDEX.md section 12)

struct MasterSoak {
  vt::VirtualClock clock;
  vt::SeqRandom random{0x50a6};
  vt::MemStore store;
  vt::PanelSim sim;
  vt::ScriptedHttps https{clock};
  vt::ScriptedTcp tcp{clock};
  alignas(Core) unsigned char core_mem[sizeof(Core)];
  alignas(CloudSide) unsigned char side_mem[sizeof(CloudSide)];
  Core *core = nullptr;
  CloudSide *side = nullptr;
  bool cloud_started = false;
  uint32_t cfg_done = 0;

  static void cfg_finished(void *ctx, Ticket, Status) { static_cast<MasterSoak *>(ctx)->cfg_done++; }

  void start(Log &log, ms_t now) {
    (void) mark_first_boot(store);
    (void) save(store, BaudRecord::of(38400));
    sim.start_at(static_cast<int64_t>(now));
    clock.now = now;
    tcp.echo = false;  // the cloud's session peer never answers: the uplink redials for 60 days
    core = new (core_mem) Core(Ports{clock, random, store, log, sim, https, tcp});
    MasterConfig cfg;
    cfg.have_download_code = cfg.have_user_code = true;
    cfg.download_code[0] = kDownloadCode[0];
    cfg.download_code[1] = kDownloadCode[1];
    cfg.user_code[0] = 0x12;
    cfg.user_code[1] = 0x34;
    core->link().attach_master(cfg, now);
    side = new (side_mem) CloudSide(*core);
    CloudUplinkConfig up;
    up.host = "127.0.0.1";
    up.port = 5001;
    up.https_port = 8443;
    up.panel_id = "1a2b3c";
    up.flags.allow_arm = up.flags.allow_write = up.flags.allow_download = up.flags.allow_images = true;
    up.flags.allow_code_reads = up.flags.allow_mute = true;  // a full-feature YAML: every cloud flag on
    cloud_started = side->start(up, true, now) == Status::kOk;
    CfgOptions options;
    for (unsigned i = 0; i < PanelMap::baked(); i++) {
      const Result<PanelMap> map = PanelMap::at(i);
      if (map.ok() && map.value.panel_type() == core->link().master.config().panel_type) {
        options.map = map.value;
        break;
      }
    }
    options.download_code = kDownloadCode;
    options.allow_write = options.allow_enrol = true;
    core->cfg().configure(options);
  }

  // Everything due up to `until`: the panel's frames and the core's timers through the
  // scripted panel, the TCP and HTTPS completions as the adapter hands them over.
  void run_until(ms_t until) {
    for (int guard = 0; guard < 1000000; guard++) {
      const ms_t now = static_cast<ms_t>(sim.now());
      clock.now = now;
      if (!https.busy())  // the cloud's keep-alive answer: poll again in 60 s
        https.plan(300, Status::kOk, "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\n{\"ka_time\":60}");
      (void) tcp.deliver_due(*core, now);
      (void) https.deliver_due(*core, now);
      if (now >= until)
        return;
      ms_t step = until;
      ms_t at = 0;
      if (tcp.next_due(&at) && at < step)
        step = at;
      if (https.next_due(&at) && at < step)
        step = at;
      if (step <= now)
        step = now + 1;
      // A job or a connect submitted inside the panel's run is due later than this loop knew:
      // hand completions over at least once a second, as the adapter's loop would.
      if (step > now + 1000)
        step = now + 1000;
      sim.run(*core, clock, static_cast<int64_t>(step));
    }
    VT_CHECK(false);  // the loop never reached `until`
  }
  bool config_job() {
    CfgRequest r{};
    r.op = CfgOp::kGet;
    std::strncpy(r.key, "EE_KP_BEEPS_VOL_LEVEL", sizeof(r.key) - 1);  // a setting read by index, no session
    return core->cfg().start(r, Completion{&MasterSoak::cfg_finished, this}).ok();
  }
};

struct DaySnapshot {
  int64_t live = 0;
  int64_t live_bytes = 0;
  uint16_t pool_high = 0;
  uint32_t max_steps = 0;
  uint32_t max_timers = 0;
};

DaySnapshot snapshot(Soak &soak) {
  DaySnapshot s;
  s.live = g_alloc.live;
  s.live_bytes = g_alloc.live_bytes;
  s.pool_high = FramePool::stats().high_water;
  s.max_steps = soak.core.stats().max_steps;
  s.max_timers = soak.core.stats().max_timers;
  return s;
}

}  // namespace

int main(int argc, char **argv) {
  // Planted controls: each makes one check fail, so that the check is shown to bite.
  //   leak      an allocation every day that is never freed
  //   logleak   the user code written to the core's log sink once
  //   stall32   the keep-alive is not started again after the clock passes 2^32
  //   silent    the log sink is handed nothing (fixt, F6): the log check must not pass on zero lines
  const char *control = argc > 2 && std::strcmp(argv[1], "--control") == 0 ? argv[2] : "";
  const char *traces = std::getenv("SOAK_TRACES");
  if (traces == nullptr)
    traces = "tests/scenarios";
  if (!load_traces(traces)) {
    std::printf("soak RESULT: FAIL why=the traces could not be loaded from %s\n", traces);
    return 1;
  }

  static Soak soak;
  soak.log.deaf = std::strcmp(control, "silent") == 0;
  soak.clock.now = kStartMs;
  soak.core.tick(kStartMs);
  soak.tap.start(kStartMs, 38400);
  // fixt (F6): the integrated core, on the same clock, logging into the same sink.
  static MasterSoak master;
  master.start(soak.log, kStartMs);
  ms_t next_arm = kStartMs + 2 * 3600 * 1000;
  ms_t next_disarm = next_arm + 120000;
  ms_t next_cfg = kStartMs + 3 * 3600 * 1000;
  uint32_t arms_asked = 0, disarms_asked = 0, cfg_asked = 0;
  uint32_t master_bad_days = 0, master_quiet_days = 0;
  int day_logins_max = 0;
  int logins_at_day = 0, arms_at_day = 0, disarms_at_day = 0;
  uint32_t dials_at_day = 0, cfg_at_day = 0, polls_ok_at_day = 0;

  ms_t next_keepalive = kStartMs + 1000;
  ms_t next_echo = kStartMs + 2000;
  ms_t next_round = kStartMs + 5000;
  ms_t next_self_test = kStartMs + 3000;
  size_t frame_at = g_frame_count;  // no round in progress
  ms_t round_start = 0;
  uint32_t keepalives = 0, echoes = 0, echo_failures = 0, rounds = 0;
  uint32_t round_events = 0, round_hash = 2166136261u, ref_events = 0, ref_hash = 0, rounds_unlike = 0;
  uint32_t day_keepalives = 0, day_echoes = 0;
  uint32_t first_day_keepalives = 0, first_day_echoes = 0;
  DaySnapshot warm;
  bool warmed = false;
  uint32_t grew = 0, uneven_days = 0;
  bool crossed32 = false, crossed33 = false;
  uint32_t keepalives_after_33 = 0;
  const ms_t end = kStartMs + kDays * kDayMs;
  ms_t day_end = kStartMs + kDayMs;
  uint32_t day = 0;
  void *planted = nullptr;
  (void) planted;

  while (soak.clock.now < end) {
    // The next thing the soak itself does.
    ms_t next = next_keepalive;
    if (next_echo < next)
      next = next_echo;
    if (next_round < next)
      next = next_round;
    if (next_self_test < next)
      next = next_self_test;
    if (frame_at < g_frame_count && round_start + g_frames[frame_at].at_ms < next)
      next = round_start + g_frames[frame_at].at_ms;
    if (day_end < next)
      next = day_end;
    if (next_arm < next)
      next = next_arm;
    if (next_disarm < next)
      next = next_disarm;
    if (next_cfg < next)
      next = next_cfg;
    soak.run_until(next);
    master.run_until(next);
    const ms_t now = soak.clock.now;
    // fixt (F6): Home Assistant arms and disarms once a day, and a person reads a setting.
    if (now >= next_arm) {
      next_arm += kDayMs;
      if (master.core->link().master.command(Command::kArmAway, Origin::kHaAction, 0, 0, now) == MasterResult::kSuccess)
        arms_asked++;
    }
    if (now >= next_disarm) {
      next_disarm += kDayMs;
      if (master.core->link().master.command(Command::kDisarm, Origin::kHaAction, 0, 0, now) == MasterResult::kSuccess)
        disarms_asked++;
    }
    if (now >= next_cfg) {
      next_cfg += kDayMs;
      if (master.config_job())
        cfg_asked++;
    }
    if (now >= (static_cast<ms_t>(1) << 32))
      crossed32 = true;
    if (now >= (static_cast<ms_t>(1) << 33))
      crossed33 = true;

    if (frame_at < g_frame_count && now >= round_start + g_frames[frame_at].at_ms) {
      const Frame &f = g_frames[frame_at++];
      soak.tap.on_bytes(f.dir == 0 ? Dir::kFromPanel : Dir::kToPanel, ByteView(g_bytes + f.offset, f.size), now);
      // What the observer decoded: every event, folded into this round's count and hash (the
      // times left out: they differ from round to round by design).
      DecodeEvent event;
      while (soak.state.next_event(&event)) {
        round_events++;
        const uint32_t fields[] = {static_cast<uint32_t>(event.kind), event.zone, static_cast<uint32_t>(event.cond),
                                   static_cast<uint32_t>(event.image), event.finished, event.zone_known,
                                   static_cast<uint32_t>(event.problem), static_cast<uint16_t>(event.name),
                                   static_cast<uint16_t>(event.code), event.baud};
        for (uint32_t v : fields)
          round_hash = (round_hash ^ v) * 16777619u;
      }
      if (frame_at == g_frame_count) {
        // A round ended. From the second round on, each must decode exactly as the second did.
        if (rounds == 2) {
          ref_events = round_events;
          ref_hash = round_hash;
        } else if (rounds > 2 && (round_events != ref_events || round_hash != ref_hash)) {
          rounds_unlike++;
        }
        round_events = 0;
        round_hash = 2166136261u;
      }
    }
    if (now >= next_round) {
      next_round += kRoundEveryMs;
      if (frame_at >= g_frame_count) {
        frame_at = 0;
        round_start = now;
        rounds++;
      }
    }
    if (now >= next_keepalive) {
      next_keepalive += kKeepAliveMs;
      const bool stalled = std::strcmp(control, "stall32") == 0 && crossed32;
      if (!stalled && !soak.https.busy()) {
        soak.https.plan(300, Status::kOk, "HTTP/1.1 200 OK\r\n\r\n");
        if (soak.core.self_test().start_job(8443, 10000).ok()) {
          keepalives++;
          day_keepalives++;
          if (crossed33)
            keepalives_after_33++;
        }
      }
    }
    if (now >= next_echo) {
      next_echo += kEchoMs;
      const SelfTest::EchoState was = soak.core.self_test().echo_state();
      if (was == SelfTest::EchoState::kFailed)
        echo_failures++;
      if (was != SelfTest::EchoState::kConnecting && was != SelfTest::EchoState::kRunning &&
          soak.core.self_test().start_echo("127.0.0.1", 5001, 512) == Status::kOk) {
        echoes++;
        day_echoes++;
      }
    }
    if (now >= next_self_test) {
      next_self_test += kDayMs;
      (void) soak.core.self_test().start(Completion{&Soak::self_test_done, &soak}, false);
    }
    if (now >= day_end) {
      // Let everything in flight finish, then judge the day at rest.
      soak.run_until(now + 2000);
      master.run_until(now + 2000);
      day++;
      {
        // fixt (F6): the integrated core's day: one arm and one disarm reached the panel, the
        // setting read finished, the master is in PowerLink with no session open, the
        // uplink kept dialling, and the logins stay inside the start's cap.
        vt::PanelSim &sim = master.sim;
        const int day_logins = sim.logins - logins_at_day;
        if (day_logins > day_logins_max)
          day_logins_max = day_logins;
        const uint32_t dials = master.side->uplink().link().stats().dials;
        const uint32_t polls_ok = master.side->uplink().jobs().stats().polls_ok;
        const bool good = sim.arms - arms_at_day == 1 && sim.disarms - disarms_at_day == 1 && master.cfg_done - cfg_at_day == 1 &&
                          master.core->link().state.mode() == MasterMode::kPowerlink && !sim.session &&
                          !master.core->link().line.session_held() && day_logins <= static_cast<int>(kStartLoginMax) &&
                          sim.logins_while_armed == 0 && sim.logins_other_code == 0 && sim.frames_in_session_foreign == 0;
        if (!good) {
          master_bad_days++;
          if (master_bad_days <= 3)
            std::printf("soak: day %u of the integrated core: arms %d disarms %d settings read %u logins %d mode %s session %d\n",
                        static_cast<unsigned>(day), sim.arms - arms_at_day, sim.disarms - disarms_at_day, master.cfg_done - cfg_at_day,
                        day_logins, master_mode_name(master.core->link().state.mode()), sim.session ? 1 : 0);
        }
        if (dials == dials_at_day || polls_ok == polls_ok_at_day)
          master_quiet_days++;
        polls_ok_at_day = polls_ok;
        logins_at_day = sim.logins;
        arms_at_day = sim.arms;
        disarms_at_day = sim.disarms;
        dials_at_day = dials;
        cfg_at_day = master.cfg_done;
      }
      if (std::strcmp(control, "leak") == 0 && day > 1)
        planted = ::operator new(64);  // the planted leak: never freed
      if (std::strcmp(control, "logleak") == 0 && day == 30)
        soak.log.text(LogLevel::kDebug, "planted: login with 1234");
      const DaySnapshot now_snap = snapshot(soak);
      if (!warmed) {
        warm = now_snap;
        warmed = true;
        first_day_keepalives = day_keepalives;
        first_day_echoes = day_echoes;
      } else {
        if (now_snap.live != warm.live || now_snap.live_bytes != warm.live_bytes || now_snap.pool_high > warm.pool_high ||
            now_snap.max_steps > warm.max_steps || now_snap.max_timers > warm.max_timers)
          grew++;
        // A day has 360 keep-alive slots and 24 echo slots; a slot may straddle midnight.
        if (day_keepalives + 1 < first_day_keepalives || day_echoes + 1 < first_day_echoes)
          uneven_days++;
      }
      VT_CHECK(FramePool::stats().in_use == 0);
      VT_CHECK(!soak.https.busy());
      if (day % 10 == 0)
        std::printf("soak: day %2u, clock %" PRIu64 " ms, live allocations %" PRId64 " (%" PRId64 " bytes), frame pool high water %u, "
                    "keep-alives %u, echoes %u, rounds of the 50 traces %u, log lines %" PRIu64 "\n",
                    static_cast<unsigned>(day), static_cast<uint64_t>(now), now_snap.live, now_snap.live_bytes,
                    static_cast<unsigned>(now_snap.pool_high), static_cast<unsigned>(keepalives), static_cast<unsigned>(echoes),
                    static_cast<unsigned>(rounds), soak.log.lines);
      day_keepalives = 0;
      day_echoes = 0;
      day_end += kDayMs;
    }
  }

  const Core::Stats &stats = soak.core.stats();
  const SelfTest::JobStats &job = soak.core.self_test().job();
  struct Check {
    const char *what;
    bool ok;
  } checks[] = {
      {"60 days passed", day == kDays},
      {"the clock crossed 2^32 and 2^33", crossed32 && crossed33},
      {"keep-alives went on after 2^33", keepalives_after_33 > 1000},
      {"no growth after the warm-up day", grew == 0},
      {"every day did the same work", uneven_days == 0},
      {"every keep-alive finished, and ok", job.finished == keepalives && job.last == Status::kOk && !job.lent},
      {"every echo came back whole", echo_failures == 0 && soak.core.self_test().echo_state() == SelfTest::EchoState::kDone &&
                                     soak.core.self_test().echo().mismatched == 0},
      {"every self-test finished ok", soak.self_tests_done == kDays && soak.self_tests_ok == kDays},
      {"the traces were played, one round every 6 hours", g_trace_count >= 50 && rounds >= kDays * 4 - 1},
      {"no entry point over budget, none re-entered", stats.over_budget == 0 && stats.reentered == 0},
      {"no panel byte dropped", soak.serial.dropped == 0},
      {"the log sink saw lines, and no fixture code in them", soak.log.lines > 0 && soak.log.hits == 0},
      {"the integrated core: the cloud side and the uplink started", master.cloud_started},
      {"the integrated core: every day one arm, one disarm and one setting read, PowerLink at rest, logins inside the cap",
       master_bad_days == 0 && arms_asked == kDays && disarms_asked == kDays && cfg_asked == kDays},
      {"the integrated core: every day the uplink dialled and its keep-alive got answers", master_quiet_days == 0},
      {"the integrated core: no entry point over budget, none re-entered",
       master.core->stats().over_budget == 0 && master.core->stats().reentered == 0},
      {"every round of the traces decoded the same events as the second", ref_events > 0 && rounds_unlike == 0},
      {"no decoded event was dropped", soak.state.events_dropped() == 0},
      {"the native checks held", vt::g_failures == 0},
  };
  bool pass = true;
  for (const Check &c : checks) {
    if (!c.ok) {
      pass = false;
      std::printf("soak: FAILED: %s\n", c.what);
    }
  }
  std::printf("soak RESULT: %s days=%u start_ms=%" PRIu64 " end_ms=%" PRIu64 " keepalives=%u echoes=%u self_tests=%u rounds=%u "
              "frames_per_round=%zu live_allocations=%" PRId64 " live_bytes=%" PRId64 " allocations_made=%" PRIu64
              " frame_pool_high_water=%u max_steps=%u max_timers=%u log_lines=%" PRIu64 " log_hits=%" PRIu64
              " events_per_round=%u rounds_unlike=%u master_logins=%d master_day_logins_max=%d master_arms=%d master_disarms=%d"
              " settings_read=%u cloud_dials=%u cloud_polls_ok=%u control=%s\n",
              pass ? "PASS" : "FAIL", static_cast<unsigned>(day), static_cast<uint64_t>(kStartMs),
              static_cast<uint64_t>(soak.clock.now), static_cast<unsigned>(keepalives), static_cast<unsigned>(echoes),
              static_cast<unsigned>(soak.self_tests_done), static_cast<unsigned>(rounds), g_frame_count, g_alloc.live,
              g_alloc.live_bytes, g_alloc.calls, static_cast<unsigned>(FramePool::stats().high_water),
              static_cast<unsigned>(stats.max_steps), static_cast<unsigned>(stats.max_timers), soak.log.lines, soak.log.hits,
              static_cast<unsigned>(ref_events), static_cast<unsigned>(rounds_unlike), master.sim.logins, day_logins_max,
              master.sim.arms, master.sim.disarms, static_cast<unsigned>(master.cfg_done),
              static_cast<unsigned>(master.side->uplink().link().stats().dials),
              static_cast<unsigned>(master.side->uplink().jobs().stats().polls_ok), control[0] != '\0' ? control : "none");
  return pass ? 0 : 1;
}
