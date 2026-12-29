// Wi-Fi to LTE and back (vc_bearer.h), and what the cloud link does at the move.
#include "vc_bearer.h"
#include "vt.h"
#include "vt_cloud_rig.h"

namespace {

using vcore::Bearer;
using vcore::BearerConfig;
using vcore::BearerInputs;
using vcore::BearerPolicy;
using vcore::ms_t;

// The two networks and the cloud behind them, as a script. Every 15 s the active one is tried:
// an answer when it reaches the cloud, a failure when it does not.
struct World {
  BearerPolicy policy;
  BearerConfig cfg;
  ms_t now = 1000;
  bool wifi = true, lte = true;               // the links
  bool wifi_cloud = true, lte_cloud = true;   // the cloud behind each
  bool attempts = true;                       // false: the cloud role is paused
  BearerInputs in;
  ms_t moved_at = 0;
  uint32_t moves = 0;

  World() { policy.start(cfg, now); }
  Bearer active() const { return policy.active(); }
  void run(ms_t ms) {
    for (const ms_t end = now + ms; now < end; now += 1000) {
      in.primary_up = wifi;
      in.backup_up = lte;
      if (attempts && now % 15000 == 0) {
        const bool ok = active() == Bearer::kPrimary ? wifi && wifi_cloud : lte && lte_cloud;
        if (ok) {
          in.have_good = true;
          in.good_at = now;
        } else {
          in.failures++;
        }
      }
      if (policy.probe_due(now)) {
        policy.probe_started(now);
        policy.probe_ended(wifi && wifi_cloud);
      }
      if (policy.step(in, now)) {
        moves++;
        moved_at = now;
      }
    }
  }
};

}  // namespace

VT_TEST(bearer_a_healthy_wifi_is_never_left) {
  World w;
  w.run(24 * 3600 * 1000);
  VT_CHECK(w.moves == 0 && w.active() == Bearer::kPrimary);
  VT_CHECK(w.policy.stats().probes == 0);
}

// The link itself goes: LTE after the grace, not on a blip shorter than it.
VT_TEST(bearer_wifi_down_moves_after_the_grace) {
  World w;
  w.run(60000);
  w.wifi = false;
  w.run(14000);
  w.wifi = true;
  w.run(60000);
  VT_CHECK(w.moves == 0);
  w.wifi = false;
  const ms_t from = w.now;
  w.run(30000);
  VT_CHECK(w.moves == 1 && w.active() == Bearer::kBackup);
  VT_CHECK(w.moved_at - from >= w.cfg.link_grace_ms && w.moved_at - from <= w.cfg.link_grace_ms + 1000);
}

// Wi-Fi stays up and the internet behind it is gone. The move has to be well inside the
// cloud's offline timer of about 240 s, counted from the last good exchange.
VT_TEST(bearer_wifi_up_with_no_way_out_moves_in_time) {
  World w;
  w.run(60000);
  w.wifi_cloud = false;
  const ms_t good = w.in.good_at;
  w.run(120000);
  VT_CHECK(w.moves == 1 && w.active() == Bearer::kBackup);
  VT_CHECK(w.moved_at - good >= w.cfg.fail_after_ms && w.moved_at - good < 120000);
}

// A silent panel pauses the cloud role: no attempts, no failures, no move, however long.
VT_TEST(bearer_silence_without_failures_is_not_an_outage) {
  World w;
  w.run(60000);
  w.attempts = false;
  w.run(6 * 3600 * 1000);
  VT_CHECK(w.moves == 0);
}

VT_TEST(bearer_no_lte_no_move) {
  World w;
  w.lte = false;
  w.wifi_cloud = false;
  w.run(3600 * 1000);
  VT_CHECK(w.moves == 0);
  // LTE comes: used at once, the outage is old.
  w.lte = true;
  w.run(2000);
  VT_CHECK(w.active() == Bearer::kBackup);
}

// Back only after the stay and three good probes in a row.
VT_TEST(bearer_returns_when_wifi_is_proven) {
  World w;
  w.run(60000);
  w.wifi_cloud = false;
  w.run(120000);
  VT_CHECK(w.active() == Bearer::kBackup);
  const ms_t left = w.moved_at;
  w.wifi_cloud = true;
  w.run(w.cfg.stay_ms + 10000);
  VT_CHECK(w.moves == 2 && w.active() == Bearer::kPrimary);
  VT_CHECK(w.moved_at - left >= w.cfg.stay_ms);
  VT_CHECK(w.policy.stats().probes_ok >= 3);
}

VT_TEST(bearer_an_unproven_wifi_is_not_returned_to) {
  World w;
  w.run(60000);
  w.wifi_cloud = false;
  w.run(4 * 3600 * 1000);
  VT_CHECK(w.moves == 1 && w.active() == Bearer::kBackup);
  VT_CHECK(w.policy.stats().probes > 100 && w.policy.stats().probes_ok == 0);
}

