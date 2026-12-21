#pragma once
// Core: the top of the portable core. The adapter owns one, feeds it input through the
// entry points and calls tick() once per loop pass, last.
// Contract: docs/design/core-contracts.md, "Execution model".
//
// For now the Core owns the timers, the executor, the operation table, the HTTPS slot and
// the self-test. The line scheduler, the master, the uplink and the config engine join it
// in later phases.

#include <cstdint>

#include "vc_bytes.h"
#include "vc_cfg_engine.h"
#include "vc_config.h"
#include "vc_coro.h"
#include "vc_https.h"
#include "vc_ops.h"
#include "vc_panel_link.h"
#include "vc_ports.h"
#include "vc_selftest.h"
#include "vc_timers.h"

namespace vcore {

class CloudUplink;  // Phase 4 (vc_cloud_uplink.h)
class CloudSide;    // integration (vc_cloud_side.h)

// Everything the core needs from outside. All of it outlives the Core.
struct Ports {
  Clock &clock;
  Random &random;
  Store &store;
  Log &log;
  SerialPort &serial;
  HttpsJobs &https;
  TcpClient &tcp;
};

class Core {
 public:
  struct Stats {
    uint32_t entries = 0;      // entry point calls
    uint32_t reentered = 0;    // calls made from inside another entry point. A bug in the caller: they were ignored
    uint32_t over_budget = 0;  // entry points that ended with work left for the next tick
    uint32_t max_steps = 0;    // most coroutine steps in one entry point
    uint32_t max_timers = 0;   // most timer callbacks in one tick
    uint32_t tcp_events = 0;   // TCP events seen. Only the self-test's echo consumes them until Phase 4
  };

  explicit Core(const Ports &ports);
  ~Core();
  Core(const Core &) = delete;
  Core &operator=(const Core &) = delete;

  // ---- entry points. Loop thread only, never from inside one another. None of them blocks.
  // In one loop pass: input first, tick last, all with the same time.
  void on_bytes(Dir dir, ByteView bytes, ms_t at);
  void on_tcp(TcpEvent event, ByteView bytes, ms_t at);
  void on_https_done(JobId id, const HttpsResult &result, ms_t at);
  void tick(ms_t now);

  ms_t now() const { return timers_.now(); }
  // No operation in hand and no coroutine ready to run.
  bool idle() const { return ops_.idle() && !exec_.has_ready(); }
  // When tick() next has something to do: now, if work is queued or a timer is due,
  // otherwise the next deadline. False when there is nothing at all. Tests step with this.
  bool next_wake(ms_t *out) const;

  const Stats &stats() const { return stats_; }
  const Ports &ports() const { return ports_; }
  Timers &timers() { return timers_; }
  Executor &executor() { return exec_; }
  OpTable &ops() { return ops_; }
  HttpsSlot &https() { return https_; }
  SelfTest &self_test() { return self_test_; }
  // ---- Phase 3b: the panel's UART (vc_panel_link.h). The adapter starts the master with
  // link().attach_master(config, now); park() is the shutdown and OTA hook.
  PanelLink &link() { return link_; }
  void park(ms_t now);
  // ---- end Phase 3b

  // ---- Phase 4: the cloud uplink. Its owner builds it with the line scheduler and attaches
  // it here: then TCP events go to it (not to the self-test), it ticks with the core, and its
  // deadlines count in next_wake(). It must outlive the Core, or be detached with nullptr.
  void attach_cloud(CloudUplink *uplink) { cloud_ = uplink; }
  CloudUplink *cloud() { return cloud_; }

  // ---- Integration: the config engine (Phase 5) on the link's scheduler. Built with no
  // options; the adapter calls cfg().configure() with the build's map, code and flags, wraps
  // it in CoreConfigEngine for the surface and ticks that every loop pass.
  CfgEngine &cfg() { return cfg_; }
  // ---- Integration: the cloud side (vc_cloud_side.h) feeds the uplink what the master knows,
  // each tick before the uplink's own. CloudSide::start attaches it. Not owned.
  void attach_side(CloudSide *side) { side_ = side; }
  // ---- end integration

 private:
  class Entry;

  // THE ORDER OF THESE MEMBERS IS A RULE. Members are destroyed last to first. The
  // operation table holds the coroutines, and destroying a coroutine runs its guards,
  // which refer to the role that started it. So `ops_` comes after every role: it is
  // destroyed first, while the roles its guards reach for are whole, and before the
  // executor and the timers it points into. A role therefore takes the table by reference
  // in its constructor and must not use it there. A new role goes above `ops_`.
  // tests/native/test_core.cpp checks the order.
  Ports ports_;
  Timers timers_;
  Executor exec_;
  HttpsSlot https_;
  SelfTest self_test_;
  PanelLink link_;  // Phase 3b
  CfgEngine cfg_;   // Phase 5, wired at the integration: a role, so above ops_
  OpTable ops_;
  Stats stats_;
  bool in_entry_ = false;
  CloudUplink *cloud_ = nullptr;  // Phase 4: not owned
  CloudSide *side_ = nullptr;     // integration: not owned
};

}  // namespace vcore
