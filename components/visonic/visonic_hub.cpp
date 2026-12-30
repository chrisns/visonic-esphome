#include "visonic_hub.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esphome/components/visonic_core/vc_map.h"
#include "esphome/components/visonic_core/vc_records.h"
#include "esphome/core/hal.h"
#ifdef USE_VISONIC_UPDATE_CHECK
#include <esp_ota_ops.h>
#endif
#include "esphome/core/log.h"

#ifdef USE_HOST
#include <chrono>
#include <thread>
#include "va_realtime.h"  // fixt (F6)
#endif
#include "visonic_generated.h"  // written by codegen to the top of the build's src/ directory
#include "visonic_secrets.h"    // the build secrets, as data. Nothing in this file may log one

namespace esphome::visonic {

static const char *const TAG = "visonic";

static constexpr uint32_t PASS_BUDGET_US = 20000;

// The settings table: check the linked tables against themselves and against what code
// generation says it wrote. On host with self_test every setting of every map is looked
// up by id and by key. On a device a handful per map are, which takes well under a
// millisecond and still reaches every table, so the linker keeps them all.
bool VisonicHub::check_map_table_() {
#ifdef USE_VISONIC_SELF_TEST
  const bool every_setting = true;
#else
  const bool every_setting = false;
#endif
  const vcore::MapSelfTest test = vcore::map_self_test(every_setting);
  const bool as_generated = test.table_id == visonic_generated::MAP_TABLE_ID &&
                            test.maps == visonic_generated::MAP_COUNT &&
                            visonic_map::kTableBytes == visonic_generated::MAP_TABLE_BYTES;
  this->map_table_ok_ = test.failures == 0 && as_generated;
  ESP_LOGI(TAG, "map self-test: %s maps=%u settings=%u checks=%u failures=%u table=%08x bytes=%u text=%d",
           this->map_table_ok_ ? "PASS" : "FAIL", (unsigned) test.maps, (unsigned) test.settings,
           (unsigned) test.checks, (unsigned) test.failures, (unsigned) test.table_id,
           (unsigned) visonic_map::kTableBytes, VISONIC_MAP_HAS_TEXT);
  if (!as_generated)
    ESP_LOGE(TAG, "the linked settings table is not the one this build generated (%08x, %u maps)",
             (unsigned) visonic_generated::MAP_TABLE_ID, (unsigned) visonic_generated::MAP_COUNT);
  for (unsigned index = 0; index < vcore::PanelMap::baked(); index++) {
    const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::at(index);
    if (!map.ok())
      continue;
    char name[24];
    vcore::map_name_text(map.value.panel_type(), map.value.revision(), name, sizeof(name));
    ESP_LOGI(TAG, "map %u: %s, %u settings", index, name, (unsigned) map.value.size());
  }
#ifdef USE_VISONIC_SELF_TEST
  // What a panel that is not in the build gets, and one lookup a person can read.
  const vcore::Result<vcore::PanelMap> absent = vcore::PanelMap::find(255, 255);
  ESP_LOGI(TAG, "map lookup: a panel of type 255 revision 255 gives %s", vcore::status_name(absent.status));
  const vcore::Result<vcore::PanelMap> first = vcore::PanelMap::at(0);
  if (first.ok()) {
    const vcore::Result<vcore::MapSetting> setting = first.value.by_key("EE_BELL_TIME");
    // The address comes through the gate, with no pass: a secret would give none.
    const vcore::Result<vcore::MapAccess> where =
        setting.ok() ? vcore::map_access(setting.value) : vcore::Result<vcore::MapAccess>(setting.status);
    if (setting.ok() && where.ok()) {
      ESP_LOGI(TAG, "map lookup: EE_BELL_TIME is setting %u at address 0x%04X, %u options, secret=%d",
               (unsigned) setting.value.id, (unsigned) where.value.addr,
               (unsigned) vcore::map_option_count(setting.value), vcore::map_is_secret(setting.value) ? 1 : 0);
    } else if (setting.ok()) {
      ESP_LOGI(TAG, "map lookup: EE_BELL_TIME is refused by the gate: %s", vcore::status_name(where.status));
    } else {
      ESP_LOGI(TAG, "map lookup: EE_BELL_TIME gives %s", vcore::status_name(setting.status));
    }
  }
#endif
  return this->map_table_ok_;
}

#ifdef USE_VISONIC_SELF_TEST
// Did the secrets of the YAML reach C++ as the bytes they should be? The test names what it
// built with, in VCORE_EXPECT_SECRETS, as "download:user:panel:key:token" (hex, hex, hex,
// hex, text; an empty field for a secret that was not given). Only which fields differ is
// logged, never a value, neither the built one nor the expected one.
static void check_build_secrets() {
  const char *expected = std::getenv("VCORE_EXPECT_SECRETS");
  if (expected == nullptr)
    return;
  static const char HEX[] = "0123456789ABCDEF";
  char fields[5][80] = {"", "", "", "", ""};
  const auto put_hex = [](char *out, const uint8_t *bytes, size_t count) {
    for (size_t i = 0; i < count; i++) {
      out[2 * i] = HEX[bytes[i] >> 4];
      out[2 * i + 1] = HEX[bytes[i] & 0x0F];
    }
    out[2 * count] = '\0';
  };
  if (visonic_generated::HAVE_DOWNLOAD_CODE)
    put_hex(fields[0], visonic_generated::DOWNLOAD_CODE, 2);
  if (visonic_generated::HAVE_USER_CODE)
    put_hex(fields[1], visonic_generated::USER_CODE, 2);
  if (visonic_generated::HAVE_PANEL_ID)
    put_hex(fields[2], visonic_generated::PANEL_ID, 3);
  put_hex(fields[3], visonic_generated::ENCRYPTION_KEY, visonic_generated::ENCRYPTION_KEY_BYTES);
  std::snprintf(fields[4], sizeof(fields[4]), "%s", visonic_generated::CAPTURE_TOKEN);
  static const char *const NAMES[5] = {"download_code", "user_code", "panel_id", "encryption_key", "capture_token"};
  char wrong[96] = "";
  const char *at = expected;
  for (int field = 0; field < 5; field++) {
    const char *end = at;
    while (*end != '\0' && *end != ':')
      end++;
    const size_t length = static_cast<size_t>(end - at);
    if (length != std::strlen(fields[field]) || std::strncmp(at, fields[field], length) != 0) {
      std::strncat(wrong, " ", sizeof(wrong) - std::strlen(wrong) - 1);
      std::strncat(wrong, NAMES[field], sizeof(wrong) - std::strlen(wrong) - 1);
    }
    at = *end == ':' ? end + 1 : end;
  }
  if (wrong[0] == '\0') {
    ESP_LOGI(TAG, "build secrets self-test: PASS (the five values in the firmware are the ones the test built with)");
  } else {
    ESP_LOGE(TAG, "build secrets self-test: FAIL, these differ from what the test built with:%s", wrong);
  }
}
#endif

void VisonicHub::setup() {
  ESP_LOGI(TAG, "build: %s (generated code %08x)", visonic_generated::BUILD_SUMMARY,
           (unsigned) visonic_generated::link_proof());
  if (!this->check_map_table_())
    this->status_set_error();
  this->https_.setup();
  // The core learns the time from its entry points. Give it the time now, so that a
  // deadline set during setup is counted from here and not from zero.
  this->last_tick_ = this->clock_.now_ms();
  this->core_.tick(this->last_tick_);
#ifdef USE_HOST
  // fixt (test review F6): the loop report of the integrated stall gate. The loop thread goes
  // into the real-time class as the gate's self-test puts it (va_realtime.h), so that the 50 ms
  // gap measures the firmware and not the machine. VCORE_LOOP_STALL_MS plants one stall of
  // that length on the loop thread VCORE_LOOP_STALL_AFTER_MS after setup: the negative control.
  if (const char *ms = std::getenv("VCORE_LOOP_REPORT_MS")) {
    const unsigned long value = std::strtoul(ms, nullptr, 10);
    if (value >= 100 && value <= 600000) {
      this->loop_report_ms_ = static_cast<uint32_t>(value);
      this->win_start_ = this->last_tick_;
      this->loop_rt_ = make_this_thread_realtime(16, 5);
      ESP_LOGI(TAG, "loop report: every %u ms, the loop thread is %s", (unsigned) value,
               this->loop_rt_ ? "in the real-time class" : "NOT in the real-time class");
    }
    if (const char *stall = std::getenv("VCORE_LOOP_STALL_MS")) {
      const unsigned long stall_ms = std::strtoul(stall, nullptr, 10);
      const char *after = std::getenv("VCORE_LOOP_STALL_AFTER_MS");
      if (stall_ms >= 1 && stall_ms <= 2000) {
        this->stall_ms_ = static_cast<uint32_t>(stall_ms);
        this->stall_at_ = this->last_tick_ + (after != nullptr ? std::strtoul(after, nullptr, 10) : 60000);
      }
    }
  }
#endif

#ifdef USE_VISONIC_SELF_TEST
  check_build_secrets();
  // The store adapter, end to end: read the boot counter, add one, write it, sync.
  vcore::Status was = vcore::Status::kOk;
  const vcore::Result<uint32_t> boots = this->core_.self_test().count_boot(&was);
  if (boots.ok()) {
    ESP_LOGI(TAG, "store self-test: boot %u (the record was %s)", (unsigned) boots.value, vcore::status_name(was));
  } else {
    ESP_LOGE(TAG, "store self-test: FAILED to save: %s", vcore::status_name(boots.status));
  }
  // The login budget and its mark on the real preference backend (review finding 8).
  // tests/esphome/run_host.sh damages the preference file between runs and reads this line.
  {
    const vcore::Loaded<vcore::LoginBudgetRecord> budget = vcore::load_login_budget(this->store_);
    const unsigned left = budget.value.left(30);
    // Spend one token, as a login would. An empty bucket is written down as empty.
    const vcore::Status saved = vcore::save_login_budget(
        this->store_, vcore::LoginBudgetRecord{static_cast<uint8_t>(left > 0 ? left - 1 : 0)});
    ESP_LOGI(TAG, "login budget self-test: the record was %s, %u of 30 tokens, then one spent and saved: %s",
             budget.state == vcore::Status::kBlank ? "never written" : vcore::status_name(budget.state), left,
             vcore::status_name(saved));
  }
  this->stall_test_.configure(&this->serial_, &this->https_, this->https_stub_port_);
  this->link_test_.configure();
  // The panel self-test meets a mock panel on a port the test picked at run time. The
  // address stays the configured one, and the adapter still refuses it unless it is loopback.
  if (const char *port = std::getenv("VCORE_PANEL_PORT")) {
    const unsigned long value = std::strtoul(port, nullptr, 10);
    if (value > 0 && value < 65536 && this->serial_.configured())
      this->serial_.configure(this->serial_.address(), static_cast<uint16_t>(value));
  }
  this->panel_test_.configure(&this->serial_);
  // The same for the HTTPS stand-in: the far end is on a port the test picked at run time.
  // It can still dial nothing but 127.0.0.1.
  if (const char *port = std::getenv("VCORE_HTTPS_PORT")) {
    const unsigned long value = std::strtoul(port, nullptr, 10);
    if (value > 0 && value < 65536)
      this->set_https_stub_port(static_cast<uint16_t>(value));
  }
  this->gate_test_.configure(&this->serial_, &this->https_);
  this->gate_test_.set_job_port(this->https_stub_port_);
#endif

  // The quiet self-test: it proves timers, executor, frame pool and coroutines on this
  // build. It sends nothing, so it is safe with a panel on the line.
  const vcore::Started started =
      this->core_.self_test().start(vcore::Completion{&VisonicHub::boot_test_done_, this}, false);
  if (!started.ok()) {
    ESP_LOGE(TAG, "boot self-test: could not start: %s", vcore::status_name(started.status));
    this->status_set_error();
  }
#ifdef USE_VISONIC_MASTER
#if defined(USE_HOST) && !defined(USE_VISONIC_SELF_TEST)
  // The live runner's mock panel listens on a port picked at run time (as the panel
  // self-test above does). The adapter still refuses any address that is not loopback.
  if (const char *port = std::getenv("VCORE_PANEL_PORT")) {
    const unsigned long value = std::strtoul(port, nullptr, 10);
    if (value > 0 && value < 65536 && this->serial_.configured())
      this->serial_.configure(this->serial_.address(), static_cast<uint16_t>(value));
  }
  // Integration: the cloud's HTTPS jobs meet the runner's TLS shim on a port picked at run
  // time. The worker still dials nothing but 127.0.0.1.
  if (const char *port = std::getenv("VCORE_HTTPS_PORT")) {
    const unsigned long value = std::strtoul(port, nullptr, 10);
    if (value > 0 && value < 65536)
      this->set_https_stub_port(static_cast<uint16_t>(value));
  }
#endif
#ifdef USE_VISONIC_UPDATE_CHECK
  {
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    this->update_on_trial_ = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
                             state == ESP_OTA_IMG_PENDING_VERIFY && esp_ota_check_rollback_is_possible();
    if (this->update_on_trial_)
      ESP_LOGW(TAG, "this firmware is on trial: it has %u s to reach the panel, or the previous one comes back",
               (unsigned) (this->update_limit_ms_ / 1000));
  }
#endif
  // Phase 3b: the master takes the line, and the surface reads its model.
  this->master_.start(this->core_, this->clock_.now_ms());
#ifdef USE_VISONIC_LTE
  this->tcp_.set_lte(&this->lte_);
  this->https_.set_lte(&this->lte_);
#endif
  this->integ_.setup(this->clock_.now_ms());  // integration
#ifdef USE_VISONIC_LTE
  this->integ_.side().set_bearers(&this->lte_, this->bearer_config_, this->clock_.now_ms());
#endif
#ifdef USE_VISONIC_HA
  if (this->ha_ != nullptr)
    this->ha_->set_panel_model(&this->core_.link().model);
  this->integ_.attach_surface(this->ha_);  // integration
#endif
#endif
#ifdef USE_VISONIC_HA
  if (this->ha_ != nullptr) {
    this->ha_->set_clock(&this->clock_);
    this->ha_->setup(this->store_, this->clock_.now_ms(), this->random_.next_u32());
#ifdef USE_VISONIC_HOME
    this->ha_->set_direct(&this->home_);
    this->home_.setup(this->ha_);
#endif
  }
#endif
}

#ifdef USE_VISONIC_MASTER
#ifdef USE_VISONIC_UPDATE_CHECK
void VisonicHub::check_update_(vcore::ms_t now) {
  if (!this->update_on_trial_)
    return;
  if (this->core_.link().state.mode() == vcore::MasterMode::kPowerlink) {
    this->update_on_trial_ = false;
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "the new firmware has the panel: kept (%s)", esp_err_to_name(err));
    return;
  }
  // The clock starts with the board, so `now` is the time since this start.
  if (now < this->update_limit_ms_)
    return;
  this->update_on_trial_ = false;
  ESP_LOGE(TAG, "the new firmware did not reach the panel in %u s: going back to the previous one",
           (unsigned) (this->update_limit_ms_ / 1000));
  this->master_.park(this->core_, now);
  esp_ota_mark_app_invalid_rollback_and_reboot();
}
#endif
void VisonicHub::on_shutdown() { this->master_.park(this->core_, this->clock_.now_ms()); }
void VisonicHub::on_safe_shutdown() { this->master_.park(this->core_, this->clock_.now_ms()); }
#endif

