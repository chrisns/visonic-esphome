"""The blueprints (blueprints/automation/visonic/*.yaml) in Home Assistant 2026.11.0, as they
are, files unchanged. Each one passes Home Assistant's own automation blueprint schema (which
checks every selector), has a description and a source_url that points at itself, and turns
into a working automation from realistic inputs. A few are then driven with the firmware's
events and the phone's notify action is a mock service that records every call.
blueprints/README.md is checked too: one import link per blueprint, each to its raw file on
main.
"""

from __future__ import annotations

import asyncio
import re
import shutil
from datetime import timedelta
from pathlib import Path
from urllib.parse import quote

import pytest
from freezegun import freeze_time
from homeassistant.components.automation.config import AUTOMATION_BLUEPRINT_SCHEMA
from homeassistant.components.blueprint.models import Blueprint
from homeassistant.core import HomeAssistant, ServiceCall
from homeassistant.helpers import device_registry as dr
from homeassistant.helpers import entity_registry as er
from homeassistant.setup import async_setup_component
from homeassistant.util import dt as dt_util
from homeassistant.util.yaml import load_yaml
from pytest_homeassistant.common import MockConfigEntry, async_fire_time_changed, async_mock_service

ROOT = Path(__file__).resolve().parents[2]
BP_DIR = ROOT / "blueprints" / "automation" / "visonic"
FILES = sorted(BP_DIR.glob("*.yaml"))
REPO = "chrisns/visonic-esphome"
RAW = f"https://raw.githubusercontent.com/{REPO}/main/blueprints/automation/visonic/"
SOURCE = f"https://github.com/{REPO}/blob/main/blueprints/automation/visonic/"
IMPORT = "https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url="

ALARM = "esphome.visonic_alarm_event"
PANEL = "esphome.visonic_panel_event"
PHONE = "Test phone"  # notify.mobile_app_test_phone
# Every blueprint that listens to esphome.* events takes the alarm panel entity and keeps
# only events whose device_id is that entity's device: the ids of the alarm board and of
# another ESPHome node, set by the `phone` fixture.
BOARD: dict[str, str] = {}
EVENT_BLUEPRINTS = {"alarm_state_notify", "alarm_triggered_critical", "capture_notify", "open_while_arming",
                    "siren_silence", "trouble_alert"}  # fmt: skip


def test_there_are_blueprints() -> None:
    assert len(FILES) >= 8, FILES


@pytest.mark.parametrize("path", FILES, ids=lambda p: p.name)
def test_schema(path: Path) -> None:
    """Home Assistant's automation blueprint schema, the one its importer applies."""
    bp = Blueprint(load_yaml(path), expected_domain="automation", schema=AUTOMATION_BLUEPRINT_SCHEMA)
    meta = bp.metadata
    assert meta["name"].startswith("Visonic: "), meta["name"]
    assert len(meta.get("description", "")) > 40, f"{path.name}: no description"
    assert meta.get("source_url") == SOURCE + path.name, f"{path.name}: source_url {meta.get('source_url')}"
    assert meta.get("homeassistant", {}).get("min_version"), f"{path.name}: no homeassistant.min_version"
    for key, spec in meta["input"].items():
        assert spec.get("name"), f"{path.name}: input {key} has no name"
    text = path.read_text()
    assert not re.search("[–—]", text), f"{path.name}: an en or em dash"


@pytest.mark.parametrize("path", FILES, ids=lambda p: p.name)
def test_entity_selectors_name_an_integration_or_a_class(path: Path) -> None:
    """Every entity selector filter narrows to the firmware's entities: an integration, or a
    domain and device class (the zone binary sensors' class is set by the user)."""
    meta = load_yaml(path)["blueprint"]
    for key, spec in meta["input"].items():
        entity = spec["selector"].get("entity")
        if entity is None:
            continue
        for flt in entity.get("filter", []):
            if flt.get("domain") == "camera":
                assert flt.get("integration") == "local_file", f"{path.name}: {key}"
                continue
            assert flt.get("integration") == "esphome" or flt.get("device_class"), f"{path.name}: {key} {flt}"


