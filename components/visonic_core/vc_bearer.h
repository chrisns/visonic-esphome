#pragma once
// Which network carries the control centre's traffic: Wi-Fi (primary) or LTE (backup).
//
// BearerPolicy decides, and nothing else: no socket, no clock of its own. CloudSide feeds it
// once per tick and moves the cloud link when the answer changes.
//
//   primary to backup   the primary's link has been down for link_grace_ms, or it is up and
//                       nothing has reached the control centre for the current patience, with
//                       min_failures failed attempts in that time. Silence alone never moves it:
//                       a paused cloud role (a silent panel) makes no attempts.
//   backup to primary   probes_needed probes in a row got through on the primary, and the
//                       backup has been used for the current stay. At once when the backup
//                       itself is gone, or fails as the primary did (then neither works, and
//                       each gets its turn).
//   flapping            leaving the primary soon after a return doubles the stay, up to a cap.
//                       With both failing the patience doubles, up to a cap.

#include <cstdint>

#include "vc_time.h"

namespace vcore {

enum class Bearer : uint8_t { kPrimary, kBackup };

struct BearerConfig {
  ms_t link_grace_ms = 15000;
  ms_t fail_after_ms = 75000;     // well inside the cloud's offline timer of about 240 s
  ms_t patience_max_ms = 600000;
  uint32_t min_failures = 3;
  ms_t probe_every_ms = 30000;
  uint8_t probes_needed = 3;
  ms_t stay_ms = 300000;
  ms_t stay_max_ms = 3600000;
  ms_t flap_window_ms = 600000;   // a return that lasts less than this was too early
};

struct BearerInputs {
  bool primary_up = false;
  bool backup_up = false;
  bool have_good = false;  // the control centre answered, last at good_at
  ms_t good_at = 0;
  uint32_t failures = 0;   // failed attempts since start: only ever grows (it may wrap)
};

// What the adapter does for the policy. Loop thread, and none of it waits.
class BearerPort {
 public:
  virtual bool link_up(Bearer bearer) = 0;
  // New connections go out on this bearer from now on.
  virtual void select(Bearer bearer) = 0;
  // Try a connection to the control centre on the primary. False: it could not start.
  virtual bool probe_start() = 0;
  // True once per probe, when it has ended.
  virtual bool probe_take(bool *reached) = 0;

 protected:
  ~BearerPort() = default;
};

class BearerPolicy {
 public:
  struct Stats {
    uint32_t to_backup = 0;
    uint32_t to_primary = 0;
    uint32_t probes = 0;
    uint32_t probes_ok = 0;
  };

  void start(const BearerConfig &config, ms_t now);
  Bearer active() const { return active_; }
  // Once per tick. True when active() changed in this call.
  bool step(const BearerInputs &in, ms_t now);
  // A probe is due. The caller starts one and says so, then how it ended.
  bool probe_due(ms_t now) const;
  void probe_started(ms_t now);
  void probe_ended(bool reached);

  ms_t stay_ms() const { return stay_; }
  ms_t patience_ms() const { return patience_; }
  const Stats &stats() const { return stats_; }

 private:
  bool failing(const BearerInputs &in, ms_t now) const;
  void move(Bearer to, const BearerInputs &in, ms_t now);

  BearerConfig cfg_;
  Bearer active_ = Bearer::kPrimary;
  ms_t since_ = 0;        // when active_ was chosen
  ms_t outage_from_ = 0;  // the last good exchange on active_, or since_
  uint32_t failures_base_ = 0;
  bool primary_up_ = true, backup_up_ = true;
  ms_t primary_down_at_ = 0, backup_down_at_ = 0;
  bool returned_ = false;  // active_ is the primary because of a return, at since_
  ms_t stay_ = 0;
  ms_t patience_ = 0;
  bool probing_ = false;
  ms_t probe_at_ = 0;
  uint8_t probes_ok_ = 0;
  Stats stats_;
};

}  // namespace vcore
