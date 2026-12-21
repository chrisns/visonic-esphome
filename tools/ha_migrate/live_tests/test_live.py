"""The live migration tool (tools/ha_migrate/live.py) against the fake Home Assistant on 127.0.0.1.

The fixture is a made-up registry export (two lists of entity_id, unique_id, name, id) and the cases that matter in it: status and contact zones, the event
trigger, battery and trouble siblings, a tamper with no successor, the image, select and
request_image entities that change domain, panel-level entities whose new ids must stay, and the
alarm panel. Every name, id and MAC in it is invented.
"""

from __future__ import annotations

import contextlib
import copy
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))

import live  # noqa: E402
from fake_hass import ALARM_DEVICE, TOKEN, FakeHass  # noqa: E402

MAC = "AA:BB:CC:00:00:01"
ZONES = {"01": "status", "02": "trigger_only", "03": "contact", "04": "status"}


def old(entity_id, unique_id, name=None, n=[0], **extra):
    n[0] += 1
    return {"entity_id": entity_id, "unique_id": unique_id, "name": name, "id": f"old{n[0]:04d}", **extra}


def new(entity_id, name, n=[0]):
    n[0] += 1
    domain = entity_id.split(".")[0]
    kind = "text_sensor" if domain == "sensor" and name in ("Cloud state",) else domain
    return {"entity_id": entity_id, "unique_id": f"{MAC}/0/{kind}/{name}", "name": name, "id": f"new{n[0]:04d}"}


def snapshot() -> dict:
    olds = [
        old("alarm_control_panel.visonic_alarm_old", "visonic_alarm_main_panel", ""),
        old("binary_sensor.visonic_alarm_image_download_active", "visonic_alarm_image_download_active"),
        old("binary_sensor.visonic_alarm_trouble", "visonic_alarm_problem", "Trouble"),
        old("binary_sensor.visonic_alarm_connection", "visonic_alarm_connection", "Connection"),
        old("binary_sensor.visonic_kf01_battery", "visonic_kf01_battery", "Battery"),
        old("switch.visonic_pgm_2", "visonic_pgm_switch"),
        old("select.visonic_alarm_chime_volume", "visonic_alarm_cfg_chime_volume"),
        old("select.visonic_alarm_cfg_exit_delay", "visonic_alarm_cfg_exit_delay"),
        old("binary_sensor.zone_01_front_zone", "visonic_z01_status", labels=["doors"], area_id="area_a"),
        old("binary_sensor.zone_01_front_battery", "visonic_z01_battery", "Battery"),
        old("binary_sensor.zone_01_front_problem", "visonic_z01_problem", "Problem"),
        old("binary_sensor.zone_01_front_tamper", "visonic_z01_tamper", "Tamper"),
        old("select.zone_01_front_arm_mode", "visonic_z01_select"),
        old("sensor.zone_01_front_zone_type", "visonic_z01_cfg_zone_type"),
        old("event.zone_04_motion_trigger", "visonic_z02_trigger", "Trigger", device_id="olddev02"),
        old("binary_sensor.zone_04_motion_battery", "visonic_z02_battery", "Battery", device_id="olddev02"),
        old("image.zone_04_motion_image", "visonic_z02_sensor_image"),
        old("button.zone_04_motion_request_image", "visonic_z02_request_image"),
        old("binary_sensor.zone_02_window_contact", "visonic_z03_contact"),
        old("event.zone_02_window_trigger", "visonic_z03_trigger", "Trigger"),
        old("binary_sensor.zone_02_window_battery", "visonic_z03_battery", "Battery"),
        old("binary_sensor.zone_03_side_zone", "visonic_z04_status"),
        old("binary_sensor.gone_zone", "visonic_z09_status"),  # a zone the firmware does not have
    ]
    news = [new("alarm_control_panel.visonic_alarm", "Alarm"),
            new("binary_sensor.visonic_capture_active", "Capture active"),
            new("binary_sensor.visonic_panel_trouble", "Panel trouble"),
            new("binary_sensor.visonic_panel_link", "Panel link"),
            new("sensor.visonic_cloud_state", "Cloud state")]
    for nn in ZONES:
        news += [new(f"binary_sensor.visonic_zone_{nn}", f"Zone {nn}"),
                 new(f"binary_sensor.visonic_zone_{nn}_battery_low", f"Zone {nn} battery low"),
                 new(f"binary_sensor.visonic_zone_{nn}_trouble", f"Zone {nn} trouble"),
                 new(f"event.visonic_zone_{nn}_trigger", f"Zone {nn} trigger"),
                 new(f"switch.visonic_zone_{nn}_bypass", f"Zone {nn} bypass")]
    return {"old_visonic_platform": olds, "new_esphome_alarm_device": news}


