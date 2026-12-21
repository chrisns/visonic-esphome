// fixh: the config-ha review's findings on the surface (the firmware's config-ha review F5
// and F8), each made a test.

#include "rig.h"

using namespace ha6;
using vcore::PanelWord;

namespace {
constexpr const char *kToken = "dummy-capture-token-0123456789";
}  // namespace

// F5: a server that streams from its own thread hands the end of a request back to the loop
// (va_ha_http_esp32.cpp). When that hand-over times out the end never arrives. The next
// client is refused while the pin lasts, and taken once the pin and its slack have passed:
// one lost hand-over no longer answers 503 until a reboot. A late end does nothing.
VT_TEST(r2h_a_lost_end_does_not_wedge_the_capture_endpoint) {
  FakePanel panel;
  CaptureEndpoint endpoint;
  endpoint.configure(kToken, &panel);
  panel.tick(1000);
  panel.come_up(PanelWord::kDisarmed, false);
  panel.start_capture(4, 1, vcore::CaptureOrigin::kHa);
  panel.tick(1500);
  vcore::CaptureFile file{};
  VT_CHECK(panel.list(&file, 1) == 1);
  char path[40];
  std::snprintf(path, sizeof(path), "/capture/%08x/1", static_cast<unsigned>(file.capture_id));
  VT_CHECK(endpoint.accept(2000));
  VT_CHECK(endpoint.decide("GET", path, kToken, std::strlen(kToken), 2000).status == 200);
  // The streaming thread sent the bytes; its finish never reached the loop.
  VT_CHECK(!endpoint.accept(2000 + kCaptureServePinMs));
  VT_CHECK(!endpoint.accept(2000 + kCaptureServePinMs + kCaptureEndSlackMs - 1));
  VT_CHECK(endpoint.accept(2000 + kCaptureServePinMs + kCaptureEndSlackMs));
  VT_CHECK(endpoint.decide("GET", path, kToken, std::strlen(kToken), 11000).status == 200);
  endpoint.finish(true, 11100);
  VT_CHECK(!endpoint.busy() && endpoint.stats().served == 1);
  endpoint.finish(true, 11200);  // a finish with nothing in hand does nothing
  VT_CHECK(!endpoint.busy() && endpoint.stats().served == 1);
  // A client that never sends its request line is ended the same way.
  VT_CHECK(endpoint.accept(20000));
  VT_CHECK(!endpoint.accept(20000 + kCaptureRequestReadMs));
  VT_CHECK(endpoint.accept(20000 + kCaptureRequestReadMs + kCaptureEndSlackMs));
  endpoint.end(30000);
}

// F8: Restart needed is raised by an enrol or a zone remove that changed the panel, not by a
// call that was refused before it became a job.
VT_TEST(r2h_restart_needed_waits_for_a_job_that_changed_the_zone_list) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_enrol = true;
  rig.boot_disarmed();
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kRestartNeeded)] == 1);
  // The job table is full: the enrol and the remove are refused queue_full.
  rig.panel.set_job_ms(60000);
  for (int n = 0; n < 4; n++) {
    char key[16];
    std::snprintf(key, sizeof(key), "KEY_%d", n);
    rig.surface.act_set_setting(70 + static_cast<uint32_t>(n), false, key, "1", rig.now);
  }
  rig.surface.act_enrol_start(81, true, 12, "123-4567", "Perimeter", "Hall", "off", "", rig.now);
  rig.surface.act_remove_start(82, true, "zone", 3, rig.now);
  rig.run(200);
  VT_CHECK(rig.rec.response(81) != nullptr && !rig.rec.response(81)->ok);
  VT_CHECK(rig.rec.response(82) != nullptr && !rig.rec.response(82)->ok);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kRestartNeeded)] == 1);
  // A keyfob removed: the zone list is the same.
  Rig keyfob;
  keyfob.options.config_enabled = true;
  keyfob.options.config_allow_enrol = true;
  keyfob.boot_disarmed();
  keyfob.surface.act_remove_start(83, true, "keyfob", 2, keyfob.now);
  keyfob.run(1000);
  VT_CHECK(keyfob.rec.response(83) != nullptr && keyfob.rec.response(83)->ok);
  VT_CHECK(keyfob.rec.binaries[static_cast<size_t>(Ent::kRestartNeeded)] == 1);
  // An enrol that went in.
  keyfob.surface.act_enrol_start(84, true, 12, "123-4567", "Perimeter", "Hall", "off", "", keyfob.now);
  keyfob.run(1000);
  VT_CHECK(keyfob.rec.response(84) != nullptr && keyfob.rec.response(84)->ok);
  VT_CHECK(keyfob.rec.binaries[static_cast<size_t>(Ent::kRestartNeeded)] == 2);
}

