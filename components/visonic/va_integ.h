#pragma once
// Integration: the adapter side of the one Core. Built with the master (`run_master: true`).
//
//   * the cloud side (vcore::CloudSide): the capture arena's bookkeeping for the cloud poster
//     and Home Assistant's capture shelf, and, with `cloud.enabled`, the uplink with the
//     build's host, ports, flags, panel id and DC-09 key (MbedAesCbc on the board, the core's
//     SoftAesCbc on host);
//   * the config engine (Phase 5): the Core's CfgEngine configured with the build's map,
//     download code and flags, wrapped in CoreConfigEngine for the surface and ticked every
//     loop pass (with `api:` and `config.enabled`).
//
// On host it can run the end-to-end cycle of the live runner (VCORE_INTEG_TEST=1, or 2 with
// no capture): PowerLink,
// the cloud's session (and with 1 a capture the cloud asks for, streamed to the cloud and
// offered to Home Assistant), then a Home Assistant arm and disarm through the panel model. It logs "integration test: PASS".

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_MASTER

#include "esphome/components/visonic_core/vc_aes.h"
#include "esphome/components/visonic_core/vc_cloud_side.h"
#include "esphome/components/visonic_core/vc_core.h"

#ifdef USE_ESP32
#include "va_aes.h"
#endif
#ifdef USE_VISONIC_HA
#include "vh_cfg_engine.h"
#endif

namespace esphome::visonic {

class HaSurface;

struct CloudSettings {
  const char *host = nullptr;
  uint16_t port = 0;
  uint16_t https_port = 0;
  vcore::CloudFlags flags;
};

class Integration {
 public:
  explicit Integration(vcore::Core &core) : core_(core), side_(core) {}

  void set_cloud(const CloudSettings &settings) {
    cloud_ = settings;
    cloud_on_ = true;
  }
  void set_config(bool enabled, bool allow_write, bool allow_enrol) {
    config_on_ = enabled;
    config_write_ = allow_write;
    config_enrol_ = allow_enrol;
  }

  // After the master has started.
  void setup(vcore::ms_t now);
#ifdef USE_VISONIC_HA
  // The surface's config engine and capture files.
  void attach_surface(HaSurface *ha);
#endif
  // After Core::tick, every loop pass.
  void after_tick(vcore::ms_t now);
  void dump_config();

  vcore::CloudSide &side() { return side_; }
  // The cloud's settings as booleans for the debug dump (kDumpCloud* of vh_dump.h).
  uint16_t dump_cloud_bits() const;

 private:
  enum class Test : uint8_t { OFF, WAIT_POWERLINK, WAIT_CLOUD, HA_ARM, WAIT_ARMED, HA_DISARM, WAIT_DISARMED, DONE };
  void test_step_(vcore::ms_t now);
  static void command_done_(void *self, vcore::Ticket ticket, vcore::Outcome outcome);

  vcore::Core &core_;
  vcore::CloudSide side_;
  CloudSettings cloud_;
  bool cloud_on_{false};
  bool cloud_started_{false};
  bool config_on_{false};
  bool config_write_{false};
  bool config_enrol_{false};
#ifdef USE_ESP32
  MbedAesCbc aes_;
#else
  vcore::SoftAesCbc aes_;
#endif
#ifdef USE_VISONIC_HA
  CoreConfigEngine engine_{core_.cfg()};
  // The keys of the YAML's config entities, which the engine's `entities` scope reads (the
  // "Refresh panel config" button). The engine keeps the pointer.
  const char *cfg_keys_[VISONIC_HA_CONFIG_ENTITIES] = {};
#endif
  Test test_{Test::OFF};
  vcore::ms_t test_deadline_{0};
  int outcome_{-1};
  bool test_capture_{true};
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_MASTER