#ifdef USE_VISONIC_HA
// The boot hold: the API and everything after it wait until the first panel state, or
// the hold's limit. This component's own loop() keeps running meanwhile.
bool VisonicHub::can_proceed() { return this->ha_ == nullptr || this->ha_->can_proceed(this->clock_.now_ms()); }
#endif

void VisonicHub::boot_test_done_(void *self, vcore::Ticket, vcore::Status status) {
  auto *hub = static_cast<VisonicHub *>(self);
  const vcore::FramePool::Stats &pool = vcore::FramePool::stats();
  hub->boot_test_reported_ = true;
  if (status == vcore::Status::kOk) {
    ESP_LOGI(TAG, "boot self-test: PASS (coroutine frames: largest %u of %u bytes, %u of %u blocks)",
             (unsigned) pool.largest_request, (unsigned) vcore::FramePool::kBlockBytes, (unsigned) pool.high_water,
             (unsigned) vcore::FramePool::kBlocks);
  } else {
    ESP_LOGE(TAG, "boot self-test: FAIL: %s", vcore::status_name(status));
    hub->status_set_error();
  }
#ifdef USE_VISONIC_SELF_TEST
  hub->stall_test_.boot_done();
  hub->link_test_.boot_done();
  hub->panel_test_.boot_done();
  hub->gate_test_.boot_done();
#endif
}

