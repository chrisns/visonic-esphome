// The config engine and the line scheduler against the strict mock panel (tools/mock_panel),
// in its firmware profile, on a virtual clock. The panel judges the bytes this program
// wrote; every run must end with zero violations. Host only: it starts the mock as a child
// process and talks to it over two pipes (tests/phase5/mock_bridge.py). No socket.
//
// The master is not built yet (Phase 3b). Its part here is a stand-in that decodes the
// panel's state as the real master would: every 500 ms, and whenever the scheduler asks for
// a state, it reads the mock's status byte and stamps the PanelState. A stand-in that lies
// (it keeps saying "disarmed" while the panel is armed) is the negative control: the mock
// must then record write_while_armed and login_while_armed against the engine's frames.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "vc_cfg_engine.h"
#include "vc_records.h"
#include "vt.h"
#include "vt_stubs.h"

extern char **environ;

namespace {

using vcore::ms_t;

class Bridge {
 public:
  bool open(const char *map_dir, bool keep_start_rule) {
    int to_child[2], from_child[2];
    if (pipe(to_child) != 0 || pipe(from_child) != 0)
      return false;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, to_child[0], 0);
    posix_spawn_file_actions_adddup2(&actions, from_child[1], 1);
    posix_spawn_file_actions_addclose(&actions, to_child[1]);
    posix_spawn_file_actions_addclose(&actions, from_child[0]);
    const char *python = std::getenv("PY") != nullptr ? std::getenv("PY") : "python3";
    char *argv[] = {const_cast<char *>(python), const_cast<char *>("-B"), const_cast<char *>("tests/phase5/mock_bridge.py"),
                    const_cast<char *>(map_dir), const_cast<char *>(keep_start_rule ? "--keep-start-rule" : "--"), nullptr};
    const int rc = posix_spawnp(&pid_, python, &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(to_child[0]);
    close(from_child[1]);
    if (rc != 0)
      return false;
    to_ = fdopen(to_child[1], "w");
    from_ = fdopen(from_child[0], "r");
    return to_ != nullptr && from_ != nullptr;
  }
  void close_all() {
    if (to_ != nullptr) {
      std::fputs("q\n", to_);
      std::fclose(to_);
      to_ = nullptr;
    }
    if (from_ != nullptr) {
      std::fclose(from_);
      from_ = nullptr;
    }
    if (pid_ > 0) {
      int status = 0;
      (void) waitpid(pid_, &status, 0);
      pid_ = 0;
    }
  }
  void send(const char *line) {
    std::fputs(line, to_);
    std::fflush(to_);
  }
  bool read(char *line, size_t cap) { return std::fgets(line, static_cast<int>(cap), from_) != nullptr; }

 private:
  pid_t pid_ = 0;
  FILE *to_ = nullptr;
  FILE *from_ = nullptr;
};

Bridge g_bridge;
bool g_up = false;

size_t hex_to(const char *hex, uint8_t *out, size_t cap) {
  size_t n = 0;
  while (hex[0] != '\0' && hex[1] != '\0' && hex[0] != '\n' && n < cap) {
    unsigned v = 0;
    (void) std::sscanf(hex, "%2x", &v);
    out[n++] = static_cast<uint8_t>(v);
    hex += 2;
  }
  return n;
}

class StandIn final : public vcore::LineUser {
 public:
  void on_line(const vcore::LineNote &note) override {
    if (note.kind == vcore::LineNoteKind::kSettlePoll)
      asked = true;
  }
  bool asked = false;
};

struct MockRig {
  MockRig() {
    wire.rig = this;
    timers.advance(now);
    (void) vcore::mark_first_boot(store);
    line.load_budget();
    line.set_line_up(true);
    line.set_panel_type_known(true);
    line.set_user(vcore::LineOwner::kMaster, &master);
    state.set_up(true);
    state.set_mode(vcore::MasterMode::kPowerlink);
    options.map = vcore::PanelMap::find(8, 63).value;
    static const uint8_t kCode[2] = {0x56, 0x78};
    options.download_code = kCode;
    options.allow_write = true;
    options.allow_enrol = true;
    engine = new (engine_storage) vcore::CfgEngine(exec, ops, line, state, options);
    engine->attach();
    decode();
  }
  ~MockRig() {
    ops.shutdown();
    engine->~CfgEngine();
  }

