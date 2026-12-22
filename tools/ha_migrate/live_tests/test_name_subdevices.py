"""name_subdevices.py against the fake Home Assistant. Every name and id is invented."""

from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))

import name_subdevices  # noqa: E402
from fake_hass import TOKEN, FakeHass  # noqa: E402


def entity(n: int, entity_id: str, device: str, area: str | None) -> dict:
    return {"id": f"new{n}", "entity_id": entity_id, "unique_id": f"u{n}", "device_id": device, "area_id": area}


class NameSubdevices(unittest.TestCase):
    def setUp(self):
        news = [
            entity(1, "binary_sensor.hall_door", "z01", "hall"),
            entity(2, "switch.visonic_zone_01_bypass", "z01", None),
            entity(3, "binary_sensor.moved", "z02", "attic"),
            entity(4, "binary_sensor.no_room", "z03", "hall"),
            entity(5, "sensor.other", "other", "hall"),
            entity(6, "binary_sensor.named_like_a_zone", "zoo", "hall"),
        ]
        olds = [{"id": "old1", "entity_id": "binary_sensor.hall_door_old", "unique_id": "o1", "device_id": "olddev"}]
        self.fake = FakeHass({"new_esphome_alarm_device": news, "old_visonic_platform": olds})
        self.world = self.fake.world
        for did, name, area in (("z01", "Zone 01", None), ("z02", "Zone 02", "hall"), ("z03", "Zone 03", None),
                                ("other", "Lamp", "hall"), ("zoo", "Zone heater", "hall"), ("olddev", "Hall door", "hall")):
            self.world.devices.append({"id": did, "name": name, "name_by_user": None, "area_id": area})
        self.fake.__enter__()
        self.addCleanup(self.fake.__exit__)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.token = Path(tmp.name) / "token"
        self.token.write_text(TOKEN)

    def run_tool(self, *extra: str) -> str:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            name_subdevices.main(["--url", self.fake.url, "--token-file", str(self.token), *extra])
        return out.getvalue()

    def area(self, entity_id: str):
        return self.world.find(entity_id)["area_id"]

    def test_names_the_device_and_clears_only_repeated_areas(self):
        self.run_tool()
        z01 = next(d for d in self.world.devices if d["id"] == "z01")
        self.assertEqual((z01["name_by_user"], z01["area_id"]), ("Hall door", "hall"))
        self.assertIsNone(self.area("binary_sensor.hall_door"))  # the device was given the room in this run
        self.assertEqual(self.area("binary_sensor.moved"), "attic")
        self.assertEqual(self.area("binary_sensor.no_room"), "hall")
        self.assertEqual(self.area("sensor.other"), "hall")
        self.assertEqual(self.area("binary_sensor.named_like_a_zone"), "hall")

    def test_second_run_updates_no_entity(self):
        self.run_tool()
        self.world.messages.clear()
        self.assertIn("cleared the area of 0 entities", self.run_tool())
        self.assertNotIn("config/entity_registry/update", [m["type"] for m in self.world.messages])

    def test_only_limits_the_area_pass(self):
        self.run_tool("--only", "binary_sensor.moved")
        self.assertEqual(self.area("binary_sensor.hall_door"), "hall")


if __name__ == "__main__":
    unittest.main()
