"""The push package (ha-package/visonic_notify.yaml) in Home Assistant 2026.11.0, loaded as it
is, file unchanged. The firmware's events and entity states are put on Home Assistant's own
bus the way the node would put them there (no node is needed); the phone's notify action is
a mock service that records every call. Each test pins what the phone would get.
"""

from __future__ import annotations

import asyncio
import os
import time
from datetime import timedelta
from pathlib import Path

import pytest
from homeassistant.core import HomeAssistant, ServiceCall
from homeassistant.setup import async_setup_component
from homeassistant.util import dt as dt_util
from homeassistant.util.yaml import parse_yaml
from pytest_homeassistant.common import async_fire_time_changed, async_mock_service

ROOT = Path(__file__).resolve().parents[2]
PACKAGE = Path(os.environ.get("VISONIC_PACKAGE_DIR", str(ROOT / "ha-package"))) / "visonic_notify.yaml"

ALARM = "esphome.visonic_alarm_event"
PANEL = "esphome.visonic_panel_event"


def alarm_event(**fields: str) -> dict:
    """An esphome.visonic_alarm_event as the firmware fires it: every field, as text."""
    out = {key: "" for key in ("type", "state", "from", "mode", "seconds", "zone", "name", "who", "cause",
                               "cause_code", "alarm_type", "reason", "time")}  # fmt: skip
    out["alarm_type"] = "none"
    out.update(fields)
    return out


def panel_event(event: str, code: int, name: str, category: str, restore: str = "0", zone: str = "",
                time: str = "2026-12-19T22:14:05+00:00") -> dict:  # fmt: skip
    return {"action": "panelupdate", "event": event, "event_code": str(code), "name": name, "name_code": "0",
            "zone": zone, "sensor_type": "", "time": time, "category": category, "restore": restore}  # fmt: skip


@pytest.fixture
async def phone(hass: HomeAssistant) -> list[ServiceCall]:
    """Home Assistant with the package loaded and the panel disarmed; the phone's calls."""
    package = parse_yaml(PACKAGE.read_text())
    calls = async_mock_service(hass, "notify", "visonic_phone")
    hass.states.async_set("alarm_control_panel.visonic_alarm", "disarmed")
    hass.states.async_set("sensor.visonic_panel_state", "disarmed")
    hass.states.async_set("sensor.visonic_alarm_type", "none")
    assert await async_setup_component(hass, "persistent_notification", {})
    assert await async_setup_component(hass, "input_boolean", {"input_boolean": package["input_boolean"]})
    assert await async_setup_component(hass, "template", {"template": package["template"]})
    assert await async_setup_component(hass, "automation", {"automation": package["automation"]})
    await hass.async_block_till_done()
    return calls


async def settle(hass: HomeAssistant) -> None:
    """Let the loop run without waiting for a script that waits (async_block_till_done would
    sit out the cause push's 10 s wait in real time)."""
    for _ in range(20):
        await asyncio.sleep(0)


async def end_alarm(hass: HomeAssistant) -> None:
    """Run out the backstop's 5 s timer so that no timer outlives the test."""
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(seconds=6))
    await hass.async_block_till_done()


def critical(call: ServiceCall) -> bool:
    sound = call.data.get("data", {}).get("push", {}).get("sound", {})
    return isinstance(sound, dict) and str(sound.get("critical")) == "1" and str(sound.get("volume")) == "1"


def titled(calls: list[ServiceCall], title: str) -> list[ServiceCall]:
    return [c for c in calls if c.data.get("title") == title]


async def set_cause(hass: HomeAssistant, cause: str, source: str, zone: str) -> None:
    hass.states.async_set("sensor.visonic_alarm_zone", zone)
    hass.states.async_set("sensor.visonic_alarm_source", source)
    hass.states.async_set("sensor.visonic_alarm_cause", cause)


