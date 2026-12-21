// The adapter side of the Phase 3b master (va_master.h).
#include "va_master.h"

#ifdef USE_VISONIC_MASTER

#include <cstdlib>
#include <cstring>

#include "esphome/core/log.h"
#include "visonic_secrets.h"  // the build secrets, as data. Nothing in this file may log one

namespace esphome::visonic {

static const char *const TAG = "visonic.master";
// How long each step of the host test cycle may take.
static constexpr vcore::ms_t TEST_STEP_MS = 120000;

void MasterDriver::start(vcore::Core &core, vcore::ms_t now) {
  vcore::MasterConfig cfg;
  cfg.have_download_code = visonic_generated::HAVE_DOWNLOAD_CODE;
  cfg.have_user_code = visonic_generated::HAVE_USER_CODE;
  for (size_t i = 0; i < 2; i++) {
    cfg.download_code[i] = visonic_generated::DOWNLOAD_CODE[i];
    cfg.user_code[i] = visonic_generated::USER_CODE[i];
  }
#ifdef USE_VISONIC_TIME_SYNC
  cfg.time_sync = true;
#endif
#ifdef USE_VISONIC_NO_BAUD_CHANGE
  cfg.no_baud_change = true;  // panel.baud: 9600
#endif
#ifdef VISONIC_PANEL_TYPE
  cfg.panel_type = VISONIC_PANEL_TYPE;  // panel.type; the panel's 3C overrides it
#endif
  core.link().attach_master(cfg, now);
  // The codes are in the master now; this copy is not kept.
  std::memset(cfg.download_code, 0, sizeof(cfg.download_code));
  std::memset(cfg.user_code, 0, sizeof(cfg.user_code));
  this->started_ = true;
  ESP_LOGI(TAG, "master started: download code %s, user code %s, time sync %s, baud %s", cfg.have_download_code ? "set" : "not set",
           cfg.have_user_code ? "set" : "not set",
#ifdef USE_VISONIC_TIME_SYNC
           "on",
#else
           "off",
#endif
           cfg.no_baud_change ? "9600 (no baud change)" : "auto");
#ifdef USE_HOST
  const char *test = std::getenv("VCORE_MASTER_TEST");
  if (test != nullptr && std::strcmp(test, "arm_cycle") == 0) {
    this->test_ = Test::WAIT_POWERLINK;
    this->test_deadline_ = now + TEST_STEP_MS;
  }
#endif
}

void MasterDriver::after_tick(vcore::Core &core, vcore::ms_t now) {
  if (!this->started_)
    return;
  const vcore::PanelMaster &m = core.link().master;
  const vcore::PanelState &st = core.link().state;
  if (st.mode() != this->last_mode_) {
    this->last_mode_ = st.mode();
    ESP_LOGI(TAG, "master mode: %s (step %s, logins %u)", vcore::master_mode_name(st.mode()), vcore::master_step_name(m.step()),
             (unsigned) m.stats().logins);
  }
  if (m.limited_reason() != this->last_reason_) {
    this->last_reason_ = m.limited_reason();
    ESP_LOGW(TAG, "master limited mode reason: %u", (unsigned) this->last_reason_);
  }
  if (m.startup_success() && !this->last_startup_)
    ESP_LOGI(TAG, "master start-up success");
  this->last_startup_ = m.startup_success();
  if (st.status() != this->last_status_) {
    this->last_status_ = st.status();
    ESP_LOGI(TAG, "panel state: %s", vcore::partition_status_name(st.status()));
  }
  this->test_step_(core, now);
}

void MasterDriver::test_step_(vcore::Core &core, vcore::ms_t now) {
  if (this->test_ == Test::OFF || this->test_ == Test::DONE)
    return;
  vcore::PanelMaster &m = core.link().master;
  const vcore::PanelState &st = core.link().state;
  if (now > this->test_deadline_) {
    ESP_LOGE(TAG, "master test: FAIL at step %u", (unsigned) this->test_);
    this->test_ = Test::DONE;
    return;
  }
  switch (this->test_) {
    case Test::WAIT_POWERLINK:
      if (st.mode() == vcore::MasterMode::kPowerlink && m.startup_success() && st.status() == vcore::PartitionStatus::kDisarmed) {
        ESP_LOGI(TAG, "master test: PowerLink reached after %u logins", (unsigned) m.stats().logins);
        this->test_ = Test::ARMING;
      }
      break;
    case Test::ARMING: {
      const vcore::MasterResult r = m.command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, now);
      ESP_LOGI(TAG, "master test: arm away answered %s", vcore::master_result_name(r));
      this->test_ = r == vcore::MasterResult::kSuccess ? Test::WAIT_ARMED : Test::DONE;
      this->test_deadline_ = now + TEST_STEP_MS;
      break;
    }
    case Test::WAIT_ARMED:
      if (st.status() == vcore::PartitionStatus::kArmedAway || st.status() == vcore::PartitionStatus::kArmingAway) {
        ESP_LOGI(TAG, "master test: the panel reads %s", vcore::partition_status_name(st.status()));
        this->test_ = Test::DISARMING;
      }
      break;
    case Test::DISARMING: {
      const vcore::MasterResult r = m.command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, now);
      ESP_LOGI(TAG, "master test: disarm answered %s", vcore::master_result_name(r));
      this->test_ = r == vcore::MasterResult::kSuccess ? Test::WAIT_DISARMED : Test::DONE;
      this->test_deadline_ = now + TEST_STEP_MS;
      break;
    }
    case Test::WAIT_DISARMED:
      if (st.status() == vcore::PartitionStatus::kDisarmed) {
        ESP_LOGI(TAG, "master test: PASS (arm and disarm, %u logins)", (unsigned) m.stats().logins);
        this->test_ = Test::DONE;
      }
      break;
    case Test::OFF:
    case Test::DONE:
      break;
  }
}

void MasterDriver::park(vcore::Core &core, vcore::ms_t now) {
  if (!this->started_)
    return;
  core.park(now);
  ESP_LOGI(TAG, "master parked");
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_MASTER