void VisonicHub::loop() {
  // One loop pass. The clock is read once: every call below sees the same time.
  const vcore::ms_t now = this->clock_.now_ms();
  const uint32_t started_us = micros();

  // Input first ...
  this->serial_.poll(this->core_, now);
#ifdef USE_VISONIC_SELF_TEST
  this->stall_test_.before_tick(this->core_, now);
#endif
#ifdef USE_VISONIC_LTE
  this->lte_.poll(now, this->random_.next_u32());
#endif
  this->tcp_.poll(this->core_, now);
  this->https_.poll(this->core_, now);
  // ... then timers and whatever became ready.
  this->core_.tick(now);
#ifdef USE_VISONIC_MASTER
  this->master_.after_tick(this->core_, now);
  this->integ_.after_tick(now);  // integration
#ifdef USE_VISONIC_UPDATE_CHECK
  this->check_update_(now);
#endif
#endif
#ifdef USE_HOST
  this->serial_.flush(now);
#endif
#ifdef USE_VISONIC_HA
  // After the core's tick: the surface reads what the pass changed.
  if (this->ha_ != nullptr)
    this->ha_->loop(now);
#ifdef USE_VISONIC_HOME
  this->home_.loop(now);
#endif
#endif

  const uint32_t pass_us = micros() - started_us;
  if (pass_us > this->max_pass_us_)
    this->max_pass_us_ = pass_us;
  if (pass_us > PASS_BUDGET_US && this->slow_passes_++ == 0)
    ESP_LOGW(TAG, "a loop pass spent %u us in the core: over the 20 ms budget", (unsigned) pass_us);
  const uint32_t gap = static_cast<uint32_t>(now - this->last_tick_);
  if (gap > this->max_tick_gap_ms_)
    this->max_tick_gap_ms_ = gap;
  this->last_tick_ = now;
#ifdef USE_HOST
  if (this->loop_report_ms_ != 0)
    this->loop_report_(now, gap, pass_us);
#endif
  if (!this->reentry_reported_ && this->core_.stats().reentered > 0) {
    this->reentry_reported_ = true;
    ESP_LOGE(TAG, "an adapter called the core from inside the core. That call was ignored. This is a bug.");
  }
#ifdef USE_VISONIC_SELF_TEST
  this->stall_test_.after_tick(this->core_, now, pass_us);
  this->link_test_.after_tick(this->core_, this->serial_, this->https_stub_port_, now);
  this->panel_test_.after_tick(this->core_, now);
  this->gate_test_.after_tick(this->core_, now, pass_us);
#ifdef USE_HOST
  this->serial_.flush(now);  // what a self-test queued in this pass leaves in this pass
#endif
#endif
}