async def test_the_alarm_push_is_critical_and_names_the_cause(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    # The firmware: the state, the cause entities, then the event (ha-surface.md 8.8).
    hass.states.async_set("alarm_control_panel.visonic_alarm", "triggered")
    await set_cause(hass, "Interior Alarm", "Zone 04", "4")
    hass.bus.async_fire(ALARM, alarm_event(type="triggered", state="triggered", cause="Interior Alarm",
                                           cause_code="1", zone="4", name="Zone 04", alarm_type="intruder"))  # fmt: skip
    await settle(hass)
    alarms = titled(phone, "ALARM")
    assert len(alarms) == 1
    assert alarms[0].data["message"] == "ALARM: Interior Alarm at Zone 04"
    assert critical(alarms[0])
    assert alarms[0].data["data"]["url"] == "/lovelace/0"
    # The backstop on the state does not push a second time.
    await end_alarm(hass)
    assert len(titled(phone, "ALARM")) == 1


async def test_the_zone_names_map_names_the_zone(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    hass.states.async_set("sensor.visonic_zone_names", "ok", {"names": {4: "Hall PIR", "1": "Front door"}})
    await hass.async_block_till_done()
    hass.bus.async_fire(ALARM, alarm_event(type="triggered", state="triggered", cause="Delay Alarm",
                                           cause_code="3", zone="1", name="Zone 01"))  # fmt: skip
    hass.bus.async_fire(ALARM, alarm_event(type="entry_delay", state="entry_delay", seconds="20", zone="4",
                                           name="Zone 04"))  # fmt: skip
    await hass.async_block_till_done()
    assert [c.data["message"] for c in titled(phone, "ALARM")] == ["ALARM: Delay Alarm at Front door"]
    assert [c.data["message"] for c in titled(phone, "Disarm now")] == ["Entry delay 20s: Hall PIR opened."]


async def test_a_fire_is_critical_and_says_so(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    hass.bus.async_fire(ALARM, alarm_event(type="triggered", state="disarmed", cause="Fire", cause_code="32",
                                           zone="6", name="Zone 06", alarm_type="fire"))  # fmt: skip
    await hass.async_block_till_done()
    alarms = titled(phone, "ALARM")
    assert [c.data["message"] for c in alarms] == ["ALARM: Fire at Zone 06 (fire)"]
    assert critical(alarms[0])


async def test_a_missed_event_still_pushes_from_the_state(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    # Home Assistant was not connected when the event fired: only the state arrives. The
    # cause entity is old (from an alarm five minutes ago), so the event path has not pushed.
    hass.states.async_set("sensor.visonic_alarm_cause", "Perimeter Alarm", timestamp=time.time() - 300)
    hass.states.async_set("alarm_control_panel.visonic_alarm", "triggered")
    await hass.async_block_till_done()
    assert titled(phone, "ALARM") == []  # the backstop waits 5 s for the event path
    await end_alarm(hass)
    alarms = titled(phone, "ALARM")
    assert len(alarms) == 1
    assert critical(alarms[0])
    assert alarms[0].data["message"] == "ALARM: Perimeter Alarm"
    assert alarms[0].data["data"]["url"] == "/lovelace/0"


async def test_after_a_reconnect_the_backstop_pushes(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    # The node was away from Home Assistant while the alarm began: on reconnect every entity
    # is sent again, so the cause entity is fresh, but the bus event was lost.
    hass.states.async_set("sensor.visonic_alarm_cause", "unavailable")
    hass.states.async_set("alarm_control_panel.visonic_alarm", "unavailable")
    await hass.async_block_till_done()
    await set_cause(hass, "Interior Alarm", "Zone 04", "4")
    hass.states.async_set("alarm_control_panel.visonic_alarm", "triggered")
    await hass.async_block_till_done()
    await end_alarm(hass)
    alarms = titled(phone, "ALARM")
    assert [c.data["message"] for c in alarms] == ["ALARM: Interior Alarm at Zone 04"]
    assert critical(alarms[0])


async def test_the_cause_push_takes_a_fresh_cause_without_triggered(hass: HomeAssistant,
                                                                    phone: list[ServiceCall]) -> None:  # fmt: skip
    # MO-08: the event left before the status, the panel does not show triggered yet (and
    # never would under pyvisonic, parity.md D21). The firmware tells the alarm anyway and publishes its cause: that is enough for the cause push.
    hass.states.async_set("alarm_control_panel.visonic_alarm", "pending")
    hass.states.async_set("sensor.visonic_panel_state", "entry_delay")
    await hass.async_block_till_done()
    hass.bus.async_fire(PANEL, panel_event("Delay Alarm", 3, "Zone 01", "alarm", zone="1"))
    await settle(hass)
    assert titled(phone, "Alarm cause") == []
    await set_cause(hass, "Delay Alarm", "Zone 01", "1")
    await hass.async_block_till_done()
    assert [c.data["message"].split(".")[0] for c in titled(phone, "Alarm cause")] == ["Delay Alarm: Zone 01"]


async def test_the_cause_push_waits_for_the_alarm_and_names_the_source(hass: HomeAssistant,
                                                                         phone: list[ServiceCall]) -> None:  # fmt: skip
    hass.states.async_set("alarm_control_panel.visonic_alarm", "armed_away")
    hass.states.async_set("sensor.visonic_panel_state", "armed_away")
    await hass.async_block_till_done()
    hass.bus.async_fire(PANEL, panel_event("Perimeter Alarm", 2, "Zone 02", "alarm", zone="2"))
    await settle(hass)
    assert titled(phone, "Alarm cause") == []  # not until the panel is in alarm
    hass.states.async_set("alarm_control_panel.visonic_alarm", "triggered")
    await hass.async_block_till_done()
    causes = titled(phone, "Alarm cause")
    assert len(causes) == 1
    assert causes[0].data["message"].startswith("Perimeter Alarm: Zone 02. Panel event: 19 Dec 2026")
    assert critical(causes[0])
    # No action button: nothing in Home Assistant handles one, and disarming from a lock
    # screen is not offered.
    assert "actions" not in causes[0].data["data"]
    assert causes[0].data["data"]["url"] == "/lovelace/0"
    # A restore is never a cause.
    hass.bus.async_fire(PANEL, panel_event("Perimeter Restore", 18, "Zone 02", "alarm", restore="1", zone="2"))
    await hass.async_block_till_done()
    assert len(titled(phone, "Alarm cause")) == 1
    await end_alarm(hass)


async def test_a_fire_cause_needs_no_triggered_state(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    # MO-11: the panel shows a fire as an alarm type, never as triggered.
    hass.bus.async_fire(PANEL, panel_event("Fire", 32, "Zone 06", "fire", zone="6"))
    await settle(hass)
    assert titled(phone, "Alarm cause") == []
    hass.states.async_set("sensor.visonic_alarm_type", "fire")
    await hass.async_block_till_done()
    assert [c.data["message"].split(".")[0] for c in titled(phone, "Alarm cause")] == ["Fire: Zone 06"]


async def test_no_cause_push_without_an_alarm(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    # A tamper while disarmed (MO-36) and the exit delay's own Delay Alarm (MO-10): no alarm
    # follows within 10 s, so no cause push.
    hass.bus.async_fire(PANEL, panel_event("Tamper", 6, "Zone 02", "tamper", zone="2"))
    await settle(hass)
    hass.states.async_set("sensor.visonic_panel_state", "arming_away")
    hass.bus.async_fire(PANEL, panel_event("Delay Alarm", 3, "Zone 01", "alarm", zone="1"))
    await settle(hass)
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(seconds=11))
    await hass.async_block_till_done()
    assert titled(phone, "Alarm cause") == []
    # The alarm that comes after the wait has run out does not bring the old cause back.
    hass.states.async_set("alarm_control_panel.visonic_alarm", "triggered")
    await hass.async_block_till_done()
    assert titled(phone, "Alarm cause") == []
    await end_alarm(hass)


async def test_a_fresh_cause_of_another_event_is_not_an_alarm(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    # A reconnect resends the cause of last week's alarm: fresh, but not this event's. A
    # tamper while disarmed in that window is no alarm.
    await set_cause(hass, "Interior Alarm", "Zone 04", "4")
    await hass.async_block_till_done()
    hass.bus.async_fire(PANEL, panel_event("Tamper", 6, "Zone 02", "tamper", zone="2"))
    await settle(hass)
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(seconds=11))
    await hass.async_block_till_done()
    assert titled(phone, "Alarm cause") == []


async def test_a_stale_delay_alarm_is_not_the_cause_of_the_next_alarm(hass: HomeAssistant,
                                                                     phone: list[ServiceCall]) -> None:  # fmt: skip
    # Armed at the end of the exit delay, and with it the panel's Delay Alarm (MO-10). An
    # alarm a few seconds later must not be pushed with that Delay Alarm as its cause.
    hass.states.async_set("sensor.visonic_panel_state", "armed_away")
    hass.states.async_set("alarm_control_panel.visonic_alarm", "armed_away")
    await hass.async_block_till_done()
    hass.bus.async_fire(PANEL, panel_event("Delay Alarm", 3, "Zone 01", "alarm", zone="1"))
    await settle(hass)
    hass.states.async_set("alarm_control_panel.visonic_alarm", "triggered")
    await hass.async_block_till_done()
    assert titled(phone, "Alarm cause") == []
    await end_alarm(hass)


async def test_countdowns_and_confirmations(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    hass.bus.async_fire(ALARM, alarm_event(type="exit_delay", state="arming_away", mode="away", seconds="30",
                                           who="ha", name="ha_entity"))  # fmt: skip
    await hass.async_block_till_done()
    exits = titled(phone, "Alarm arming")
    assert [c.data["message"] for c in exits] == ["Exit delay 30s, arming away, by Home Assistant."]
    assert exits[0].data["data"]["when"] == 30
    assert exits[0].data["data"]["chronometer"] is True
    assert exits[0].data["data"]["tag"] == "alarm_delay_activity"

    hass.bus.async_fire(ALARM, alarm_event(type="armed", state="armed_away", mode="away", who="ha", name="ha_entity"))
    await hass.async_block_till_done()
    assert [c.data["message"] for c in phone if c.data.get("message") == "clear_notification"] == ["clear_notification"]
    assert [c.data["message"] for c in titled(phone, "Alarm set")] == ["Armed away by Home Assistant."]

    hass.bus.async_fire(ALARM, alarm_event(type="entry_delay", state="entry_delay", zone="1", name="Zone 01"))
    await hass.async_block_till_done()
    entries = titled(phone, "Disarm now")
    # No seconds from the firmware (panel.entry_delay unset): the default 30 s.
    assert [c.data["message"] for c in entries] == ["Entry delay 30s: Zone 01 opened."]
    assert entries[0].data["data"]["push"]["interruption-level"] == "time-sensitive"

    hass.bus.async_fire(ALARM, alarm_event(type="disarmed", state="disarmed", who="keyfob", name="Fob 02"))
    await hass.async_block_till_done()
    assert [c.data["message"] for c in titled(phone, "Alarm off")] == ["Disarmed by Fob 02."]
    # An unknown who is left out rather than shown as "unknown".
    hass.bus.async_fire(ALARM, alarm_event(type="armed", state="armed_home", mode="home", who="unknown"))
    await hass.async_block_till_done()
    assert titled(phone, "Alarm set")[-1].data["message"] == "Armed home."


async def test_trouble_pushes_and_the_switch(hass: HomeAssistant, phone: list[ServiceCall]) -> None:
    rows = [
        (panel_event("AC Fail", 43, "System", "power"), "Alarm power", "AC Fail: System."),
        (panel_event("AC Restore", 44, "System", "power", restore="1"), "Alarm power cleared", "AC Restore: System."),
        (panel_event("Low Battery", 41, "Zone 05", "battery", zone="5"), "Alarm battery", "Low Battery: Zone 05."),
        (panel_event("RF Jamming", 47, "System", "jamming"), "Alarm radio jamming", "RF Jamming: System."),
        (panel_event("Communications Failure", 49, "System", "comms"), "Alarm communication",
         "Communications Failure: System."),
        (panel_event("Tamper", 6, "Zone 02", "tamper", zone="2"), "Alarm tamper", "Tamper: Zone 02."),
        (panel_event("General Trouble", 15, "System", "trouble"), "Alarm trouble", "General Trouble: System."),
    ]  # fmt: skip
    for event, title, message in rows:
        before = len(phone)
        hass.bus.async_fire(PANEL, event)
        await hass.async_block_till_done()
        got = [c for c in phone[before:] if c.data.get("title") == title]
        assert [c.data["message"] for c in got] == [message], (title, [c.data for c in phone[before:]])
        assert not critical(got[0])
    # An arm or a system event is not trouble.
    before = len(phone)
    hass.bus.async_fire(PANEL, panel_event("Armed Away", 82, "User 01", "arm"))
    hass.bus.async_fire(PANEL, panel_event("System Reset", 96, "System", "system"))
    await hass.async_block_till_done()
    assert len(phone) == before
    # The switch silences trouble and countdowns, never the alarm.
    await hass.services.async_call("input_boolean", "turn_off", {"entity_id": "input_boolean.visonic_pushes"}, blocking=True)
    hass.bus.async_fire(PANEL, panel_event("AC Fail", 43, "System", "power"))
    hass.bus.async_fire(ALARM, alarm_event(type="exit_delay", state="arming_home", mode="home", seconds="30"))
    hass.bus.async_fire(ALARM, alarm_event(type="triggered", state="triggered", cause="Panic From Keyfob",
                                           cause_code="11", name="Fob 01", alarm_type="panic"))  # fmt: skip
    await hass.async_block_till_done()
    assert [c.data.get("title") for c in phone[before:]] == ["ALARM"]


async def test_the_four_packages_merge_as_home_assistant_merges_them(hass: HomeAssistant) -> None:
    """/config/packages: Home Assistant merges every package file into one configuration. The
    push package must not clash with the other three (a duplicate key drops a whole package
    with only a log line), and every automation id stays unique."""
    from homeassistant.config import merge_packages_config

    folder = PACKAGE.parent
    packages = {path.stem: parse_yaml(path.read_text()) for path in sorted(folder.glob("visonic_*.yaml"))}
    assert "visonic_notify" in packages and len(packages) == 4
    errors: list[str] = []

    def log_error(_hass, package, component, _config, message) -> None:
        errors.append(f"{package}/{component}: {message}")

    config: dict = {}
    await merge_packages_config(hass, config, packages, log_error)
    assert errors == []
    ids = [a["id"] for a in config["automation"]]
    assert len(ids) == len(set(ids)), ids
    assert {"visonic_notify_alarm", "visonic_notify_alarm_cause", "visonic_notify_countdown",
            "visonic_notify_trouble"} <= set(ids)  # fmt: skip
    assert "visonic_pushes" in config["input_boolean"]