  class Wire final : public vcore::SerialPort {
   public:
    vcore::Status set_baud(uint32_t) override { return vcore::Status::kOk; }
    bool tx_idle() override { return true; }
    vcore::Status transmit(vcore::ByteView bytes) override {
      char line[600];
      int n = std::snprintf(line, sizeof(line), "w %llu ", static_cast<unsigned long long>(rig->now * 1000));
      for (size_t i = 0; i < bytes.size && n < 590; i++)
        n += std::snprintf(line + n, sizeof(line) - static_cast<size_t>(n), "%02x", bytes[i]);
      std::snprintf(line + n, sizeof(line) - static_cast<size_t>(n), "\n");
      g_bridge.send(line);
      written++;
      if (bytes.size > 1 && bytes[1] == 0x09)
        logins++;
      return vcore::Status::kOk;
    }
    MockRig *rig = nullptr;
    uint32_t written = 0;
    uint32_t logins = 0;
  } wire;

  // The stand-in master: the panel's own status byte, as a decode of its next status would give it.
  void decode() {
    g_bridge.send("s\n");
    char reply[128];
    if (!g_bridge.read(reply, sizeof(reply)))
      return;
    unsigned status = 0, flags = 0;
    if (std::sscanf(reply, "s %u %u", &status, &flags) != 2)
      return;
    if (lie)
      status = 0x00;  // the negative control: a master that does not see the panel arm
    (void) state.update_partition(static_cast<uint8_t>(status), static_cast<uint8_t>(flags), now);
    state.stamp_state(now);
  }

  void pass() {
    char cmd[64];
    std::snprintf(cmd, sizeof(cmd), "r %llu\n", static_cast<unsigned long long>(now * 1000));
    g_bridge.send(cmd);
    char line[700];
    while (g_bridge.read(line, sizeof(line)) && line[0] != '.') {
      unsigned long long at = 0;
      char hex[600];
      if (std::sscanf(line, "f %llu %599s", &at, hex) != 2)
        continue;
      uint8_t bytes[300];
      const size_t n = hex_to(hex, bytes, sizeof(bytes));
      line_rx += n;
      this->line.on_bytes(vcore::ByteView(bytes, n), now);
    }
    this->line.tick(now);
    if (master.asked || now >= next_decode) {
      master.asked = false;
      next_decode = now + 500;
      decode();
    }
    timers.advance(now);
    exec.grant(vcore::kMaxStepsPerEntry);
    (void) timers.run_due(vcore::kMaxTimersPerEntry);
    exec.drain();
  }
  void run_for(ms_t ms) {
    const ms_t until = now + ms;
    while (now < until) {
      now += 5;
      pass();
    }
  }
  vcore::CfgCode run(const vcore::CfgRequest &request) {
    done = false;
    const vcore::Started s = engine->start(request, vcore::Completion{&MockRig::finished, this});
    if (!s.ok())
      return engine->outcome().code;
    const ms_t until = now + 400000;
    while (!done && now < until) {
      now += 5;
      pass();
    }
    VT_CHECK(done);
    return engine->outcome().code;
  }
  static void finished(void *self, vcore::Ticket, vcore::Status) { static_cast<MockRig *>(self)->done = true; }

  ms_t now = 1000;
  ms_t next_decode = 0;
  bool lie = false;
  bool done = false;
  size_t line_rx = 0;
  vcore::Timers timers;
  vcore::Executor exec{timers};
  vcore::OpTable ops{exec};
  vt::MemStore store;
  vcore::PanelState state;
  vcore::LineScheduler line{wire, store, state};
  StandIn master;
  vcore::CfgOptions options;
  vcore::CfgEngine *engine = nullptr;
  alignas(vcore::CfgEngine) uint8_t engine_storage[sizeof(vcore::CfgEngine)];
};

// The panel's verdict: the number of violations, each one printed. `other` counts those
// whose rule is not `except`.
int violations(const char *when, const char *except = nullptr, int *other = nullptr) {
  g_bridge.send("v\n");
  char line[600];
  int count = -1;
  if (g_bridge.read(line, sizeof(line)))
    (void) std::sscanf(line, "v %d", &count);
  while (g_bridge.read(line, sizeof(line)) && line[0] != '.') {
    if (except != nullptr && other != nullptr && std::strncmp(line + 2, except, std::strlen(except)) != 0)
      (*other)++;
    if (except == nullptr)
      std::printf("  mock panel, %s: %s", when, line + 2);
  }
  return count;
}

void control(const char *line) {
  g_bridge.send(line);
  char ok[64];
  VT_CHECK(g_bridge.read(ok, sizeof(ok)) && std::strncmp(ok, "ok", 2) == 0);
}

void counts(unsigned *logins, unsigned *writes, unsigned *devices) {
  g_bridge.send("k\n");
  char line[128];
  *logins = *writes = *devices = 0;
  if (g_bridge.read(line, sizeof(line)))
    (void) std::sscanf(line, "k %u %u %u", logins, writes, devices);
}

vcore::CfgRequest request(vcore::CfgOp op, const char *key, const char *value = "", int number = 0, const char *id = "",
                          const char *kind = "") {
  vcore::CfgRequest r{};
  r.op = op;
  std::snprintf(r.key, sizeof(r.key), "%s", key);
  std::snprintf(r.value, sizeof(r.value), "%s", value);
  r.number = number;
  std::snprintf(r.enrol_id, sizeof(r.enrol_id), "%s", id);
  std::snprintf(r.kind, sizeof(r.kind), "%s", kind);
  return r;
}

bool start_bridge(bool keep_start_rule = false) {
  if (g_up)
    g_bridge.close_all();
  const char *maps = std::getenv("VISONIC_MAP_DIR");
  g_up = g_bridge.open(maps != nullptr ? maps : "", keep_start_rule);
  VT_CHECK(g_up);
  return g_up;
}

}  // namespace