@pytest.mark.parametrize("path", FILES, ids=lambda p: p.name)
def test_esphome_event_blueprints_take_the_alarm_panel(path: Path) -> None:
    """A blueprint on esphome.* events names the board (its alarm panel entity) and compares
    the event's device_id with that board's device, so another ESPHome node is ignored."""
    text = path.read_text()
    listens = "event_type: esphome." in text
    assert listens == (path.stem in EVENT_BLUEPRINTS), path.name
    if not listens:
        return
    spec = load_yaml(path)["blueprint"]["input"]["alarm_panel"]
    assert spec["selector"]["entity"]["filter"] == [{"integration": "esphome", "domain": "alarm_control_panel"}]
    assert "device_id(alarm_panel)" in text, path.name
    assert "trigger.event.data.get('device_id') == alarm_device" in text, path.name


def test_readme_links_every_blueprint() -> None:
    readme = (ROOT / "blueprints" / "README.md").read_text()
    assert not re.search("[–—]", readme), "blueprints/README.md: an en or em dash"
    linked = set(re.findall(re.escape(IMPORT) + r"([^)\s\"]+)", readme))
    want = {quote(RAW + p.name, safe="") for p in FILES}
    assert linked == want, f"missing {sorted(want - linked)}, extra {sorted(linked - want)}"


# --------------------------------------------------------------------------- in Home Assistant


@pytest.fixture
def expected_lingering_timers() -> bool:
    """trouble_alert's daily summary is a time trigger: its timer is still set at teardown."""
    return True


@pytest.fixture
async def phone(hass: HomeAssistant) -> tuple[list[ServiceCall], str]:
    """The blueprints in the config directory, a mobile_app phone, and its notify action."""
    dest = Path(hass.config.path("blueprints", "automation", "visonic"))
    shutil.rmtree(dest, ignore_errors=True)
    shutil.copytree(BP_DIR, dest)
    entry = MockConfigEntry(domain="mobile_app", title=PHONE)
    entry.add_to_hass(hass)
    device = dr.async_get(hass).async_get_or_create(
        config_entry_id=entry.entry_id, identifiers={("mobile_app", "test-phone")}, name=PHONE
    )
    calls = async_mock_service(hass, "notify", "mobile_app_test_phone")
    # The alarm board, and another ESPHome node that fires the same event names.
    devices = dr.async_get(hass)
    for key in ("board", "other"):
        esp = MockConfigEntry(domain="esphome", title=key)
        esp.add_to_hass(hass)
        BOARD[key] = devices.async_get_or_create(
            config_entry_id=esp.entry_id, identifiers={("esphome", f"{key}-mac")}, name=key
        ).id
        if key == "board":
            er.async_get(hass).async_get_or_create(
                "alarm_control_panel", "esphome", "board-alarm", suggested_object_id="visonic_alarm",
                config_entry=esp, device_id=BOARD[key],
            )  # fmt: skip
    hass.states.async_set("alarm_control_panel.visonic_alarm", "disarmed")
    hass.states.async_set("binary_sensor.visonic_panel_link", "on", {"device_class": "connectivity"})
    hass.states.async_set("binary_sensor.visonic_zone_01", "off", {"device_class": "door", "friendly_name": "Front door"})
    hass.states.async_set("binary_sensor.visonic_zone_02_battery_low", "on", {"device_class": "battery", "friendly_name": "Zone 02 battery low"})
    # An event entity restores its last event time over a restart; a first-ever event from
    # `unknown` is not counted (the blueprint ignores changes from unknown and unavailable).
    hass.states.async_set("event.visonic_zone_03_trigger", "2026-12-19T21:00:00.000+00:00", {"event_type": "triggered"})
    hass.states.async_set("light.hall", "off")
    hass.states.async_set("sun.sun", "below_horizon")
    return calls, device.id