def fill(world) -> None:
    world.devices.append({"id": "olddev02", "area_id": "area_b", "name": "PIR", "name_by_user": None})
    world.automations["1001"] = {"id": "1001", "alias": "Front door opened",
                                 "triggers": [{"trigger": "state", "entity_id": "binary_sensor.zone_01_front_zone",
                                               "to": "on", "not_from": ["unknown", "unavailable"]}],
                                 "actions": [{"action": "notify.notify", "data": {"message": "open"}}]}
    world.automations["1002"] = {"id": "1002", "alias": "Battery report",
                                 "triggers": [{"trigger": "time", "at": "09:00:00"}],
                                 "actions": [{"action": "notify.notify", "data": {"message":
                                     "{{ integration_entities('visonic') | select('search', 'battery') | list }}"}}]}
    world.scripts["alarm_list"] = {"alias": "List", "sequence": [{"variables": {"all":
                                   "{{ integration_entities(\"visonic\") | list }}"}}]}
    world.dashboards[None] = {"views": [{"cards": [{"type": "markdown",
                              "content": "{% for e in integration_entities('visonic') %}{{ e }}{% endfor %}"}]}]}
    world.dashboards["alarm-dash"] = {"views": [{"cards": [{"type": "entities", "entities": ["sensor.x"]}]}]}


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.token = self.dir / "token"
        self.token.write_text(TOKEN + "\n")
        self.fake = FakeHass(snapshot())
        fill(self.fake.world)
        self.fake.__enter__()
        self.world = self.fake.world

    def tearDown(self):
        self.fake.__exit__(None, None, None)
        self.tmp.cleanup()

    def run_tool(self, *args) -> tuple[int, str]:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = live.main(["--url", self.fake.url, "--token-file", str(self.token), "--settle", "0", *args])
        return code, out.getvalue()

    def updates(self) -> list[dict]:
        return [m for m in self.world.messages if m["type"] in ("config/entity_registry/update", "lovelace/config/save")]

    def posts(self) -> list:
        return [r for r in self.world.requests if r[0] == "POST"]

    def snapshot_world(self) -> dict:
        reg = sorted(({k: v for k, v in e.items() if k != "modified_at"} for e in self.world.entities.values()),
                     key=lambda e: e["id"])
        return {"registry": reg, "automations": copy.deepcopy(self.world.automations),
                "scripts": copy.deepcopy(self.world.scripts), "dashboards": copy.deepcopy(self.world.dashboards),
                "states": sorted(self.world.states)}

    def owner(self, entity_id: str) -> str:
        entry = self.world.find(entity_id)
        return entry["platform"] if entry else None