// F10: the mark of an interrupted job stays until a later write job on the same target ends
// (ha-surface.md 7.5), not until any write job ends.
VT_TEST(r2h_the_interrupted_mark_stays_until_a_job_on_its_target_ends) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_enrol = true;
  rig.options.config_allow_write = true;
  rig.boot_disarmed();
  rig.panel.set_job_ms(60000);
  rig.surface.act_enrol_start(81, true, 12, "123-4567", "Perimeter", "Hall", "off", "", rig.now);
  rig.run(100);
  Rig after;
  after.store.items = rig.store.items;
  after.options.config_enabled = true;
  after.options.config_allow_enrol = true;
  after.options.config_allow_write = true;
  after.start();
  after.panel_zones();
  after.panel.come_up(PanelWord::kDisarmed, true);
  after.run(50);
  after.surface.act_set_setting(82, false, "EE_KP_BEEPS_VOL_LEVEL", "1", after.now);
  after.run(1000);
  after.surface.act_status(83, after.now);
  VT_CHECK(after.rec.response(83)->json.find("\"interrupted\":{\"op\":\"enrol_start\"") != std::string::npos);
  after.surface.act_enrol_start(84, true, 12, "123-4567", "Perimeter", "Hall", "off", "", after.now);
  after.run(1000);
  after.surface.act_status(85, after.now);
  VT_CHECK(after.rec.response(85)->json.find("\"interrupted\"") == std::string::npos);
}

// F10: the config selects' option labels come from the map the engine writes through. With
// an engine on another baked map, a select shows that map's options, not map 0's.
namespace {
class OtherMapEngine final : public ConfigEngine {
 public:
  explicit OtherMapEngine(FakePanel &panel) : panel_(panel) {}
  bool start(uint32_t id, const JobRequest &request, JobTable &table) override { return panel_.start(id, request, table); }
  void cancel(uint32_t id) override { panel_.cancel(id); }
  uint8_t progress(uint32_t id) const override { return panel_.progress(id); }
  vcore::Result<vcore::PanelMap> panel_map() const override { return vcore::PanelMap::find(7, 5); }
  bool known_value(uint16_t id, uint64_t *value) const override { return panel_.known_value(id, value); }

 private:
  FakePanel &panel_;
};
const ConfigEntityDef kZoneType[] = {{"EE_ZONE_TYPE+0", false}};
}  // namespace

VT_TEST(r2h_config_select_labels_come_from_the_engines_map) {
  const vcore::Result<vcore::PanelMap> other = vcore::PanelMap::find(7, 5);
  const vcore::Result<vcore::PanelMap> first = vcore::PanelMap::at(0);
  VT_CHECK(other.ok() && first.ok());
  const unsigned other_count = vcore::map_option_count(other.value.by_key("EE_ZONE_TYPE+0").value);
  VT_CHECK(other_count != vcore::map_option_count(first.value.by_key("EE_ZONE_TYPE+0").value));
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_write = true;
  rig.options.config_entities = kZoneType;
  rig.options.config_entity_count = 1;
  OtherMapEngine engine(rig.panel);
  rig.store_table();
  rig.panel_zones();
  rig.surface.set_capture_files(&rig.panel);
  rig.surface.set_config_engine(&engine);
  rig.surface.configure(rig.options);
  rig.panel.tick(rig.now);
  rig.surface.setup(rig.now, 0x1234u);
  VT_CHECK(rig.rec.option_counts[0] == other_count);
}
