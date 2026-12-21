// The observer joins a master that is already running (an ESP reboot under a live master, or
// the first boot of increment 1 while Home Assistant's integration holds PowerLink). It never
// hears the probe, the download or the enrol, so the mode must come from the traffic of a
// running master: its keep-alive (AB 03) and its enrol (AB 0A). vc_tap.h says how.
//
// Each test walks a committed trace twice at once: a reference observer hears all of it, the
// joined one only what comes after the join. The reference is the one the 3a parity gate
// passes, so what it shows is pyvisonic's mode.
#include <cstdio>
#include <cstring>
#include <new>

#include "vc_decode.h"
#include "vc_panel_state.h"
#include "vc_tap.h"
#include "vt.h"

#if !defined(VT_BAREMETAL)

#include "vt_observer.h"
#include "vt_trace.h"

namespace {

using vt::us_t;

vcore::ms_t to_ms(us_t us) { return static_cast<vcore::ms_t>(us / 1000); }

// The joined observer's own SerialPort: it records the rate and has nothing to write with.
class JoinSerial final : public vcore::SerialPort {
 public:
  vcore::Status set_baud(uint32_t) override { return vcore::Status::kOk; }
#if !VCORE_OBSERVER
  vcore::Status transmit(vcore::ByteView) override {
    writes++;
    return vcore::Status::kOk;
  }
#endif
  int writes = 0;
};

struct Joined final : vt::TraceSubject {
  explicit Joined(vt::ObserverSubject &r) : ref(r) {}
  vt::ObserverSubject &ref;
  vcore::PanelState ps;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{ps, arena};
  JoinSerial serial;
  vcore::TapObserver tap{ps, decoder, serial};
  us_t from = 0;
  bool probe_first = false;  // the master's first frame heard is its probe: a restart with no download
  bool started = false;
  bool stopped = false;
  // From the first panel keep-alive heard after the join: every tick the two modes differ.
  us_t settle_at = 0;
  int ticks_compared = 0;
  int ticks_differ = 0;
  int ha_differ = 0;
  int ha_compared = 0;
  bool ever[8] = {};
  const char *first_wrong = nullptr;