// Every operation of the engine against the strict mock: zero violations.
VT_TEST(phase5_mock_every_operation_zero_violations) {
  if (!start_bridge())
    return;
  alignas(MockRig) static uint8_t storage[sizeof(MockRig)];
  MockRig &rig = *new (storage) MockRig();
  rig.run_for(2000);
  // Zone 40 empty: with the settings map laid in, the defaults fill every device record.
  // The mock's records start at 47218, ten bytes a zone (tools/mock_panel/model.py).
  g_bridge.send("m 47608 00000000000000000000\n");
  char ok[16];
  VT_CHECK(g_bridge.read(ok, sizeof(ok)));
  using vcore::CfgCode;
  using vcore::CfgOp;
  struct Step {
    const char *what;
    vcore::CfgRequest r;
  };
  const Step steps[] = {
      {"get by index", request(CfgOp::kGet, "EE_BELL_TIME")},
      {"get by session", request(CfgOp::kGet, "EE_MIC_AGC_ENABLE")},
      {"set by index", request(CfgOp::kSet, "EE_ENTRY_DELAY1", "45")},
      {"set by table", request(CfgOp::kSet, "EE_ZONE_CHIME+0", "1")},
      {"set by session", request(CfgOp::kSet, "EE_FLAGS8_BYPASS_MODE", "1")},
      {"refresh core", request(CfgOp::kRefresh, "core")},
      {"refresh zone", request(CfgOp::kRefresh, "zone:2")},
      {"enrol", request(CfgOp::kEnrol, "", "", 40, "104-6329")},
      {"remove", request(CfgOp::kRemove, "", "", 40, "", "zone")},
  };
  for (const Step &s : steps) {
    vt::g_where = s.what;
    if (std::strcmp(s.what, "get by session") == 0)
      control("c ignore_login_next 1\n");  // the first login is not answered: a retry
    if (std::strcmp(s.what, "set by index") == 0)
      control("c busy_next 2\n");  // busy answers: retries
    const CfgCode code = rig.run(s.r);
    unsigned l = 0, w = 0, d = 0;
    counts(&l, &w, &d);
    std::printf("  mock panel: %-15s %-12s logins %u, settings writes %u, device commands %u\n", s.what,
                vcore::cfg_code_text(code), l, w, d);
    VT_CHECK(code == CfgCode::kOk);
    VT_CHECK(violations(s.what) == 0);
  }
  vt::g_where = "";
  // Cancels in the middle of a session: the login is out, the command may be too.
  for (int cut = 0; cut < 6; cut++) {
    const uint32_t logins = rig.wire.logins;
    rig.done = false;
    VT_CHECK(rig.engine->start(request(CfgOp::kGet, "EE_MIC_AGC_ENABLE"), vcore::Completion{&MockRig::finished, &rig}).ok());
    while (rig.wire.logins == logins && !rig.done) {
      rig.now += 5;
      rig.pass();
    }
    rig.run_for(static_cast<ms_t>(cut) * 60);
    rig.engine->cancel(rig.engine->ticket());
    rig.run_for(12000);
    VT_CHECK(!rig.line.session_held() && !rig.engine->running());
    VT_CHECK(violations("a cancel in a session") == 0);
  }
  rig.run_for(15000);
  VT_CHECK(!rig.line.session_held());
  VT_CHECK(violations("at the end") == 0);
  unsigned logins = 0, writes = 0, devices = 0;
  counts(&logins, &writes, &devices);
  std::printf("phase5 mock: %u logins, %u settings writes, %u device commands, %u frames written, 0 violations\n", logins,
              writes, devices, rig.wire.written);
  VT_CHECK(logins == rig.wire.logins && writes >= 3 && devices >= 2);
  rig.~MockRig();
}

