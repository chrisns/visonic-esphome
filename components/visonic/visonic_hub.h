#pragma once
// VisonicHub: the ESPHome component. It owns the adapters and the Core and turns ESPHome's
// loop() into the core's loop pass: read the clock once, deliver input, tick.
// Contract: docs/design/core-contracts.md, "Execution model".

#include "esphome/components/visonic_core/vc_core.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"

#include "va_basics.h"
#include "va_ha.h"
#include "va_home.h"
#include "va_https.h"
#include "va_lte.h"
#include "va_master.h"
#include "va_integ.h"  // integration
#include "va_selftest.h"
#include "va_serial.h"
#include "va_store.h"
#include "va_tcp.h"

namespace esphome::visonic {

class VisonicHub : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
#ifdef USE_VISONIC_MASTER
  // Phase 3b: shutdown and the reboot after an OTA park the master (boot-recovery.md 7).
  void on_shutdown() override;
  void on_safe_shutdown() override;
#endif
#ifdef USE_VISONIC_HA
  // Between Wi-Fi (250) and the API server (200): Wi-Fi comes up during the boot hold, and
  // the hub's own loop, which feeds the panel model, runs while the hold waits. The API and
  // OTA come after the hold (ha-surface.md 4.3).
  float get_setup_priority() const override { return 225.0f; }
  bool can_proceed() override;
  void set_ha(HaSurface *ha) { this->ha_ = ha; }
#ifdef USE_VISONIC_HOME
  void set_home(const HomeOptions &options) { this->home_.configure(options); }
  void set_zone_name(uint8_t zone, const char *name) { this->home_.set_zone_name(zone, name); }
#endif
#else
  // After the UART and the network components, before nothing in particular.
  float get_setup_priority() const override { return setup_priority::LATE; }
#endif

#ifdef USE_ESP32
  void set_uart(uart::IDFUARTComponent *uart) { this->serial_.set_uart(uart); }
  // fixc (review 2, M4): cloud.tls_verify. The PEM of the one root for `ca`; null for `none`.
  void set_cloud_tls(const char *ca_pem) { this->https_.set_ca_certificate(ca_pem); }
#endif
#ifdef USE_VISONIC_UPDATE_CHECK
  void set_update_check(uint32_t panel_within_ms) { this->update_limit_ms_ = panel_within_ms; }
#endif
#ifdef USE_VISONIC_LTE
  // cloud.lte. The times are the policy's (vc_bearer.h).
  void set_lte(const char *host, uint16_t port, uint16_t https_port, uint32_t link_grace_ms, uint32_t fail_after_ms,
               uint32_t stay_ms) {
    this->lte_.configure(host, port, https_port);
    this->bearer_config_.link_grace_ms = link_grace_ms;
    this->bearer_config_.fail_after_ms = fail_after_ms;
    this->bearer_config_.stay_ms = stay_ms;
  }
  // For template sensors in the YAML.
  const LteLink &lte() const { return this->lte_; }
#endif
#ifdef USE_HOST
  void set_host_serial(const char *address, uint16_t port) { this->serial_.configure(address, port); }
  void set_https_stub_port(uint16_t port) {
    this->https_stub_port_ = port;
    this->https_.set_stub_port(port);
  }
#endif

  vcore::Core &core() { return this->core_; }
#ifdef USE_VISONIC_MASTER
  // Integration (codegen): the cloud role's settings and the config engine's flags.
  void set_cloud(const char *host, uint16_t port, uint16_t https_port, bool allow_arm, bool allow_write, bool allow_download,
                 bool allow_images, bool allow_code_reads, bool allow_mute, bool dry_run) {
    CloudSettings c;
    c.host = host;
    c.port = port;
    c.https_port = https_port;
    c.flags.allow_arm = allow_arm;
    c.flags.allow_write = allow_write;
    c.flags.allow_download = allow_download;
    c.flags.allow_images = allow_images;
    c.flags.allow_code_reads = allow_code_reads;
    c.flags.allow_mute = allow_mute;
    c.flags.dry_run = dry_run;
    this->integ_.set_cloud(c);
  }
  void set_config(bool enabled, bool allow_write, bool allow_enrol) { this->integ_.set_config(enabled, allow_write, allow_enrol); }
#endif

 protected:
#ifdef USE_VISONIC_UPDATE_CHECK
  // After an update: the new image is kept once it has the panel in PowerLink, and given up
  // for the one before it when it does not get there in time.
  void check_update_(vcore::ms_t now);
  uint32_t update_limit_ms_{0};
  bool update_on_trial_{false};
#endif
  static void boot_test_done_(void *self, vcore::Ticket ticket, vcore::Status status);
  bool check_map_table_();

  EspClock clock_;
  EspRandom random_;
  EspLog log_;
  PrefStore store_;
#ifdef USE_ESP32
  UartSerial serial_;
#endif
#ifdef USE_HOST
  TcpSerial serial_;
  uint16_t https_stub_port_{0};
#endif
  HttpsWorker https_;
  TcpLink tcp_;
#ifdef USE_VISONIC_LTE
  LteLink lte_;
  vcore::BearerConfig bearer_config_;
#endif
  // The Core sits inside the component, and ESPHome constructs components in static
  // storage: it is static RAM and the size gate sees it.
  vcore::Core core_{vcore::Ports{clock_, random_, store_, log_, serial_, https_, tcp_}};
#ifdef USE_VISONIC_MASTER
  MasterDriver master_;  // Phase 3b
  Integration integ_{core_};  // integration: the cloud side and the config engine
#endif
#ifdef USE_VISONIC_SELF_TEST
  StallSelfTest stall_test_;
  LinkSelfTest link_test_;
  PanelSelfTest panel_test_;
  GateSelfTest gate_test_;
#endif

  // Health of the loop, as the hub sees it.
  vcore::ms_t last_tick_{0};
  uint32_t max_tick_gap_ms_{0};
  uint32_t max_pass_us_{0};
  uint32_t slow_passes_{0};  // loop passes whose core calls took over the 20 ms budget
  bool boot_test_reported_{false};
  bool map_table_ok_{false};
  bool reentry_reported_{false};
#ifdef USE_HOST
  // fixt (test review F6): the loop measured in windows on any host build, for the stall gate
  // of the integrated firmware (VCORE_LOOP_REPORT_MS), and its planted stall.
  void loop_report_(vcore::ms_t now, uint32_t gap, uint32_t pass_us);
  uint32_t loop_report_ms_{0};
  vcore::ms_t win_start_{0};
  uint32_t win_gap_ms_{0};
  uint32_t win_pass_us_{0};
  uint32_t win_slow_{0};
  uint32_t win_passes_{0};
  uint32_t stall_ms_{0};
  vcore::ms_t stall_at_{0};
  bool loop_rt_{false};
#endif
#ifdef USE_VISONIC_HA
  HaSurface *ha_{nullptr};
#endif
#ifdef USE_VISONIC_HOME
  HomeLink home_;
#endif
};

}  // namespace esphome::visonic