  void hear(us_t now, vcore::Dir dir, vcore::ByteView bytes) {
    if (now < from)
      return;
    if (!started) {
      tap.start(to_ms(now), 38400);
      started = true;
      if (probe_first) {
        static const uint8_t kProbe[] = {0x0D, 0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
        tap.on_bytes(vcore::Dir::kToPanel, vcore::ByteView(kProbe, sizeof(kProbe)), to_ms(now));
      }
    }
    if (dir == vcore::Dir::kFromPanel && settle_at == 0 && bytes.size > 2 && bytes[1] == 0xAB && bytes[2] == 0x03)
      settle_at = now;
    tap.on_bytes(dir, bytes, to_ms(now));
    note();
  }
  void note() { ever[static_cast<int>(ps.mode())] = true; }
  void start(us_t now, uint32_t b, bool d) override { ref.start(now, b, d); }
  void stop(us_t now) override {
    ref.stop(now);
    stopped = true;
  }
  void on_frame(us_t now, vcore::ByteView bytes) override {
    ref.on_frame(now, bytes);
    hear(now, vcore::Dir::kFromPanel, bytes);
  }
  void on_master_frame(us_t now, vcore::ByteView bytes) override {
    ref.on_master_frame(now, bytes);
    hear(now, vcore::Dir::kToPanel, bytes);
  }
  void tick(us_t now) override {
    ref.tick(now);
    if (!started || stopped)
      return;
    tap.tick(to_ms(now));
    note();
    if (settle_at != 0 && now > settle_at) {
      ticks_compared++;
      // The arm state is unknown until the panel's first status frame after the join (the
      // tapped master asked for one before the join). From then on it must agree.
      if (ps.state_known()) {
        ha_compared++;
        ha_differ += ps.ha_state() != ref.panel().ha_state() ? 1 : 0;
      }
      if (ps.mode() != ref.panel().mode()) {
        ticks_differ++;
        if (first_wrong == nullptr)
          first_wrong = vcore::master_mode_name(ps.mode());
      }
    }
  }
  bool next_wake(us_t *out) override { return ref.next_wake(out); }
  bool state(const char *k, int z, const char *key, char *out, size_t cap) override { return ref.state(k, z, key, out, cap); }
  bool next_event(char *out, size_t cap) override { return ref.next_event(out, cap); }
};

vt::TraceWalker g_walker_join;
vt::TraceSerial g_serial_join;
alignas(vt::ObserverSubject) unsigned char g_ref_join_mem[sizeof(vt::ObserverSubject)];
alignas(Joined) unsigned char g_joined_mem[sizeof(Joined)];

Joined *walk_joined(const char *path, us_t from, bool probe_first = false) {
  static vt::ObserverSubject *ref = nullptr;
  static Joined *joined = nullptr;
  if (joined != nullptr)
    joined->~Joined();
  if (ref != nullptr)
    ref->~ObserverSubject();
  g_serial_join.reset();
  ref = new (g_ref_join_mem) vt::ObserverSubject(g_serial_join);
  joined = new (g_joined_mem) Joined(*ref);
  joined->from = from;
  joined->probe_first = probe_first;
  vt::TraceReport report;
  vt::TraceOptions options;
  options.observer = true;
  VT_CHECK(g_walker_join.walk(path, *joined, g_serial_join, options, &report));
  return joined;
}

}  // namespace

// MO-02: PowerLink at 38400, joined two minutes in. Before the fix the joined observer sat in
// PAUSED (or STARTING, once a status frame came) for the rest of the trace.
VT_TEST(tap_join_a_running_powerlink_master_reaches_powerlink) {
  Joined *j = walk_joined("tests/scenarios/mo_02_steady_state_10min.jsonl", 120LL * 1000 * 1000);
  VT_CHECK(j->started);
  VT_CHECK(j->settle_at != 0);
  std::printf("     tap join MO-02 at 120 s: mode %s at the end, %d of %d ticks after the first panel keep-alive differ from the "
              "reference (first wrong: %s)\n",
              vcore::master_mode_name(j->ps.mode()), j->ticks_differ, j->ticks_compared, j->first_wrong ? j->first_wrong : "none");
  VT_CHECK(j->ticks_compared > 100);
  VT_CHECK(j->ticks_differ == 0);
  VT_CHECK(j->ha_differ == 0);
  VT_CHECK(j->ha_compared > 0);
  VT_CHECK(j->ps.mode() == vcore::MasterMode::kPowerlink);
  // It decodes the panel's frames as a running master does: the partition state is known.
  VT_CHECK(j->ps.status() == j->ref.panel().status());
#if !VCORE_OBSERVER
  VT_CHECK(j->serial.writes == 0);
#endif
}

// Joined in the middle of MO-04's arm cycle (PowerLink, an arm and a disarm after the join).
VT_TEST(tap_join_during_an_arm_cycle_follows_powerlink_and_the_arm_state) {
  Joined *j = walk_joined("tests/scenarios/mo_04_arm_away_exit_delay_disarm.jsonl", 40LL * 1000 * 1000);
  VT_CHECK(j->started);
  std::printf("     tap join MO-04 at 40 s: mode %s, %d of %d ticks differ; arm state compared on %d ticks, %d differ\n",
              vcore::master_mode_name(j->ps.mode()), j->ticks_differ, j->ticks_compared, j->ha_compared, j->ha_differ);
  VT_CHECK(j->settle_at != 0);
  VT_CHECK(j->ticks_differ == 0);
  // The arm state Home Assistant would see follows the reference through the arm and disarm.
  VT_CHECK(j->ha_differ == 0);
  VT_CHECK(j->ever[static_cast<int>(vcore::MasterMode::kPowerlink)]);
}

// The master restarts with its probe and then goes straight to its enrol and keep-alive with
// no download (it kept the panel's memory). The tap hears the probe, so it did not join a
// running master, and its shadow is left at STARTING with no rule but this one.
VT_TEST(tap_a_master_that_restarts_without_a_download_reaches_powerlink) {
  Joined *j = walk_joined("tests/scenarios/mo_02_steady_state_10min.jsonl", 120LL * 1000 * 1000, true);
  VT_CHECK(j->started);
  std::printf("     tap MO-02 from 120 s after a probe: mode %s, %d of %d ticks differ\n", vcore::master_mode_name(j->ps.mode()),
              j->ticks_differ, j->ticks_compared);
  VT_CHECK(j->ticks_compared > 100);
  VT_CHECK(j->ticks_differ == 0);
  VT_CHECK(j->ps.mode() == vcore::MasterMode::kPowerlink);
}

// A master in Standard mode (no download code: MO-44) writes no keep-alive and no enrol.
// The joined observer must not invent PowerLink or Standard Plus for it.
VT_TEST(tap_join_a_standard_mode_master_never_claims_powerlink) {
  Joined *j = walk_joined("tests/scenarios/mo_44_standard_mode_arm_and_disarm.jsonl", 60LL * 1000 * 1000);
  VT_CHECK(j->started);
  VT_CHECK(!j->ever[static_cast<int>(vcore::MasterMode::kPowerlink)]);
  VT_CHECK(!j->ever[static_cast<int>(vcore::MasterMode::kStandardPlus)]);
  std::printf("     tap join MO-44 at 60 s (Standard mode master): mode %s\n", vcore::master_mode_name(j->ps.mode()));
}

// MO-33: the panel never sends its keep-alive after the enrol. The master's own enrol and
// keep-alive put a joined observer in Standard Plus, never in PowerLink.
VT_TEST(tap_join_a_master_whose_panel_sends_no_keepalive_stays_standard_plus) {
  Joined *j = walk_joined("tests/scenarios/mo_33_enrol_no_keepalive.jsonl", 40LL * 1000 * 1000);
  VT_CHECK(j->started);
  VT_CHECK(!j->ever[static_cast<int>(vcore::MasterMode::kPowerlink)]);
  std::printf("     tap join MO-33 at 40 s (no panel keep-alive): mode %s (reference %s)\n", vcore::master_mode_name(j->ps.mode()),
              vcore::master_mode_name(j->ref.panel().mode()));
}

#endif  // !VT_BAREMETAL