class DryRun(Base):
    def test_dry_run_sends_no_change(self):
        refs = self.dir / "refs.txt"
        refs.write_text("  3 binary_sensor.zone_01_front_zone\n  2 image.zone_04_motion_image\n"
                        "  1 binary_sensor.visonic_alarm_image_download_active\n  1 light.test_room\n")
        code, printed = self.run_tool("--refs", str(refs))
        self.assertEqual(code, 0, printed)
        self.assertEqual(self.updates(), [])
        self.assertEqual(self.posts(), [])
        self.assertIn("DRY RUN", printed)
        self.assertIn("swap      binary_sensor.zone_01_front_zone -> binary_sensor.zone_01_front_zone_old; "
                      "then binary_sensor.visonic_zone_01 -> binary_sensor.zone_01_front_zone", printed)
        self.assertIn("ref       binary_sensor.zone_01_front_zone: kept; becomes the firmware's "
                      "binary_sensor.visonic_zone_01", printed)
        self.assertIn("ref       image.zone_04_motion_image: no swap; camera.visonic_<camera name>", printed)
        self.assertIn("ref       binary_sensor.visonic_alarm_image_download_active: no swap; "
                      "binary_sensor.visonic_capture_active", printed)
        self.assertIn("ref       light.test_room: not an entity of the old integration", printed)
        self.assertIn("done      alarm_control_panel.visonic_alarm is already the firmware's entity", printed)
        self.assertIn("template  automation 1002: 1 x integration_entities('visonic')", printed)
        self.assertIn("template  script alarm_list", printed)
        self.assertIn("template  dashboard None", printed)
        self.assertIn("visonic_alarm_video_notify.yaml is superseded by ha-package/visonic_capture.yaml", printed)

    def test_the_mapping(self):
        entries = self.world.registry_list()
        result = live.plan(entries, self.world.devices, set(self.world.states), "visonic", None)
        pairs = {s["target"]: s["new_default"] for s in result["swaps"] if s["status"] == "todo"}
        self.assertEqual(pairs, {
            "binary_sensor.zone_01_front_zone": "binary_sensor.visonic_zone_01",
            "binary_sensor.zone_01_front_battery": "binary_sensor.visonic_zone_01_battery_low",
            "binary_sensor.zone_01_front_problem": "binary_sensor.visonic_zone_01_trouble",
            "event.zone_04_motion_trigger": "event.visonic_zone_02_trigger",
            "binary_sensor.zone_04_motion_battery": "binary_sensor.visonic_zone_02_battery_low",
            "binary_sensor.zone_02_window_contact": "binary_sensor.visonic_zone_03",
            "event.zone_02_window_trigger": "event.visonic_zone_03_trigger",
            "binary_sensor.zone_02_window_battery": "binary_sensor.visonic_zone_03_battery_low",
            "binary_sensor.zone_03_side_zone": "binary_sensor.visonic_zone_04",
        })
        other = {o["old"]: o["fate"] for o in result["other"]}
        self.assertTrue(other["binary_sensor.zone_01_front_tamper"].startswith("none: the build has no tamper"))
        self.assertTrue(other["select.zone_01_front_arm_mode"].startswith("switch.visonic_zone_01_bypass by hand"))
        self.assertIn("esphome.<node>_request_capture zone: 2", other["button.zone_04_motion_request_image"])
        self.assertTrue(other["binary_sensor.visonic_alarm_trouble"].startswith("binary_sensor.visonic_panel_trouble"))
        self.assertTrue(other["binary_sensor.visonic_alarm_connection"].startswith("binary_sensor.visonic_panel_link"))
        self.assertEqual(other["binary_sensor.gone_zone"], "none: the firmware has no 'Zone 09' binary_sensor")
        self.assertEqual(other["switch.visonic_pgm_2"], "none")
        self.assertTrue(other["binary_sensor.visonic_kf01_battery"].startswith("none: the firmware has no battery entity"))
        self.assertTrue(other["select.visonic_alarm_chime_volume"].startswith("select.visonic_chime_volume (by hand"))
        self.assertEqual(other["select.visonic_alarm_cfg_exit_delay"], "none (a panel or device setting of the integration)")
        self.assertEqual(other["sensor.zone_01_front_zone_type"], "none (a zone setting of the integration)")
        # The area comes from the old entity, or else from its device; never the old registry name.
        carry = {s["target"]: s["carry"] for s in result["swaps"] if s["status"] == "todo"}
        self.assertEqual(carry["binary_sensor.zone_01_front_zone"], {"area_id": "area_a", "labels": ["doors"]})
        self.assertEqual(carry["event.zone_04_motion_trigger"], {"area_id": "area_b"})
        self.assertEqual(carry["event.zone_02_window_trigger"], {})
        self.assertEqual(result["device_id"], ALARM_DEVICE)