// Wi-Fi that passes a probe and then fails: each early return makes the next stay longer.
VT_TEST(bearer_flapping_wifi_makes_the_stays_longer) {
  BearerPolicy p;
  const BearerConfig cfg;
  ms_t now = 1000;
  p.start(cfg, now);
  BearerInputs in;
  in.primary_up = in.backup_up = true;
  uint32_t moves = 0;
  for (const ms_t end = now + 24 * 3600 * 1000; now < end; now += 1000) {
    if (now % 15000 == 0) {
      if (p.active() == Bearer::kBackup) {
        in.have_good = true;
        in.good_at = now;
      } else {
        in.failures++;
      }
    }
    if (p.probe_due(now)) {
      p.probe_started(now);
      p.probe_ended(true);  // the probe lies: only the dials show it
    }
    if (p.step(in, now))
      moves++;
  }
  VT_CHECK(p.stay_ms() == cfg.stay_max_ms);
  VT_CHECK(moves < 60);  // at the first stay it would be over 400
}

// Neither network reaches the cloud: each gets its turn, more slowly each time, and the one
// that comes back is found.
VT_TEST(bearer_both_dead_take_turns_then_recover) {
  World w;
  w.run(60000);
  w.wifi_cloud = w.lte_cloud = false;
  w.run(6 * 3600 * 1000);
  VT_CHECK(w.moves > 4 && w.moves < 60);
  VT_CHECK(w.policy.patience_ms() == w.cfg.patience_max_ms);
  w.lte_cloud = true;
  w.run(2 * w.cfg.patience_max_ms + 60000);
  VT_CHECK(w.active() == Bearer::kBackup);
  VT_CHECK(w.policy.patience_ms() == w.cfg.fail_after_ms);
}

VT_TEST(bearer_lte_lost_in_use_goes_back_to_wifi) {
  World w;
  w.wifi = false;
  w.run(60000);
  VT_CHECK(w.active() == Bearer::kBackup);
  w.wifi = true;
  w.lte = false;
  w.run(w.cfg.link_grace_ms + 3000);
  VT_CHECK(w.active() == Bearer::kPrimary);
  // Both links gone: nothing to move to, and no move.
  const uint32_t moves = w.moves;
  w.wifi = false;
  w.run(600000);
  VT_CHECK(w.moves == moves);
}

// A probe that ends after the move back says nothing about the next stay, and the failure
// counter may wrap.
VT_TEST(bearer_late_probe_and_wrapped_counter) {
  World w;
  w.in.failures = 0xFFFFFFFEu;
  w.run(30000);
  w.wifi_cloud = false;
  w.run(120000);
  VT_CHECK(w.active() == Bearer::kBackup);
  BearerPolicy p;
  p.start(BearerConfig(), 0);
  p.probe_ended(true);
  VT_CHECK(p.stats().probes_ok == 0);
}

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

namespace {
vcore::CloudFlags no_flags() { return vcore::CloudFlags(); }
}  // namespace

// The session ends and the next dial goes at once, however long the backoff had grown.
VT_TEST(bearer_move_redials_at_once_from_a_session) {
  vt::CloudRig &r = vt::cloud_rig(no_flags());
  VT_CHECK(r.connect());
  const uint32_t dials = r.link.stats().dials;
  r.link.moved(r.now());
  VT_CHECK(!r.link.up() && r.link.last_close() == vcore::CloudClose::kMoved);
  r.run_for(50);
  VT_CHECK(r.link.stats().dials == dials + 1 && r.link.up());
}

VT_TEST(bearer_move_forgets_the_backoff) {
  vt::CloudRig &r = vt::cloud_rig(no_flags());
  r.peer.refuse = true;
  r.link.start(r.cfg, &r.role, r.now());
  // Until a dial has just failed with the longest wait ahead of it.
  for (int i = 0; i < 1200 && r.link.not_before() < r.now() + 290000; i++)
    r.run_for(1000, 100);
  VT_CHECK(r.link.backoff_ms() == vcore::kCloudBackoffMaxMs);
  VT_CHECK(r.link.not_before() >= r.now() + 290000);
  r.peer.refuse = false;
  r.link.moved(r.now());
  r.run_for(50);
  VT_CHECK(r.link.up());
  VT_CHECK(r.link.backoff_ms() == vcore::kCloudBackoffInitialMs);
}

VT_TEST(bearer_move_does_not_wake_a_paused_link) {
  vt::CloudRig &r = vt::cloud_rig(no_flags());
  VT_CHECK(r.connect());
  r.role.set_paused(true, r.now());
  const uint32_t dials = r.link.stats().dials;
  r.link.moved(r.now());
  r.run_for(60000, 100);
  VT_CHECK(r.link.stats().dials == dials && r.link.state() == vcore::CloudLinkState::kPaused);
}

#endif
