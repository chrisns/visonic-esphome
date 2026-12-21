#pragma once
// MasterDriver: Phase 3b, the adapter side of the PowerLink master. Built when the YAML says
// `run_master: true`. It starts the master in the Core with the build's codes (as data from
// visonic_secrets.cpp, never logged), logs what the master does in words that carry no code,
// parks it from the shutdown hook, and on host builds can run a short arm and disarm cycle
// for the live runner (VCORE_MASTER_TEST=arm_cycle in the environment).

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_MASTER

#include "esphome/components/visonic_core/vc_core.h"

namespace esphome::visonic {

class MasterDriver {
 public:
  // Configure the master from the build and start it (boot-recovery.md B1 to B3).
  void start(vcore::Core &core, vcore::ms_t now);
  // After each Core::tick: log changes, and drive the host-only test cycle.
  void after_tick(vcore::Core &core, vcore::ms_t now);
  // The shutdown and OTA hook (boot-recovery.md section 7).
  void park(vcore::Core &core, vcore::ms_t now);

 private:
  enum class Test : uint8_t { OFF, WAIT_POWERLINK, ARMING, WAIT_ARMED, DISARMING, WAIT_DISARMED, DONE };
  void test_step_(vcore::Core &core, vcore::ms_t now);

  bool started_{false};
  vcore::MasterMode last_mode_{vcore::MasterMode::kStopped};
  vcore::LimitedReason last_reason_{vcore::LimitedReason::kNone};
  bool last_startup_{false};
  vcore::PartitionStatus last_status_{vcore::PartitionStatus::kUnknown};
  Test test_{Test::OFF};
  vcore::ms_t test_deadline_{0};
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_MASTER
