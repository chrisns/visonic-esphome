"""The migration tool against a made-up registry that has both shapes of the trigger: the
event entity of the current integration and the binary sensor of older releases. Every
name and id in it is invented."""

from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import migrate  # noqa: E402

DEVICES = [{"id": "dev3", "area_id": "area_a", "name_by_user": "Front door"}, {"id": "dev4", "area_id": "area_b"}]
ENTITIES = [
    {"entity_id": "alarm_control_panel.visonic_alarm", "unique_id": "visonic_alarm_main_panel", "platform": "visonic",
     "labels": ["critical"]},
    {"entity_id": "alarm_control_panel.visonic_alarm_keypad", "unique_id": "visonic_alarm_keypad_main_panel_keypad",
     "platform": "visonic"},
    {"entity_id": "binary_sensor.zone_01_front_zone", "unique_id": "visonic_z03_status", "platform": "visonic",
     "device_id": "dev3", "options": {"conversation": {"should_expose": True}}},
    {"entity_id": "binary_sensor.zone_01_front_battery", "unique_id": "visonic_z03_battery", "platform": "visonic",
     "device_id": "dev3", "labels": ["battery_powered"]},
    {"entity_id": "binary_sensor.zone_01_front_missing", "unique_id": "visonic_z03_missing", "platform": "visonic"},
    {"entity_id": "select.zone_01_front_arm_mode", "unique_id": "visonic_z03_select", "platform": "visonic",
     "device_id": "dev3"},
    {"entity_id": "event.zone_04_motion_trigger", "unique_id": "visonic_z04_trigger", "platform": "visonic",
     "device_id": "dev4"},
    {"entity_id": "binary_sensor.zone_05_window_contact", "unique_id": "visonic_z05_contact", "platform": "visonic"},
    {"entity_id": "binary_sensor.zone_05_window_shock", "unique_id": "visonic_z05_shock", "platform": "visonic"},
    {"entity_id": "binary_sensor.zone_05_window_tamper", "unique_id": "visonic_z05_tamper", "platform": "visonic"},
    {"entity_id": "binary_sensor.visonic_alarm_image_download_active",
     "unique_id": "visonic_alarm_image_download_active", "platform": "visonic"},
    {"entity_id": "light.other", "unique_id": "x", "platform": "hue"},
]


def run(*extra: str) -> tuple[int, dict, str]:
    with tempfile.TemporaryDirectory() as tmp:
        reg = Path(tmp) / "ents.json"
        dev = Path(tmp) / "devs.json"
        reg.write_text(json.dumps(ENTITIES))
        dev.write_text(json.dumps(DEVICES))
        out = Path(tmp) / "out"
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = migrate.main(["dry-run", "--registry", str(reg), "--devices", str(dev), "--fn", "visonic",
                                 "--out", str(out), *extra])
        return code, json.loads((out / "plan.json").read_text()), buffer.getvalue()


class Mapping(unittest.TestCase):
    def test_each_old_entity_finds_its_successor(self):
        code, plan, printed = run("--tamper")
        self.assertEqual(code, 0)
        rows = {r["old_unique_id"]: r for r in plan["rows"]}
        self.assertEqual(rows["visonic_alarm_main_panel"]["default_id"], "alarm_control_panel.visonic_alarm")
        self.assertEqual(rows["visonic_alarm_main_panel"]["fate"], "kept")
        self.assertEqual(rows["visonic_alarm_keypad_main_panel_keypad"]["fate"], "lost")
        self.assertEqual(rows["visonic_z03_status"]["default_id"], "binary_sensor.visonic_zone_03")
        self.assertEqual(rows["visonic_z03_battery"]["default_id"], "binary_sensor.visonic_zone_03_battery_low")
        self.assertEqual(rows["visonic_z03_missing"]["fate"], "lost")
        # Today's event entity keeps its id. The old binary shock changes domain.
        self.assertEqual(rows["visonic_z04_trigger"]["fate"], "kept")
        self.assertEqual(rows["visonic_z04_trigger"]["default_id"], "event.visonic_zone_04_trigger")
        self.assertEqual(rows["visonic_z05_shock"]["fate"], "domain")
        # The bypass select becomes a switch, under an id of its own.
        self.assertEqual(rows["visonic_z03_select"]["fate"], "domain")
        self.assertEqual(rows["visonic_z03_select"]["new_entity_id"], "switch.zone_01_front_bypass")
        self.assertEqual(rows["visonic_z05_tamper"]["fate"], "kept")
        self.assertEqual(rows["visonic_alarm_image_download_active"]["default_id"], "binary_sensor.visonic_capture_active")
        self.assertNotIn("x", rows)
        # The dry run prints counts only: no id, no name, no area of the export.
        for private in ("area_a", "zone_01_front", "test_room", "area_b", "Front door"):
            self.assertNotIn(private, printed)

    def test_tamper_is_lost_when_not_built(self):
        _code, plan, _printed = run()
        rows = {r["old_unique_id"]: r for r in plan["rows"]}
        self.assertEqual(rows["visonic_z05_tamper"]["fate"], "lost")

    def test_settings_are_carried(self):
        _code, plan, _printed = run()
        carry = {r["old_unique_id"]: r.get("carry", {}) for r in plan["rows"]}
        self.assertEqual(carry["visonic_z03_status"]["area_id"], "area_a")  # from the zone's device
        self.assertEqual(carry["visonic_z03_status"]["name"], "Front door")
        self.assertTrue(carry["visonic_z03_status"]["should_expose"])
        self.assertEqual(carry["visonic_z03_battery"]["labels"], ["battery_powered"])
        self.assertNotIn("name", carry["visonic_z03_battery"])  # keeps its "battery low" suffix
        self.assertEqual(carry["visonic_alarm_main_panel"]["labels"], ["critical"])


class TwoStepRename(unittest.TestCase):
    def test_step_b_renames_the_new_entity_to_the_old_id_and_reverse_undoes_it(self):
        _code, plan, _printed = run()
        by_old = {c["new_entity_id"]: c for c in plan["step_b"]}
        status = by_old["binary_sensor.zone_01_front_zone"]
        self.assertEqual(status["entity_id"], "binary_sensor.visonic_zone_03")
        self.assertEqual(status["area_id"], "area_a")
        self.assertEqual(status["options_domain"], "conversation")
        for forward, back in zip(plan["step_b"], plan["reverse"]):
            self.assertEqual(forward["entity_id"], back["new_entity_id"])
            self.assertEqual(forward["new_entity_id"], back["entity_id"])
        self.assertEqual(migrate.check(plan), [])
        self.assertTrue(plan["order"][1].startswith("step A"))

    def test_status_and_contact_of_one_zone_do_not_both_take_the_successor(self):
        entities = ENTITIES + [{"entity_id": "binary_sensor.dup_zone", "unique_id": "visonic_z05_status",
                                "platform": "visonic"}]  # fmt: skip
        args = migrate.argparse.Namespace(fn="visonic", mac="0", tamper=False, trigger_pulse=False)
        plan = migrate.plan(entities, DEVICES, args)
        self.assertEqual(migrate.check(plan), [])
        targets = [c["entity_id"] for c in plan["step_b"]]
        self.assertEqual(len(targets), len(set(targets)))

    def test_a_bad_plan_is_refused(self):
        _code, plan, _printed = run()
        plan["reverse"][0]["new_entity_id"] = "binary_sensor.elsewhere"
        self.assertIn("the reverse script does not undo step B", migrate.check(plan))


if __name__ == "__main__":
    unittest.main()