#ifdef USE_HOST
// fixt (test review F6): one line per window, then a new window.
void VisonicHub::loop_report_(vcore::ms_t now, uint32_t gap, uint32_t pass_us) {
  if (gap > this->win_gap_ms_)
    this->win_gap_ms_ = gap;
  if (pass_us > this->win_pass_us_)
    this->win_pass_us_ = pass_us;
  if (pass_us > PASS_BUDGET_US)
    this->win_slow_++;
  this->win_passes_++;
  if (this->stall_ms_ != 0 && now >= this->stall_at_) {
    ESP_LOGW(TAG, "loop report: a %u ms stall planted on the loop thread (negative control)", (unsigned) this->stall_ms_);
    std::this_thread::sleep_for(std::chrono::milliseconds(this->stall_ms_));
    this->stall_ms_ = 0;
  }
  if (now - this->win_start_ < this->loop_report_ms_)
    return;
  ESP_LOGI(TAG, "loop report: window_ms=%u passes=%u max_tick_gap_ms=%u max_pass_us=%u passes_over_budget=%u realtime=%u",
           (unsigned) (now - this->win_start_), (unsigned) this->win_passes_, (unsigned) this->win_gap_ms_,
           (unsigned) this->win_pass_us_, (unsigned) this->win_slow_, this->loop_rt_ ? 1u : 0u);
  this->win_start_ = now;
  this->win_gap_ms_ = this->win_pass_us_ = this->win_slow_ = this->win_passes_ = 0;
}
#endif

