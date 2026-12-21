// The adapter side of the integration (va_integ.h).
#include "va_integ.h"

#ifdef USE_VISONIC_MASTER

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esphome/components/visonic_core/vc_map.h"
#include "esphome/core/log.h"
#include "vh_dump.h"
#include "visonic_secrets.h"  // the build secrets, as data. Nothing in this file may log one

#ifdef USE_VISONIC_HA
#include "va_ha.h"
#endif

namespace esphome::visonic {

static const char *const TAG = "visonic.integ";
static constexpr vcore::ms_t TEST_STEP_MS = 150000;

void Integration::setup(vcore::ms_t now) {
  vcore::CloudUplinkConfig cfg;
  static char panel_id[7];
  std::snprintf(panel_id, sizeof(panel_id), "%02x%02x%02x", visonic_generated::PANEL_ID[0], visonic_generated::PANEL_ID[1],
                visonic_generated::PANEL_ID[2]);
  bool cloud = this->cloud_on_ && visonic_generated::HAVE_PANEL_ID;
  if (cloud) {
    cfg.host = this->cloud_.host;
    cfg.port = this->cloud_.port;
    cfg.https_port = this->cloud_.https_port;
#ifdef USE_HOST
    // The live runner's mock cloud listens on ports picked at run time. The adapters still
    // refuse any address that is not loopback.
    if (const char *p = std::getenv("VCORE_CLOUD_PORT"))
      cfg.port = static_cast<uint16_t>(std::strtoul(p, nullptr, 10));
    if (const char *p = std::getenv("VCORE_HTTPS_PORT"))
      cfg.https_port = static_cast<uint16_t>(std::strtoul(p, nullptr, 10));
#endif
    cfg.panel_id = panel_id;
    cfg.flags = this->cloud_.flags;
    // fixc (review 2, M3): a cloud login is written only with the build's own download code.
    if (visonic_generated::HAVE_DOWNLOAD_CODE)
      cfg.flags.download_code = visonic_generated::DOWNLOAD_CODE;
    if (visonic_generated::ENCRYPTION_KEY_BYTES != 0 &&
        this->aes_.set_key(vcore::ByteView(visonic_generated::ENCRYPTION_KEY, visonic_generated::ENCRYPTION_KEY_BYTES)) ==
            vcore::Status::kOk)
      cfg.cipher = &this->aes_;
  }
  const vcore::Status s = this->side_.start(cfg, cloud, now);
  this->cloud_started_ = cloud && s == vcore::Status::kOk;
  if (cloud && !this->cloud_started_)
    ESP_LOGE(TAG, "the cloud uplink did not start: %s", vcore::status_name(s));
  else
    ESP_LOGI(TAG, "cloud side started: cloud %s, DC-09 %s", this->cloud_started_ ? "on" : "off",
             cfg.cipher != nullptr ? "on" : "off");

  // The config engine: the build's map for this panel, the download code, the flags.
  vcore::CfgOptions options;
  for (unsigned i = 0; i < vcore::PanelMap::baked(); i++) {
    const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::at(i);
    if (map.ok() && map.value.panel_type() == core_.link().master.config().panel_type) {
      options.map = map.value;
      break;
    }
  }
  if (visonic_generated::HAVE_DOWNLOAD_CODE)
    options.download_code = visonic_generated::DOWNLOAD_CODE;
  options.allow_write = this->config_on_ && this->config_write_;
  options.allow_enrol = this->config_on_ && this->config_enrol_;
  core_.cfg().configure(options);

#ifdef USE_HOST
  const char *test = std::getenv("VCORE_INTEG_TEST");
  if (test != nullptr && (test[0] == '1' || test[0] == '2')) {
    this->test_capture_ = test[0] == '1';
    this->test_ = Test::WAIT_POWERLINK;
    this->test_deadline_ = now + TEST_STEP_MS;
  }
#endif
}

uint16_t Integration::dump_cloud_bits() const {
  uint16_t bits = 0;
  const vcore::CloudFlags &f = this->cloud_.flags;  // booleans only: never f.download_code
  if (this->cloud_started_)
    bits |= kDumpCloudOn;
  if (this->cloud_started_ && visonic_generated::ENCRYPTION_KEY_BYTES != 0)
    bits |= kDumpCloudDc09;
  if (f.allow_arm)
    bits |= kDumpCloudArm;
  if (f.allow_write)
    bits |= kDumpCloudWrite;
  if (f.allow_download)
    bits |= kDumpCloudDownload;
  if (f.allow_images)
    bits |= kDumpCloudImages;
  if (f.allow_code_reads)
    bits |= kDumpCloudCodeReads;
  if (f.allow_mute)
    bits |= kDumpCloudMute;
  if (f.dry_run)
    bits |= kDumpCloudDryRun;
  return bits;
}

#ifdef USE_VISONIC_HA
void Integration::attach_surface(HaSurface *ha) {
  if (ha == nullptr)
    return;
  ha->set_dump_core(&core_.link(), &core_.cfg(), &this->side_, this->dump_cloud_bits());
  ha->set_capture_files(&this->side_.shelf());
  if (!this->config_on_)
    return;
  ha->set_config_engine(&this->engine_);
  // The entities scope reads the settings of the YAML's config entities. Without them the
  // "Refresh panel config" button read nothing, and the entities showed a state only after a
  // get, a set or a panel refresh. The engine's own refresh (auto_refresh) stays off.
  vcore::CfgOptions options = core_.cfg().options();
  options.entity_count = ha->config_keys(this->cfg_keys_, VISONIC_HA_CONFIG_ENTITIES);
  options.entity_keys = this->cfg_keys_;
  core_.cfg().configure(options);
}
#endif

void Integration::after_tick(vcore::ms_t now) {
#ifdef USE_VISONIC_HA
  if (this->config_on_)
    this->engine_.tick(now);
#endif
  this->test_step_(now);
}

void Integration::command_done_(void *self, vcore::Ticket, vcore::Outcome outcome) {
  static_cast<Integration *>(self)->outcome_ = static_cast<int>(outcome);
}

void Integration::test_step_(vcore::ms_t now) {
  if (this->test_ == Test::OFF || this->test_ == Test::DONE)
    return;
  const vcore::PanelState &st = core_.link().state;
  vcore::DecodedPanelModel &model = core_.link().model;
  if (now > this->test_deadline_) {
    ESP_LOGE(TAG, "integration test: FAIL at step %u", (unsigned) this->test_);
    std::printf("integration test: FAIL at step %u\n", (unsigned) this->test_);
    this->test_ = Test::DONE;
    return;
  }
  const auto submit = [&](vcore::Command command) {
    vcore::CommandRequest r;
    r.origin = vcore::Origin::kHaAction;  // S7: the origin of the entry point Home Assistant uses
    r.command = command;
    vcore::Outcome refused = vcore::Outcome::kOk;
    this->outcome_ = -1;
    const vcore::Ticket t = model.submit(r, vcore::CommandDone{&Integration::command_done_, this}, &refused);
    std::printf("integration test: Home Assistant %s submitted: %s\n", command == vcore::Command::kDisarm ? "disarm" : "arm away",
                t != 0 ? "ticket" : "refused");
    return t != 0;
  };
  switch (this->test_) {
    case Test::WAIT_POWERLINK:
      if (st.mode() == vcore::MasterMode::kPowerlink && core_.link().master.startup_success() &&
          st.status() == vcore::PartitionStatus::kDisarmed) {
        std::printf("integration test: PowerLink reached\n");
        this->test_ = Test::WAIT_CLOUD;
        this->test_deadline_ = now + 2 * TEST_STEP_MS;
      }
      break;
    case Test::WAIT_CLOUD: {
      // The cloud's part first: without a capture, its first session ends with the hang-up
      // and a redial (the strict profile); with one, the capture is posted and offered.
      const vcore::CloudLink::Stats &ls = this->side_.uplink().link().stats();
      const vcore::CloudSide::Stats &cs = this->side_.stats();
      const auto &js = this->side_.uplink().jobs().stats();
      bool done = false;
      if (this->test_capture_) {
        done = cs.cloud_captures >= 1 && cs.captures_done >= 1 && cs.posted >= 2 && js.posts_ok >= cs.posted && cs.offered >= cs.posted &&
               !core_.link().decoder.image_active() && !core_.link().master.ack_held();
        if (done)
          std::printf("integration test: cloud capture streamed (cloud captures %u, files kept %u, offered to Home Assistant %u, "
                      "posted %u, posts ok %u, resends %u, paced %u)\n",
                      (unsigned) cs.cloud_captures, (unsigned) cs.files, (unsigned) cs.offered, (unsigned) cs.posted,
                      (unsigned) js.posts_ok, (unsigned) cs.duplicates, (unsigned) cs.paced);
      } else {
        done = ls.hangups >= 1 && ls.sessions >= 2 && this->side_.uplink().link().up();
        if (done)
          std::printf("integration test: cloud session done (sessions %u, hang-ups %u)\n", (unsigned) ls.sessions, (unsigned) ls.hangups);
      }
      if (done) {
        this->test_ = Test::HA_ARM;
        this->test_deadline_ = now + TEST_STEP_MS;
      }
      break;
    }
    case Test::HA_ARM:
      // Wait for the cloud's own arm and disarm to be over (a quiet, disarmed panel), then arm.
      if (st.status() == vcore::PartitionStatus::kDisarmed && !core_.link().line.session_held()) {
        if (submit(vcore::Command::kArmAway)) {
          this->test_ = Test::WAIT_ARMED;
          this->test_deadline_ = now + TEST_STEP_MS;
        }
      }
      break;
    case Test::WAIT_ARMED:
      if (st.status() == vcore::PartitionStatus::kArmedAway || st.status() == vcore::PartitionStatus::kArmingAway) {
        std::printf("integration test: the panel reads %s after the Home Assistant arm (outcome %d)\n",
                    vcore::partition_status_name(st.status()), this->outcome_);
        this->test_ = Test::HA_DISARM;
      }
      break;
    case Test::HA_DISARM:
      if (submit(vcore::Command::kDisarm)) {
        this->test_ = Test::WAIT_DISARMED;
        this->test_deadline_ = now + TEST_STEP_MS;
      }
      break;
    case Test::WAIT_DISARMED:
      if (st.status() == vcore::PartitionStatus::kDisarmed) {
        std::printf("integration test: disarmed by Home Assistant (outcome %d)\n", this->outcome_);
        std::printf("integration test: PASS\n");
        this->test_ = Test::DONE;
      }
      break;
    case Test::OFF:
    case Test::DONE:
      break;
  }
}

void Integration::dump_config() {
  ESP_LOGCONFIG(TAG, "  Cloud: %s; config engine: %s", this->cloud_started_ ? "on" : "off", this->config_on_ ? "on" : "off");
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_MASTER
