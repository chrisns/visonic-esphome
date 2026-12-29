#include "vc_bearer.h"

namespace vcore {

namespace {
ms_t doubled(ms_t value, ms_t cap) { return value * 2 < cap ? value * 2 : cap; }
}  // namespace

void BearerPolicy::start(const BearerConfig &config, ms_t now) {
  *this = BearerPolicy();
  cfg_ = config;
  since_ = outage_from_ = primary_down_at_ = backup_down_at_ = now;
  stay_ = cfg_.stay_ms;
  patience_ = cfg_.fail_after_ms;
}

bool BearerPolicy::failing(const BearerInputs &in, ms_t now) const {
  return in.failures - failures_base_ >= cfg_.min_failures && now - outage_from_ >= patience_;
}

void BearerPolicy::move(Bearer to, const BearerInputs &in, ms_t now) {
  if (to == Bearer::kBackup) {
    stats_.to_backup++;
    // The last return did not hold: stay longer this time.
    stay_ = returned_ && now - since_ < cfg_.flap_window_ms ? doubled(stay_, cfg_.stay_max_ms) : cfg_.stay_ms;
    returned_ = false;
  } else {
    stats_.to_primary++;
    returned_ = true;
  }
  active_ = to;
  since_ = outage_from_ = now;
  failures_base_ = in.failures;
  probes_ok_ = 0;
  probing_ = false;
  probe_at_ = now;
}

bool BearerPolicy::step(const BearerInputs &in, ms_t now) {
  if (in.primary_up != primary_up_) {
    primary_up_ = in.primary_up;
    primary_down_at_ = now;
    probes_ok_ = 0;
  }
  if (in.backup_up != backup_up_) {
    backup_up_ = in.backup_up;
    backup_down_at_ = now;
  }
  // An answer that came in before the move belongs to the other bearer.
  if (in.have_good && in.good_at > outage_from_) {
    outage_from_ = in.good_at < now ? in.good_at : now;
    failures_base_ = in.failures;
    patience_ = cfg_.fail_after_ms;
  }
  if (active_ == Bearer::kPrimary) {
    const bool gone = !primary_up_ && now - primary_down_at_ >= cfg_.link_grace_ms;
    if (!backup_up_ || !(gone || failing(in, now)))
      return false;
    move(Bearer::kBackup, in, now);
    return true;
  }
  if (!primary_up_)
    return false;
  const bool gone = !backup_up_ && now - backup_down_at_ >= cfg_.link_grace_ms;
  const bool failed = failing(in, now);
  const bool proven = probes_ok_ >= cfg_.probes_needed && now - since_ >= stay_;
  if (!gone && !failed && !proven)
    return false;
  if (failed)
    patience_ = doubled(patience_, cfg_.patience_max_ms);  // neither works: slower turns
  move(Bearer::kPrimary, in, now);
  if (!proven)
    returned_ = false;  // not a judgement that the primary is well
  return true;
}

bool BearerPolicy::probe_due(ms_t now) const {
  return active_ == Bearer::kBackup && primary_up_ && !probing_ && now - probe_at_ >= cfg_.probe_every_ms;
}

void BearerPolicy::probe_started(ms_t now) {
  probing_ = true;
  probe_at_ = now;
  stats_.probes++;
}

void BearerPolicy::probe_ended(bool reached) {
  if (!probing_)
    return;  // of an earlier stay on the backup
  probing_ = false;
  if (!reached) {
    probes_ok_ = 0;
    return;
  }
  stats_.probes_ok++;
  if (probes_ok_ < cfg_.probes_needed)
    probes_ok_++;
}

}  // namespace vcore