void VisonicHub::dump_config() {
  ESP_LOGCONFIG(TAG, "Visonic:");
  ESP_LOGCONFIG(TAG, "  Build: %s", visonic_generated::BUILD_SUMMARY);
  ESP_LOGCONFIG(TAG, "  Mode: %s", vcore::kObserver ? "observer (cannot transmit)" : "master");
  // Which build secrets are in the firmware. Never their values.
  ESP_LOGCONFIG(TAG, "  Build secrets: download code %s, user code %s, panel id %s, encryption key %s, capture token %s",
                visonic_generated::HAVE_DOWNLOAD_CODE ? "set" : "not set", visonic_generated::HAVE_USER_CODE ? "set" : "not set",
                visonic_generated::HAVE_PANEL_ID ? "set" : "not set",
                visonic_generated::ENCRYPTION_KEY_BYTES != 0 ? "set" : "not set",
                visonic_generated::CAPTURE_TOKEN[0] != '\0' ? "set" : "not set");
  ESP_LOGCONFIG(TAG, "  Settings table: %u map(s), %u bytes, id %08x, %s, self-test %s", vcore::PanelMap::baked(),
                (unsigned) visonic_map::kTableBytes, (unsigned) visonic_map::kTableId,
                VISONIC_MAP_HAS_TEXT ? "with display text" : "no display text", this->map_table_ok_ ? "passed" : "FAILED");
#ifdef USE_ESP32
  ESP_LOGCONFIG(TAG, "  Panel link: UART at %u baud, receive ring high water %u bytes, %u pass(es) found it nearly full",
                (unsigned) this->serial_.baud(), (unsigned) this->serial_.rx_high_water(),
                (unsigned) this->serial_.rx_near_full());
#endif
#ifdef USE_HOST
  if (!this->serial_.configured()) {
    ESP_LOGCONFIG(TAG, "  Panel link: none configured");
  } else if (this->serial_.stats().refused) {
    ESP_LOGCONFIG(TAG, "  Panel link: REFUSED, '%s' is not loopback (socket calls made: %u)", this->serial_.address(),
                  (unsigned) this->serial_.stats().socket_calls);
  } else {
    ESP_LOGCONFIG(TAG, "  Panel link: tcp %s:%u, %s", this->serial_.address(), (unsigned) this->serial_.port(),
                  this->serial_.connected() ? "up" : "down");
  }
#endif
#ifdef USE_VISONIC_LTE
  {
    const LteLink::Stats s = this->lte_.stats();
    ESP_LOGCONFIG(TAG, "  LTE: %s, control centre over %s, guard passed %u out and %u in, dropped %u out and %u in",
                  this->lte_.lte_up() ? "up" : "down", this->lte_.on_lte() ? "LTE" : "Wi-Fi", (unsigned) s.passed_out,
                  (unsigned) s.passed_in, (unsigned) s.dropped_out, (unsigned) s.dropped_in);
  }
#endif
  ESP_LOGCONFIG(TAG, "  HTTPS worker: %s", this->https_.started() ? "started" : "NOT started");
  ESP_LOGCONFIG(TAG, "  TCP client: %s, %u connection(s) made, last end: %s (errno %d)",
                this->tcp_.connected() ? "connected" : "not connected", (unsigned) this->tcp_.stats().connected,
                TcpLink::end_name(this->tcp_.last_end()), this->tcp_.last_errno());
  ESP_LOGCONFIG(TAG, "  Coroutine frame pool: %u blocks of %u bytes", (unsigned) vcore::FramePool::kBlocks,
                (unsigned) vcore::FramePool::kBlockBytes);
  ESP_LOGCONFIG(TAG, "  Boot self-test: %s",
                !this->boot_test_reported_ ? "running" : this->core_.self_test().passes() > 0 ? "passed" : "FAILED");
  ESP_LOGCONFIG(TAG, "  Loop: largest gap between ticks %u ms, longest pass %u us, passes over budget %u",
                (unsigned) this->max_tick_gap_ms_, (unsigned) this->max_pass_us_, (unsigned) this->slow_passes_);
#ifdef USE_VISONIC_MASTER
  this->integ_.dump_config();
#endif
#ifdef USE_VISONIC_HA
  if (this->ha_ != nullptr)
    this->ha_->dump_config();
#ifdef USE_VISONIC_HOME
  this->home_.dump_config();
#endif
#endif
}

}  // namespace esphome::visonic
