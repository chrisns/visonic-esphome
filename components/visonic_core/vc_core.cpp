#include "vc_core.h"

#include "vc_cloud_side.h"    // integration
#include "vc_cloud_uplink.h"  // Phase 4

namespace vcore {

// The bracket every entry point holds. It moves time forward, hands out the work budget
// for this call, and on the way out runs whatever became ready and records the work done.
class Core::Entry {
 public:
  Entry(Core &core, ms_t at) : core_(core), accepted_(!core.in_entry_) {
    if (!accepted_) {
      core_.stats_.reentered++;
      return;
    }
    core_.in_entry_ = true;
    core_.stats_.entries++;
    core_.timers_.advance(at);
    core_.exec_.grant(kMaxStepsPerEntry);
  }
  ~Entry() {
    if (!accepted_)
      return;
    core_.exec_.drain();
    if (core_.exec_.steps_used() > core_.stats_.max_steps)
      core_.stats_.max_steps = core_.exec_.steps_used();
    if (core_.exec_.has_ready())
      core_.stats_.over_budget++;
    core_.in_entry_ = false;
  }
  Entry(const Entry &) = delete;
  Entry &operator=(const Entry &) = delete;

  bool accepted() const { return accepted_; }

 private:
  Core &core_;
  bool accepted_;
};

Core::Core(const Ports &ports)
    : ports_(ports),
      exec_(timers_),
      https_(timers_, ports.https),
      self_test_(exec_, ops_, ports.serial, https_, ports.store, ports.tcp),
      link_(ports.serial, ports.store, ports.clock),
      cfg_(exec_, ops_, link_.line, link_.state, CfgOptions()),
      ops_(exec_) {
  cfg_.attach();  // integration: the scheduler's config owner (Phase 5)
}

// Nothing to do by hand: `ops_` is the last member that holds anything, so it goes first
// and ends every operation while the roles its guards refer to still exist (vc_core.h).
Core::~Core() = default;

void Core::on_bytes(Dir dir, ByteView bytes, ms_t at) {
  Entry entry(*this, at);
  if (!entry.accepted())
    return;
  self_test_.on_bytes(dir, bytes);
  if (dir == Dir::kFromPanel)
    link_.on_bytes(bytes, at);  // Phase 3b
}

void Core::on_tcp(TcpEvent event, ByteView bytes, ms_t at) {
  Entry entry(*this, at);
  if (!entry.accepted())
    return;
  stats_.tcp_events++;
  if (cloud_ != nullptr)
    cloud_->on_tcp(event, bytes, at);  // Phase 4: the cloud link
  else
    self_test_.on_tcp(event, bytes);
}

void Core::on_https_done(JobId id, const HttpsResult &result, ms_t at) {
  Entry entry(*this, at);
  if (!entry.accepted())
    return;
  https_.on_done(id, result);
}

void Core::tick(ms_t now) {
  Entry entry(*this, now);
  if (!entry.accepted())
    return;
  const unsigned ran = timers_.run_due(kMaxTimersPerEntry);
  if (ran > stats_.max_timers)
    stats_.max_timers = ran;
  if (timers_.any_due())
    stats_.over_budget++;
  self_test_.on_tick();
  link_.tick(now);  // Phase 3b
  if (side_ != nullptr)
    side_->feed(now);  // integration
  if (cloud_ != nullptr)
    cloud_->tick(now);  // Phase 4
}

// Phase 3b: the shutdown and OTA hook (boot-recovery.md section 7).
void Core::park(ms_t now) {
  Entry entry(*this, now);
  if (!entry.accepted())
    return;
  link_.park(now);
}

bool Core::next_wake(ms_t *out) const {
  if (exec_.has_ready() || timers_.any_due()) {
    *out = timers_.now();
    return true;
  }
  ms_t at = 0;
  bool any = timers_.next_deadline(&at);
  ms_t link_at = 0;
  if (link_.next_wake(&link_at) && (!any || link_at < at)) {  // Phase 3b
    at = link_at;
    any = true;
  }
  ms_t cloud_at = 0;
  if (cloud_ != nullptr && cloud_->next_wake(&cloud_at) && (!any || cloud_at < at)) {  // Phase 4
    at = cloud_at < timers_.now() ? timers_.now() : cloud_at;
    any = true;
  }
  if (any)
    *out = at;
  return any;
}

}  // namespace vcore
