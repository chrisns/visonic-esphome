// Per-device sensor settings as config entities (docs/sensor-settings.md): a zone entity's
// key is "zone:<n>:<alias>". It shows a state only once the value was read back and only
// when the zone's device has the setting; a write to a device without it is not_applicable.

#include "rig.h"
#include "vh_cfg_engine.h"

using namespace ha6;

namespace {
const ConfigEntityDef kZoneEntities[] = {
    {"zone:5:reed_switch", true},
    {"zone:5:shock_sensitivity", false},
    {"zone:2:reed_switch", true},
    {"zone:9:motion_sensitivity", false},
};

void zone_rig(Rig &rig, bool allow_write) {
  rig.options.config_enabled = true;
  rig.options.config_allow_write = allow_write;
  rig.options.config_entities = kZoneEntities;
  rig.options.config_entity_count = 4;
  rig.panel.set_zone_class(5, 52);  // shock with contact
  rig.panel.set_zone_class(2, 41);  // plain contact: no reed setting
  // zone 9: class not known
}
}  // namespace

VT_TEST(zone_entities_publish_only_read_back_values_that_apply) {
  Rig rig;
  zone_rig(rig, true);
  rig.boot_disarmed();
  // Labels at boot from the map: shock sensitivity 1 to 19, PIR HIGH or LOW.
  VT_CHECK(rig.rec.option_counts[1] == 19);
  VT_CHECK(rig.rec.option_counts[3] == 2);
  // Nothing read yet: every entity is unknown.
  VT_CHECK(rig.rec.switches[0] == -1 && rig.rec.selects[1] == -1 && rig.rec.switches[2] == -1 &&
           rig.rec.selects[3] == -1);
  rig.surface.config_switch(0, false, rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.switches[0] == 0);
  rig.surface.config_select(1, 11, rig.now);  // the 12th option: threshold 12
  rig.run(2000);
  VT_CHECK(rig.rec.selects[1] == 11);
  // A plain contact has no reed setting: the write is refused, the entity stays unknown.
  rig.surface.config_switch(2, true, rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.switches[2] == -1);
  rig.surface.act_set_setting(71, true, "zone:2:reed_switch", "1", rig.now);
  rig.run(2000);
  const Recorder::Response *answer = rig.rec.response(71);
  VT_CHECK(answer != nullptr && !answer->ok && answer->error.rfind("not_applicable: ", 0) == 0);
  // A class not known yet: a write by name is not_ready, and the entity stays unknown.
  rig.surface.act_set_setting(72, true, "zone:9:motion_sensitivity", "1", rig.now);
  rig.run(2000);
  answer = rig.rec.response(72);
  VT_CHECK(answer != nullptr && !answer->ok && answer->error.rfind("not_ready: ", 0) == 0);
  VT_CHECK(rig.rec.selects[3] == -1);
  // Once the class is known, the same value read back is shown.
  rig.panel.set_zone_class(9, 1);
  rig.surface.act_set_setting(73, true, "zone:9:motion_sensitivity", "2", rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.selects[3] == 0);  // the map lists LOW sensitive (2) first
}

VT_TEST(zone_entities_need_the_write_flag) {
  Rig rig;
  zone_rig(rig, false);
  rig.boot_disarmed();
  rig.surface.config_switch(0, true, rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.switches[0] == -1);
  VT_CHECK(rig.rec.everything().find("gate_off") != std::string::npos);
}

VT_TEST(not_applicable_has_its_text) {
  VT_CHECK(std::string(error_code_text(ErrorCode::kNotApplicable)) == "not_applicable");
  VT_CHECK(std::string(error_message(ErrorCode::kNotApplicable)).rfind("not_applicable: ", 0) == 0);
  VT_CHECK(error_of(vcore::CfgCode::kNotApplicable) == ErrorCode::kNotApplicable);
}

// A contact with an aux input keeps at least one input: with the wired input disabled, the
// reed switch may not go off (no_input), and the entity keeps its value.
VT_TEST(zone_entities_contact_keeps_an_input) {
  static const ConfigEntityDef kContact[] = {
      {"zone:6:reed_switch", true},
      {"zone:6:aux_input", false},
      {"zone:4:pir_sensitivity", false},
  };
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_write = true;
  rig.options.config_entities = kContact;
  rig.options.config_entity_count = 3;
  rig.panel.set_zone_class(6, 42);  // contact with aux input
  rig.panel.set_zone_class(4, 8);   // a PIR with the PIR sensitivity setting
  rig.boot_disarmed();
  // PIR sensitivity: LOW, HIGH, One Region.
  VT_CHECK(rig.rec.option_counts[2] == 3);
  rig.surface.config_switch(0, true, rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.switches[0] == 1);
  rig.surface.act_set_setting(81, true, "zone:6:aux_input", "0", rig.now);
  rig.run(2000);
  const Recorder::Response *answer = rig.rec.response(81);
  VT_CHECK(answer != nullptr && answer->ok);
  rig.surface.act_set_setting(82, true, "zone:6:reed_switch", "0", rig.now);
  rig.run(2000);
  answer = rig.rec.response(82);
  VT_CHECK(answer != nullptr && !answer->ok && answer->error.rfind("no_input: ", 0) == 0);
  VT_CHECK(rig.rec.switches[0] == 1);
  rig.surface.act_set_setting(83, true, "zone:4:pir_sensitivity", "3", rig.now);
  rig.run(2000);
  answer = rig.rec.response(83);
  VT_CHECK(answer != nullptr && answer->ok);
}

VT_TEST(no_input_has_its_text) {
  VT_CHECK(std::string(error_code_text(ErrorCode::kNoInput)) == "no_input");
  VT_CHECK(std::string(error_message(ErrorCode::kNoInput)).rfind("no_input: ", 0) == 0);
  VT_CHECK(error_of(vcore::CfgCode::kNoInput) == ErrorCode::kNoInput);
}

// The partition gate (safety-gates.md S3): a write-class config operation on a panel that
// reports more than one partition in use answers `partitions`, with its sentence.
VT_TEST(partitions_has_its_text) {
  VT_CHECK(std::string(error_code_text(ErrorCode::kPartitions)) == "partitions");
  VT_CHECK(std::string(error_message(ErrorCode::kPartitions)) ==
           "partitions: partitions are enabled: panel config, enrol and remove need a single-partition panel");
  VT_CHECK(error_of(vcore::CfgCode::kPartitions) == ErrorCode::kPartitions);
}