// Config write refused while armed: not one login, not one settings or device write leaves.
VT_TEST(phase5_mock_write_refused_while_armed) {
  if (!start_bridge())
    return;
  alignas(MockRig) static uint8_t storage[sizeof(MockRig)];
  MockRig &rig = *new (storage) MockRig();
  rig.run_for(1000);
  using vcore::CfgCode;
  using vcore::CfgOp;
  VT_CHECK(rig.run(request(CfgOp::kGet, "EE_BELL_TIME")) == CfgCode::kOk);  // identified while disarmed
  g_bridge.send("a away\n");
  char ok[16];
  VT_CHECK(g_bridge.read(ok, sizeof(ok)));
  rig.run_for(4000);  // past the exit delay of 2 s: armed
  VT_CHECK(rig.state.status() == vcore::PartitionStatus::kArmedAway);
  const uint32_t before = rig.wire.written;
  unsigned logins0 = 0, writes0 = 0, devices0 = 0;
  counts(&logins0, &writes0, &devices0);
  VT_CHECK(rig.run(request(CfgOp::kSet, "EE_ENTRY_DELAY1", "45")) == CfgCode::kNotDisarmed);
  VT_CHECK(rig.run(request(CfgOp::kSet, "EE_FLAGS8_BYPASS_MODE", "2")) == CfgCode::kNotDisarmed);
  VT_CHECK(rig.run(request(CfgOp::kEnrol, "", "", 13, "104-6329")) == CfgCode::kNotDisarmed);
  VT_CHECK(rig.run(request(CfgOp::kRefresh, "core")) == CfgCode::kNotDisarmed);
  unsigned logins = 0, writes = 0, devices = 0;
  counts(&logins, &writes, &devices);
  VT_CHECK(logins == logins0 && writes == writes0 && devices == devices0);
  VT_CHECK(violations("armed") == 0);
  std::printf("phase5 mock: armed: 4 changes refused, %u frames written meanwhile (acknowledgements only)\n",
              rig.wire.written - before);
  rig.~MockRig();
}

// The negative control: with S3 planted off (a master that says disarmed while the panel
// is armed) the engine's frames reach the armed panel, and the mock records it.
VT_TEST(phase5_mock_planted_gate_is_caught) {
  if (!start_bridge())
    return;
  alignas(MockRig) static uint8_t storage[sizeof(MockRig)];
  MockRig &rig = *new (storage) MockRig();
  rig.run_for(1000);
  using vcore::CfgOp;
  (void) rig.run(request(CfgOp::kGet, "EE_BELL_TIME"));
  g_bridge.send("a away\n");
  char ok[16];
  VT_CHECK(g_bridge.read(ok, sizeof(ok)));
  rig.run_for(4000);
  rig.lie = true;
  rig.decode();
  (void) rig.run(request(CfgOp::kSet, "EE_ENTRY_DELAY1", "45"));
  (void) rig.run(request(CfgOp::kSet, "EE_FLAGS8_BYPASS_MODE", "2"));
  const int found = violations("planted");
  std::printf("phase5 mock: planted gate: the mock recorded %d violations\n", found);
  VT_CHECK(found >= 2);
  rig.~MockRig();
  g_bridge.close_all();
  g_up = false;
}

// Phase 5 switched start_login_max off after the master's enrol (the Phase 5 report, deviation
// 8), because the mock kept counting after it. The integration fixed the mock: the rule counts
// only the logins of a start, so the same run with the rule on breaks nothing.
VT_TEST(phase5_mock_start_rule_is_the_only_one_exempted) {
  if (!start_bridge(true))
    return;
  alignas(MockRig) static uint8_t storage[sizeof(MockRig)];
  MockRig &rig = *new (storage) MockRig();
  rig.run_for(1000);
  using vcore::CfgOp;
  const vcore::CfgRequest steps[] = {request(CfgOp::kGet, "EE_MIC_AGC_ENABLE"), request(CfgOp::kSet, "EE_FLAGS8_BYPASS_MODE", "1"),
                                     request(CfgOp::kRefresh, "zone:2")};
  for (const vcore::CfgRequest &r : steps)
    (void) rig.run(r);
  rig.run_for(15000);
  int other = 0;
  const int all = violations("start rule kept", "start_login_max", &other);
  std::printf("phase5 mock: with start_login_max on after the enrol: %d violations, %d of another rule, %u logins\n", all,
              other, rig.wire.logins);
  VT_CHECK(all == 0 && other == 0);
  VT_CHECK(rig.wire.logins > 4);  // more logins than one start may have, none judged as a start's
  rig.~MockRig();
  g_bridge.close_all();
  g_up = false;
}

int main() {
  signal(SIGPIPE, SIG_IGN);
  const int failures = vt::run_all();
  if (g_up)
    g_bridge.close_all();
  return failures == 0 ? 0 : 1;
}