def instances(device_id: str) -> list[dict]:
    def use(name: str, **inputs) -> dict:
        if name in EVENT_BLUEPRINTS:
            inputs.setdefault("alarm_panel", "alarm_control_panel.visonic_alarm")
        return {
            "id": name,
            "alias": name,
            "use_blueprint": {"path": f"visonic/{name}.yaml", "input": {"notify_device": device_id, **inputs}},
        }

    return [
        use("alarm_state_notify"),
        use("alarm_triggered_critical", alarm_panel="alarm_control_panel.visonic_alarm"),
        use("capture_notify", zone=4, camera="camera.visonic_front"),
        {"id": "motion_light", "alias": "motion_light", "use_blueprint": {"path": "visonic/motion_light.yaml", "input": {
            "motion": ["event.visonic_zone_03_trigger"], "light_target": {"entity_id": "light.hall"},
            "only_when_disarmed": ["alarm_control_panel.visonic_alarm"]}}},  # fmt: skip
        use("open_while_arming", contacts=["binary_sensor.visonic_zone_01"], open_minutes=10),
        use("panel_link_lost", links=["binary_sensor.visonic_panel_link"]),
        use("siren_silence", node_name="visonic"),
        use("trouble_alert", summary_sensors=["binary_sensor.visonic_zone_02_battery_low"]),
    ]


async def setup_all(hass: HomeAssistant, device_id: str) -> None:
    configs = instances(device_id)
    assert {c["id"] for c in configs} == {p.stem for p in FILES}, "a blueprint has no instance in this test"
    assert await async_setup_component(hass, "automation", {"automation": configs})
    await hass.async_block_till_done()


async def test_every_blueprint_becomes_an_automation(hass: HomeAssistant, phone) -> None:
    _, device_id = phone
    await setup_all(hass, device_id)
    for path in FILES:
        state = hass.states.get(f"automation.{path.stem}")
        assert state is not None, path.name
        assert state.state == "on", f"{path.name}: {state.state} {state.attributes}"


def alarm_event(device: str = "board", **fields: str) -> dict:
    out = {key: "" for key in ("type", "state", "from", "mode", "seconds", "zone", "name", "who", "cause",
                               "cause_code", "alarm_type", "reason", "time")}  # fmt: skip
    out["alarm_type"] = "none"
    out.update(fields)
    # Home Assistant's esphome integration puts the node's device id first in every event.
    return {"device_id": BOARD[device], **out}