class ApplyAndRollback(Base):
    def apply(self, name="journal.json", *extra) -> tuple[int, str, Path]:
        journal = self.dir / name
        code, printed = self.run_tool("--apply", "--journal", str(journal), *extra)
        return code, printed, journal

    def test_apply_moves_the_ids_and_rewrites_templates(self):
        code, printed, journal = self.apply()
        self.assertEqual(code, 0, printed)
        for target, uid in (("binary_sensor.zone_01_front_zone", f"{MAC}/0/binary_sensor/Zone 01"),
                            ("event.zone_04_motion_trigger", f"{MAC}/0/event/Zone 02 trigger"),
                            ("binary_sensor.zone_02_window_contact", f"{MAC}/0/binary_sensor/Zone 03")):
            self.assertEqual(self.world.find(target)["unique_id"], uid)
            self.assertEqual(self.owner(target + "_old"), "visonic")
            self.assertIn(target, self.world.states)  # the state moved with the entity
        self.assertIsNone(self.world.find("binary_sensor.visonic_zone_01"))
        self.assertEqual(self.world.find("binary_sensor.zone_01_front_zone")["area_id"], "area_a")
        self.assertEqual(self.world.find("binary_sensor.zone_01_front_zone")["labels"], ["doors"])
        # Panel-level ids the flight checks and the capture package name stay where they are.
        for kept in ("binary_sensor.visonic_capture_active", "binary_sensor.visonic_panel_link",
                     "alarm_control_panel.visonic_alarm", "switch.visonic_zone_01_bypass"):
            self.assertEqual(self.owner(kept), "esphome")
        # Never a domain change, never the alarm twice.
        for m in self.updates():
            if m["type"] == "config/entity_registry/update":
                self.assertEqual(m["entity_id"].split(".")[0], m["new_entity_id"].split(".")[0])
                self.assertNotIn("_old_old", m["new_entity_id"])
                self.assertNotIn("alarm_control_panel", m["entity_id"])
        message = self.world.automations["1002"]["actions"][0]["data"]["message"]
        self.assertEqual(message, f"{{{{ device_entities('{ALARM_DEVICE}') | select('search', 'battery') | list }}}}")
        self.assertIn(f'device_entities("{ALARM_DEVICE}")', self.world.scripts["alarm_list"]["sequence"][0]["variables"]["all"])
        self.assertIn(f"device_entities('{ALARM_DEVICE}')", self.world.dashboards[None]["views"][0]["cards"][0]["content"])
        self.assertEqual(self.world.automations["1001"]["triggers"][0]["entity_id"], "binary_sensor.zone_01_front_zone")
        steps = json.loads(journal.read_text())["steps"]
        self.assertEqual(sum(1 for s in steps if s["op"] == "rename"), 18)
        self.assertEqual([s["op"] for s in steps if s["op"] != "rename"],
                         ["pause", "automation", "script", "dashboard", "resume"])
        self.assertIn("rename    binary_sensor.zone_01_front_zone -> binary_sensor.zone_01_front_zone_old", printed)

    def test_automations_on_moved_ids_are_off_while_ids_move(self):
        # A rename gives the id a state with no old state: "to: on" with not_from would fire.
        self.world.yaml_automations["motion"] = ["event.zone_02_window_trigger"]
        self.world.yaml_automations["unrelated"] = ["light.test_room"]
        self.world.automations["1003"] = {"id": "1003", "alias": "Off already",
                                          "triggers": [{"trigger": "state", "entity_id": "binary_sensor.zone_03_side_zone"}]}
        self.world.automation_off.add("automation.a_1003")
        code, printed, journal = self.apply()
        self.assertEqual(code, 0, printed)
        events = self.world.events
        paused = ("automation.a_1001", "automation.yaml_motion")
        self.assertEqual(events[0], ("service", "turn_off", paused))
        self.assertEqual(events[-1], ("service", "turn_on", paused))
        self.assertTrue(all(e[0] == "rename" for e in events[1:-1]))
        self.assertEqual(len(events), 20)
        self.assertNotIn("automation.a_1001", self.world.automation_off)
        self.assertIn("automation.a_1003", self.world.automation_off)  # it was off: it stays off
        self.assertIn("pause     automation.yaml_motion", printed)
        # The rollback pauses them again around its renames.
        self.world.events.clear()
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 0, printed)
        self.assertEqual(self.world.events[0], ("service", "turn_off", paused))
        self.assertEqual(self.world.events[-1], ("service", "turn_on", paused))
        self.assertEqual(self.world.automation_off, {"automation.a_1003"})

    def test_a_failure_leaves_no_automation_off(self):
        self.world.fail_on.add("binary_sensor.zone_03_side_zone_old")
        self.world.automations["1004"] = {"id": "1004", "triggers": [{"trigger": "state",
                                                                      "entity_id": "binary_sensor.zone_03_side_zone"}]}
        code, printed, journal = self.apply()
        self.assertEqual(code, 1)
        self.assertEqual(self.world.automation_off, set())
        self.assertEqual(self.world.events[-1][:2], ("service", "turn_on"))

    def test_the_journal_holds_no_copy_of_any_config(self):
        code, printed, journal = self.apply()
        self.assertEqual(code, 0, printed)
        text = journal.read_text()
        for word in ("Battery report", "notify.notify", "integration_entities", "device_entities", "markdown"):
            self.assertNotIn(word, text)
        for step in json.loads(text)["steps"]:
            if step["op"] in ("automation", "script", "dashboard"):
                self.assertRegex(step["before"], r"^[0-9a-f]{16}$")
                self.assertRegex(step["after"], r"^[0-9a-f]{16}$")

    def test_a_lost_reply_is_still_undone(self):
        start = self.snapshot_world()
        self.world.lose_reply.add("binary_sensor.zone_02_window_contact")  # done by HA, reply lost
        code, printed, journal = self.apply()
        self.assertEqual(code, 1)
        self.assertEqual(self.owner("binary_sensor.zone_02_window_contact"), "esphome")
        self.world.lose_reply.clear()
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 0, printed)
        self.assertEqual(self.snapshot_world(), start)

    def test_a_rerun_after_a_stop_between_the_renames_finishes_it(self):
        start = self.snapshot_world()
        self.world.fail_on.add("binary_sensor.zone_02_window_contact")
        code, printed, first = self.apply("first.json")
        self.assertEqual(code, 1)
        self.world.fail_on.clear()
        code, printed, second = self.apply("second.json")
        self.assertEqual(code, 0, printed)
        self.assertIn("finish    binary_sensor.zone_02_window_contact is parked at binary_sensor.zone_02_window_contact_old "
                      "already; then binary_sensor.visonic_zone_03 -> binary_sensor.zone_02_window_contact", printed)
        self.assertNotIn("_old_old", json.dumps([m for m in self.world.messages]))
        self.assertEqual(self.world.find("binary_sensor.zone_02_window_contact")["unique_id"], f"{MAC}/0/binary_sensor/Zone 03")
        self.assertEqual(self.owner("binary_sensor.zone_02_window_contact_old"), "visonic")
        for journal in (second, first):
            code, printed = self.run_tool("--rollback", str(journal), "--apply")
            self.assertEqual(code, 0, printed)
        self.assertEqual(self.snapshot_world(), start)

    def test_a_half_swap_with_a_stray_state_at_the_freed_id_is_still_finished(self):
        # A state with no registry entry can sit at X for a moment (the removal task) or longer
        # (a restored state). It must not make the old entity look unswapped: that would park
        # X_old at X_old_old.
        self.world.fail_on.add("binary_sensor.zone_02_window_contact")
        code, printed, first = self.apply("first.json")
        self.assertEqual(code, 1)
        self.world.fail_on.clear()
        self.world.states["binary_sensor.zone_02_window_contact"] = {
            "entity_id": "binary_sensor.zone_02_window_contact", "state": "unavailable", "attributes": {}}
        code, printed = self.run_tool()
        self.assertNotIn("_old_old", printed)
        self.assertIn("finish    binary_sensor.zone_02_window_contact is parked at binary_sensor.zone_02_window_contact_old", printed)
        code, printed, second = self.apply("second.json")
        self.assertNotIn("_old_old", json.dumps(self.world.messages))
        self.assertEqual(code, 1, printed)  # the stray state holds X: stopped, not parked twice
        del self.world.states["binary_sensor.zone_02_window_contact"]
        code, printed, third = self.apply("third.json")
        self.assertEqual(code, 0, printed)
        self.assertEqual(self.world.find("binary_sensor.zone_02_window_contact")["unique_id"], f"{MAC}/0/binary_sensor/Zone 03")

    def test_a_freed_id_that_lingers_is_retried(self):
        start = self.snapshot_world()
        code, printed, journal = self.apply()
        self.assertEqual(code, 0, printed)
        self.world.linger = 1  # the firmware's state at X goes a moment after it is renamed off X
        code, printed = self.run_tool("--rollback", str(journal), "--apply", "--retries", "0")
        self.assertEqual(code, 1)  # without the retry the old entity cannot take X back
        self.assertIn("already registered", printed)
        self.world.lingering.clear()
        code, printed = self.run_tool("--rollback", str(journal), "--apply", "--retries", "2")
        self.assertEqual(code, 0, printed)
        self.assertEqual(self.snapshot_world(), start)

    def test_automations_left_off_by_a_killed_apply_are_turned_on(self):
        journal = self.dir / "killed.json"
        journal.write_text(json.dumps({"schema": 1, "kind": "visonic_ha_swap_journal", "device_id": ALARM_DEVICE,
                                       "steps": [{"op": "pause", "entities": ["automation.a_1001"]}]}))
        self.world.automation_off.add("automation.a_1001")
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 0, printed)
        self.assertIn("resume    automation.a_1001: left off by an apply that never finished", printed)
        self.assertEqual(self.world.automation_off, set())

    def test_a_killed_apply_resumes_its_automations_even_when_the_rollback_is_refused(self):
        journal = self.dir / "killed.json"
        journal.write_text(json.dumps({"schema": 1, "kind": "visonic_ha_swap_journal", "device_id": ALARM_DEVICE,
                                       "steps": [{"op": "pause", "entities": ["automation.a_1001"]}]}))
        self.world.automation_off.add("automation.a_1001")
        self.world.states["alarm_control_panel.visonic_alarm"]["state"] = "armed_away"
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 1, printed)
        self.assertIn("not disarmed", printed)
        self.assertEqual(self.world.automation_off, set())  # no id moves, so turning it on fires nothing
        self.assertEqual([m for m in self.updates()], [])

    def test_config_naming_a_firmware_id_that_moves_is_warned(self):
        self.world.automations["1005"] = {"id": "1005", "triggers": [{"trigger": "state",
                                                                      "entity_id": "binary_sensor.visonic_zone_04"}]}
        self.world.dashboards["alarm-dash"]["views"][0]["cards"][0]["entities"].append("event.visonic_zone_02_trigger")
        code, printed = self.run_tool()
        self.assertEqual(code, 0, printed)
        self.assertIn("WARN      automation.a_1005 names binary_sensor.visonic_zone_04, which becomes "
                      "binary_sensor.zone_03_side_zone", printed)
        self.assertIn("WARN      dashboard alarm-dash names event.visonic_zone_02_trigger, which becomes "
                      "event.zone_04_motion_trigger", printed)
        self.assertNotIn("pause     automation.a_1005", printed)

    def test_a_second_run_does_nothing(self):
        self.assertEqual(self.apply()[0], 0)
        before = len(self.updates())
        code, printed, journal = self.apply("journal2.json")
        self.assertEqual(code, 0, printed)
        self.assertIn("plan: 0 swap(s) to do, 10 done", printed)
        self.assertEqual(len(self.updates()), before)
        self.assertEqual([s for s in json.loads(journal.read_text())["steps"] if s["entities"]], [])

    def test_rollback_round_trip_is_identical(self):
        start = self.snapshot_world()
        code, printed, journal = self.apply()
        self.assertEqual(code, 0, printed)
        self.assertNotEqual(self.snapshot_world(), start)
        sent = len(self.updates())
        code, printed = self.run_tool("--rollback", str(journal))
        self.assertEqual(code, 0, printed)
        self.assertIn("DRY RUN (rollback)", printed)
        self.assertEqual(len(self.updates()), sent)
        self.assertEqual(self.posts(), [("POST", "/api/services/automation/turn_off"),
                                        ("POST", "/api/config/automation/config/1002"),
                                        ("POST", "/api/config/script/config/alarm_list"),
                                        ("POST", "/api/services/automation/turn_on")])
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 0, printed)
        # modified_at is left out: Home Assistant stamps it on every update and no API sets it back.
        self.assertEqual(self.snapshot_world(), start)
        # A second rollback finds everything back and sends nothing.
        sent = len(self.updates())
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 0, printed)
        self.assertEqual(len(self.updates()), sent)

    def test_a_failure_half_way_through_a_pair_rolls_back(self):
        start = self.snapshot_world()
        self.world.fail_on.add("event.zone_04_motion_trigger")  # step 2 of a pair, after step 1 parked it
        code, printed, journal = self.apply()
        self.assertEqual(code, 1)
        self.assertIn("FAILED    event.visonic_zone_02_trigger -> event.zone_04_motion_trigger", printed)
        self.assertIsNotNone(self.world.find("event.zone_04_motion_trigger_old"))
        self.assertEqual(self.world.automations["1002"]["actions"][0]["data"]["message"].count("integration_entities"), 1)
        self.world.fail_on.clear()
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 0, printed)
        self.assertEqual(self.snapshot_world(), start)

    def test_rollback_leaves_what_changed_since(self):
        code, printed, journal = self.apply()
        self.assertEqual(code, 0)
        self.world.automations["1002"]["alias"] = "edited by hand after the apply"
        code, printed = self.run_tool("--rollback", str(journal), "--apply")
        self.assertEqual(code, 1)
        self.assertIn("LEFT      automation 1002: changed since the apply", printed)
        self.assertEqual(self.world.automations["1002"]["alias"], "edited by hand after the apply")
        self.assertEqual(self.owner("binary_sensor.zone_01_front_zone"), "visonic")


class Refusals(Base):
    def assert_refused(self, *extra) -> str:
        code, printed = self.run_tool("--apply", "--journal", str(self.dir / "j.json"), *extra)
        self.assertEqual(code, 1, printed)
        self.assertEqual(self.updates(), [])
        self.assertEqual(self.posts(), [])
        return printed

    def test_enabled_integration_is_refused(self):
        self.world.visonic_disabled = False
        self.assertIn("is enabled: two masters", self.assert_refused())

    def test_armed_alarm_is_refused_unless_armed_ok(self):
        self.world.states["alarm_control_panel.visonic_alarm"]["state"] = "armed_home"
        self.assertIn("not disarmed", self.assert_refused())
        code, printed = self.run_tool("--apply", "--journal", str(self.dir / "j2.json"), "--armed-ok")
        self.assertEqual(code, 0, printed)

    def test_rollback_of_an_armed_alarm_is_refused_unless_armed_ok(self):
        code, printed = self.run_tool("--apply", "--journal", str(self.dir / "j.json"))
        self.assertEqual(code, 0, printed)
        after = len(self.updates()), len(self.posts())
        self.world.states["alarm_control_panel.visonic_alarm"]["state"] = "armed_away"
        code, printed = self.run_tool("--rollback", str(self.dir / "j.json"), "--apply")
        self.assertEqual(code, 1, printed)
        self.assertIn("not disarmed", printed)
        self.assertEqual((len(self.updates()), len(self.posts())), after)
        code, printed = self.run_tool("--rollback", str(self.dir / "j.json"))
        self.assertEqual(code, 0, printed)  # the dry run still shows the plan
        code, printed = self.run_tool("--rollback", str(self.dir / "j.json"), "--apply", "--armed-ok")
        self.assertEqual(code, 0, printed)

    def test_rollback_after_the_bridge_flash_runs_with_the_panel_unavailable(self):
        start = self.snapshot_world()
        code, printed = self.run_tool("--apply", "--journal", str(self.dir / "j.json"))
        self.assertEqual(code, 0, printed)
        self.world.states["alarm_control_panel.visonic_alarm"]["state"] = "unavailable"
        code, printed = self.run_tool("--rollback", str(self.dir / "j.json"), "--apply")
        self.assertEqual(code, 0, printed)
        self.world.states["alarm_control_panel.visonic_alarm"]["state"] = "disarmed"
        self.assertEqual(self.snapshot_world(), start)

    def test_apply_is_refused_when_the_automations_to_pause_cannot_be_found(self):
        # search/related failing would leave every zone automation on while ids move.
        self.world.fail_kinds.add("search/related")
        self.assertIn("cannot find the automations to pause", self.assert_refused())

    def test_a_taken_parking_id_is_refused(self):
        self.world.states["binary_sensor.zone_03_side_zone_old"] = {"entity_id": "binary_sensor.zone_03_side_zone_old",
                                                                 "state": "off", "attributes": {}}
        self.assertIn("binary_sensor.zone_03_side_zone_old is taken", self.assert_refused())

    def test_usage(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as caught:
                live.main(["--url", self.fake.url, "--token-file", str(self.token), "--apply"])
            self.assertEqual(caught.exception.code, 2)
            existing = self.dir / "exists.json"
            existing.write_text("{}")
            with self.assertRaises(SystemExit):
                live.main(["--url", self.fake.url, "--token-file", str(self.token), "--apply", "--journal", str(existing)])
            with self.assertRaises(SystemExit):
                live.main(["--token-file", str(self.token)])  # no --url: no default to fall back on
        self.assertEqual(self.updates(), [])

    def test_a_wrong_token_is_refused(self):
        self.token.write_text("not-the-token\n")
        with self.assertRaises(SystemExit):
            self.run_tool()
        self.assertEqual(self.updates(), [])


class Entry(Base):
    def test_migrate_py_live_is_the_same_tool(self):
        import migrate

        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = migrate.main(["live", "--url", self.fake.url, "--token-file", str(self.token)])
        self.assertEqual(code, 0, out.getvalue())
        self.assertIn("plan: 9 swap(s) to do, 1 done", out.getvalue())
        self.assertEqual(self.updates(), [])


class ConfigScan(Base):
    def test_the_yaml_the_api_cannot_edit(self):
        config = self.dir / "config"
        (config / "packages").mkdir(parents=True)
        (config / "packages" / "visonic_alarm_video_notify.yaml").write_text(
            "template:\n  - sensor:\n      - state: \"{{ integration_entities('visonic') | count }}\"\n")
        (config / "packages" / "zones.yaml").write_text("automation:\n  - triggers:\n"
                                                        "      - entity_id: binary_sensor.visonic_zone_04\n")
        (config / "secrets.yaml").write_text("x: integration_entities('visonic')\n")
        (config / "automations.yaml").write_text("- id: '1002'\n  x: \"{{ integration_entities('visonic') }}\"\n")
        code, printed = self.run_tool("--config", str(config))
        self.assertEqual(code, 0, printed)
        self.assertIn("SUPERSEDED  packages/visonic_alarm_video_notify.yaml", printed)
        self.assertIn("MANUAL  packages/visonic_alarm_video_notify.yaml:3  integration_entities('visonic') -> "
                      f"device_entities('{ALARM_DEVICE}')", printed)
        self.assertIn("MOVED  packages/zones.yaml:3  binary_sensor.visonic_zone_04 -> binary_sensor.zone_03_side_zone",
                      printed)
        self.assertNotIn("secrets.yaml", printed)
        self.assertIn("EDITOR  automations.yaml:2  integration_entities('visonic'): the editor API rewrites it", printed)
        self.assertEqual(self.updates(), [])


if __name__ == "__main__":
    unittest.main()