async def test_armed_push_names_who(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    await setup_all(hass, device_id)
    hass.bus.async_fire(ALARM, alarm_event(type="armed", mode="away", who="keyfob", name="Fob 01"))
    await hass.async_block_till_done()
    msgs = [c.data for c in calls if c.data["title"] == "Alarm set"]
    assert msgs and msgs[0]["message"] == "Armed away by Fob 01.", [c.data for c in calls]


async def test_triggered_is_critical(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    await setup_all(hass, device_id)
    hass.bus.async_fire(ALARM, alarm_event(type="triggered", cause="Zone 01: Alarm", zone="1", name="Front door"))
    await hass.async_block_till_done()
    critical = [c.data for c in calls if c.data.get("data", {}).get("tag") == "visonic-alarm"]
    assert critical, [c.data for c in calls]
    assert critical[0]["message"].startswith("ALARM: Zone 01: Alarm at Front door")
    assert critical[0]["data"]["push"]["sound"]["critical"] == 1


async def test_trouble_event_pushes(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    await setup_all(hass, device_id)
    hass.bus.async_fire(PANEL, {"device_id": BOARD["board"], "action": "panelupdate", "event": "Low battery", "event_code": "41", "name": "Zone 02",
                                "name_code": "0", "zone": "2", "sensor_type": "", "time": "", "category": "battery",
                                "restore": "0"})  # fmt: skip
    await hass.async_block_till_done()
    assert [c.data["message"] for c in calls] == ["Low battery: Zone 02."]


async def test_motion_event_turns_light_on(hass: HomeAssistant, phone) -> None:
    _, device_id = phone
    lights = async_mock_service(hass, "light", "turn_on")
    offs = async_mock_service(hass, "light", "turn_off")
    await setup_all(hass, device_id)
    hass.states.async_set("event.visonic_zone_03_trigger", "2026-12-19T22:14:05.000+00:00", {"event_type": "triggered"})
    # The run then waits its minutes: async_block_till_done would wait them out, so poll.
    for _ in range(100):
        if lights:
            break
        await asyncio.sleep(0.01)
    assert [c.data.get("entity_id") for c in lights] == [["light.hall"]]
    assert offs == []
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(minutes=4))
    await hass.async_block_till_done()
    assert [c.data.get("entity_id") for c in offs] == [["light.hall"]]


async def test_capture_push_carries_the_picture(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    await setup_all(hass, device_id)
    hass.bus.async_fire("esphome.visonic_capture", {"device_id": BOARD["board"], "capture_id": "a1", "zone": "4", "files": "6", "lost": "0",
                                                    "reason": "", "origin": "ha"})  # fmt: skip
    # The blueprint waits picture_delay (10 s) for the capture package first.
    await asyncio.sleep(0)
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(seconds=11))
    await hass.async_block_till_done()
    assert len(calls) == 1, [c.data for c in calls]
    assert calls[0].data["title"] == "Alarm camera: zone 4"
    assert calls[0].data["message"] == "6 pictures (asked by Home Assistant)."
    assert calls[0].data["data"]["image"] == "/api/camera_proxy/camera.visonic_front"


async def test_siren_button_sends_mute(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    commands = async_mock_service(hass, "esphome", "visonic_panel_command")
    await setup_all(hass, device_id)
    hass.bus.async_fire(ALARM, alarm_event(type="siren_on", cause="Zone 01: Alarm"))
    for _ in range(100):
        if any(c.data["title"] == "Siren sounding" for c in calls):
            break
        await asyncio.sleep(0.01)
    push = next(c.data for c in calls if c.data["title"] == "Siren sounding")
    action_id = push["data"]["actions"][0]["action"]
    assert action_id.startswith("VISONIC_SILENCE_")
    hass.bus.async_fire("mobile_app_notification_action", {"action": action_id})
    await hass.async_block_till_done()
    assert [c.data for c in commands] == [{"command": "mute"}]


async def test_events_of_another_esphome_node_are_ignored(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    commands = async_mock_service(hass, "esphome", "visonic_panel_command")
    await setup_all(hass, device_id)
    hass.states.async_set("binary_sensor.visonic_zone_01", "on", {"device_class": "door", "friendly_name": "Front door"})
    await hass.async_block_till_done()
    for kind in ("exit_delay", "armed", "triggered", "siren_on"):
        hass.bus.async_fire(ALARM, alarm_event("other", type=kind, mode="away", cause="Zone 01: Alarm"))
    hass.bus.async_fire(ALARM, {"type": "triggered", "cause": "no device id"})
    hass.bus.async_fire(PANEL, {"device_id": BOARD["other"], "action": "panelupdate", "event": "Low battery",
                                "event_code": "41", "name": "Zone 02", "zone": "2", "category": "battery",
                                "restore": "0"})  # fmt: skip
    hass.bus.async_fire("esphome.visonic_capture", {"device_id": BOARD["other"], "capture_id": "b1", "zone": "4",
                                                    "files": "6", "lost": "0", "reason": "", "origin": "ha"})  # fmt: skip
    for _ in range(20):
        await asyncio.sleep(0.01)
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(seconds=11))
    await hass.async_block_till_done()
    assert [c.data for c in calls] == []
    assert commands == []


async def test_open_door_while_arming_warns(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    await setup_all(hass, device_id)
    hass.states.async_set("binary_sensor.visonic_zone_01", "on", {"device_class": "door", "friendly_name": "Front door"})
    await hass.async_block_till_done()
    hass.bus.async_fire(ALARM, alarm_event(type="exit_delay", mode="away", seconds="30"))
    await hass.async_block_till_done()
    warned = [c.data for c in calls if c.data["title"] == "Arming with something open"]
    assert [w["message"] for w in warned] == ["Open: Front door."], [c.data for c in calls]


async def test_siren_off_of_another_node_keeps_the_button(hass: HomeAssistant, phone) -> None:
    calls, device_id = phone
    commands = async_mock_service(hass, "esphome", "visonic_panel_command")
    await setup_all(hass, device_id)
    hass.bus.async_fire(ALARM, alarm_event(type="siren_on", cause="Zone 01: Alarm"))
    for _ in range(100):
        if any(c.data["title"] == "Siren sounding" for c in calls):
            break
        await asyncio.sleep(0.01)
    push = next(c.data for c in calls if c.data["title"] == "Siren sounding")
    # Another node's siren_off must not end the wait; the board's own would.
    hass.bus.async_fire(ALARM, alarm_event("other", type="siren_off"))
    for _ in range(10):
        await asyncio.sleep(0.01)
    hass.bus.async_fire("mobile_app_notification_action", {"action": push["data"]["actions"][0]["action"]})
    await hass.async_block_till_done()
    assert [c.data for c in commands] == [{"command": "mute"}]


# --------------------------------------------------------------------------- panel_link_lost
# Frozen time: each step moves the clock and fires the timers that are due.

LINK = "binary_sensor.visonic_panel_link"


async def _link_steps(hass: HomeAssistant, calls: list[ServiceCall], steps: list[tuple[float, str | None]]) -> list[tuple[float, str, str]]:
    """Each step: seconds after the outage starts, then a new link state (None: only the
    clock moves). Returns (seconds, title, message) of every push, in order."""
    out: list[tuple[float, str, str]] = []
    # The loop's clock is frozen too (no real_asyncio), so the trigger's `for` timer and the
    # wall clock move together; only sleep(0) is used inside.
    with freeze_time("2026-12-21 12:00:00") as frozen:
        start = dt_util.utcnow()
        for at, state in steps:
            target = start + timedelta(seconds=at)
            # Walk the clock in 10 s steps so a timer fires near its own time.
            while dt_util.utcnow() < target:
                frozen.tick(min(timedelta(seconds=10), target - dt_util.utcnow()))
                async_fire_time_changed(hass, dt_util.utcnow())
                for _ in range(5):
                    await asyncio.sleep(0)
                for c in calls[len(out):]:
                    out.append(((dt_util.utcnow() - start).total_seconds(), c.data["title"], c.data["message"]))
            if state is not None:
                hass.states.async_set(LINK, state, {"device_class": "connectivity", "friendly_name": "Panel link"})
            for _ in range(20):
                await asyncio.sleep(0)
            for c in calls[len(out):]:
                out.append(((dt_util.utcnow() - start).total_seconds(), c.data["title"], c.data["message"]))
    return out


@pytest.fixture
async def link_only(hass: HomeAssistant, phone) -> list[ServiceCall]:
    calls, device_id = phone
    hass.states.async_set(LINK, "on", {"device_class": "connectivity", "friendly_name": "Panel link"})
    cfg = {"id": "link", "alias": "link", "use_blueprint": {"path": "visonic/panel_link_lost.yaml", "input": {
        "notify_device": device_id, "links": [LINK, "binary_sensor.visonic_cloud_link"], "minutes": 5}}}  # fmt: skip
    hass.states.async_set("binary_sensor.visonic_cloud_link", "on", {"device_class": "connectivity"})
    assert await async_setup_component(hass, "automation", {"automation": [cfg]})
    await hass.async_block_till_done()
    return calls


async def test_link_back_after_a_board_restart(hass: HomeAssistant, link_only) -> None:
    """Off 6 min, unavailable 40 s (the board restarts), off 5 s, on: down at 5 min, then back."""
    pushes = await _link_steps(hass, link_only, [(0, "off"), (360, "unavailable"), (400, "off"), (405, "on")])
    assert [(t, title) for t, title, _ in pushes] == [(300, "Alarm link down"), (405, "Alarm link back")], pushes
    assert pushes[0][2] == "Panel link is off."
    assert pushes[1][2] == "Panel link is back."


async def test_link_minutes_count_from_the_outage_start(hass: HomeAssistant, link_only) -> None:
    """Off 3 min, then unavailable for 6 min: the warning comes 5 min after the link went off,
    not 5 min after it became unavailable, and says the board is offline."""
    pushes = await _link_steps(hass, link_only, [(0, "off"), (180, "unavailable"), (540, "on")])
    assert [(t, title) for t, title, _ in pushes] == [(300, "Alarm link down"), (540, "Alarm link back")], pushes
    assert pushes[0][2] == "Panel link is offline (the board is not reachable)."


async def test_a_short_link_blip_says_nothing(hass: HomeAssistant, link_only) -> None:
    pushes = await _link_steps(hass, link_only, [(0, "off"), (120, "unavailable"), (200, "on"), (900, None)])
    assert pushes == []
