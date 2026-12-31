"""The Home Assistant surface of the `visonic` component: its options, its build rules and
the code generation of every entity (docs/design/ha-surface.md, yaml-schema.md sections 3.3
to 3.9 and 4).

The surface is built when the YAML has `api:`. Every device build has it (rule R9). A host
build has it only in the Phase 6b contract test, which runs behind a loopback guard: the
other host builds of the repo carry no `api:` and so no surface, and they stay as they were.

Names as compiled are identity in Home Assistant (ha-surface.md section 1). They are in the
tables below and nowhere else, and the YAML cannot change them.
"""

from __future__ import annotations

import importlib.util
from pathlib import Path
import sys

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import (
    CONF_DEVICE_CLASS,
    CONF_DISABLED_BY_DEFAULT,
    CONF_ENTITY_CATEGORY,
    CONF_ICON,
    CONF_ID,
    CONF_INTERNAL,
    CONF_NAME,
    CONF_PORT,
)
from esphome.core import CORE, ID

visonic_ns = cg.esphome_ns.namespace("visonic")
HaSurface = visonic_ns.class_("HaSurface")


def _classes():
    """The entity classes, made when first needed: the entity components are loaded only
    when the surface is built."""
    from esphome.components import alarm_control_panel, button, select, switch

    return (
        visonic_ns.class_("HaAlarm", alarm_control_panel.AlarmControlPanel),
        visonic_ns.class_("HaBypassSwitch", switch.Switch),
        visonic_ns.class_("HaConfigSelect", select.Select),
        visonic_ns.class_("HaConfigSwitch", switch.Switch),
        visonic_ns.class_("HaRefreshButton", button.Button),
    )

CONF_ENTITIES = "entities"
CONF_TRIGGER_PULSE = "trigger_pulse"
CONF_TRIGGER_HOLD = "trigger_hold"
CONF_OVERRIDES = "overrides"
CONF_NAMES = "names"
CONF_BACKPRESSURE = "backpressure"
CONF_REQUEST_QUEUE = "request_queue"
CONF_FETCH_HOLD = "fetch_hold"
CONF_ACTIONS = "actions"
CONF_RESPONSE_SIZE = "response_size"
CONF_INLINE_WAIT = "inline_wait"
CONF_DIAGNOSTICS = "diagnostics"
CONF_FRAME_LOG = "frame_log"
CONF_EXTRA_ENTITIES = "extra_entities"
CONF_TIMING = "timing"
CONF_PANEL_QUIET = "panel_quiet"
CONF_FAKE_PANEL = "fake_panel"

# The largest response buffer: a quarter of the 65,521 bytes the API carries (B2 D5).
MAX_RESPONSE = 16380
API_RESPONSE_LIMIT = 65521

ZONE_KEYS = ("state", "trigger", "battery_low", "trouble", "tamper")
DEFAULT_ZONE_ENTITIES = ["state", "trigger", "battery_low", "trouble"]
# The order of ZoneKey in vh_rules.h.
ZONE_KEY_INDEX = {"state": 0, "trigger": 1, "bypass": 2, "battery_low": 3, "trouble": 4, "tamper": 5}

# Panel-level entities: key, name as compiled, type, device class, category, the Ent of
# vh_surface.h, and when it is built. ha-surface.md section 2.
PANEL_ENTITIES = [
    ("panel_state", "Panel state", "text", None, None, "kPanelState", "always"),
    ("ready", "Ready", "binary", None, None, "kReady", "always"),
    ("alarm_type", "Alarm type", "text", None, None, "kAlarmType", "always"),
    ("last_event", "Last event", "text", None, None, "kLastEvent", "always"),
    ("panel_link", "Panel link", "binary", "connectivity", "diagnostic", "kPanelLink", "always"),
    ("panel_mode", "Panel mode", "text", None, "diagnostic", "kPanelMode", "always"),
    ("limited_reason", "Limited mode reason", "text", None, "diagnostic", "kLimitedReason", "always"),
    ("code_mismatch", "Code mismatch", "binary", "problem", "diagnostic", "kCodeMismatch", "always"),
    ("panel_trouble", "Panel trouble", "binary", "problem", "diagnostic", "kPanelTrouble", "always"),
    ("last_command", "Last command", "text", None, "diagnostic", "kLastCommand", "always"),
    ("store_reset", "Store reset", "binary", "problem", "diagnostic", "kStoreReset", "always"),
    ("restart_needed", "Restart needed", "binary", None, "diagnostic", "kRestartNeeded", "always"),
    ("safe_to_update", "Safe to update", "binary", None, "diagnostic", "kSafeToUpdate", "always"),
    ("capture_active", "Capture active", "binary", None, None, "kCaptureActive", "always"),
    ("captures_queued", "Captures queued", "sensor", None, None, "kCapturesQueued", "always"),
    ("capture_zone", "Capture zone", "sensor", None, None, "kCaptureZone", "always"),
    ("last_capture", "Last capture", "text", None, "diagnostic", "kLastCapture", "always"),
    ("cloud_link", "Cloud link", "binary", "connectivity", "diagnostic", "kCloudLink", "cloud"),
    ("cloud_state", "Cloud state", "text", None, "diagnostic", "kCloudState", "cloud"),
    ("trouble_detail", "Trouble detail", "text", None, "diagnostic", "kTroubleDetail", "trouble_detail"),
    # The cause of the last alarm (ha-surface.md 2.4). Kept until the next alarm.
    ("alarm_cause", "Alarm cause", "text", None, None, "kAlarmCause", "always"),
    ("alarm_source", "Alarm source", "text", None, None, "kAlarmSource", "always"),
    ("alarm_zone", "Alarm zone", "sensor", None, None, "kAlarmZone", "always"),
]
HUB_KEYS = {row[0] for row in PANEL_ENTITIES} | {"alarm", "refresh_config", "panel_event"}

# The curated config entities (ha-surface.md 2.3): key, name as compiled, switch or select.
CONFIG_ENTITIES = {
    "EE_KP_BEEPS_VOL_LEVEL": ("Keypad beeps volume", False),
    "EE_CHIME_SIGNAL_VOL_LEVEL": ("Chime volume", False),
    # ha-surface.md 2.3 has "Exit/entry beeps volume". ESPHome 2026.10 replaces a "/" in a
    # name with U+2044 (a "/" is its URL path separator) and will refuse it from 2027.7, so
    # the name as compiled is the replaced one, written out here so that it never changes.
    "EE_EXIT_ENTRY_BEEPS_VOL_LEVEL": ("Exit\u2044entry beeps volume", False),
    "EE_CONFIRM_BEEPS_VOL_LEVEL": ("Confirmation beeps volume", False),
    "EE_TROUBLE_BEEPS_VOL_LEVEL": ("Trouble beeps volume", False),
    "EE_VOICE_VOLUME_VOL_LEVEL": ("Voice volume", False),
    "EE_VOICE_OPTIONS": ("Voice prompts", True),
    "EE_SQUAWK_OPTION": ("Squawk", True),
}
DEFAULT_CONFIG_ENTITIES = list(CONFIG_ENTITIES)

def _facts():
    """tools/mapgen/facts.py, under the name tools/mapgen/mapgen.py gives it (one copy)."""
    name = "visonic_mapgen_facts"
    if name not in sys.modules:
        source = Path(__file__).resolve().parents[2] / "tools" / "mapgen" / "facts.py"
        spec = importlib.util.spec_from_file_location(name, source)
        module = importlib.util.module_from_spec(spec)
        sys.modules[name] = module
        spec.loader.exec_module(module)
    return sys.modules[name]


# Per-device sensor settings, one entity per zone and alias (docs/sensor-settings.md). The
# list is written once, in tools/mapgen/facts.py ZONE_ALIASES: the generator makes the
# firmware's vcore::ZoneAlias table from it, and this is the same list, in the same order.
# alias: (name after "Zone NN", switch or select).
ZONE_SETTINGS = {alias: (label, is_switch) for alias, label, is_switch, _names in _facts().ZONE_ALIASES}
# Panel and zone config entities together (vh_surface.h kConfigEntityMax, vc_cfg_engine.h
# kConfigEntityCap).
CONFIG_ENTITY_MAX = 32

# Static RAM per entity, for the line the build prints. "config" (a config switch or select,
# panel or zone) is measured: the default examples/panels/powermaster-30.yaml esp32dev build
# grew by 816 bytes of .bss for 12 zone config switches, and by 816 more for 12 zone config
# selects, so 68 bytes each (docs/sensor-settings.md). The rest are the estimates of spike A
# (ha-surface.md section 11).
RAM_EACH = {
    "binary": 36,
    "text": 48,
    "sensor": 32,
    "switch": 40,
    "select": 44,
    "config": 68,
    "button": 36,
    "event": 40,
    "alarm": 56,
}


def ha_built() -> bool:
    """The surface is built when the YAML has an `api:` block."""
    return "api" in (CORE.raw_config or {})


def _forbid_identity(value):
    if not isinstance(value, dict):
        raise cv.Invalid("an entity override is a map of icon, disabled_by_default and internal")
    for key in (CONF_NAME, CONF_ID, CONF_DEVICE_CLASS, CONF_ENTITY_CATEGORY):
        if key in value:
            raise cv.Invalid(
                f"visonic: `{key}` cannot be set here: names are identity, rename in Home Assistant"
                if key == CONF_NAME
                else f"visonic: `{key}` of a hub entity is fixed by the design and cannot be overridden"
            )
    return value


ENTITY_OVERRIDE = cv.All(
    _forbid_identity,
    cv.Schema(
        {
            cv.Optional(CONF_ICON): cv.icon,
            cv.Optional(CONF_DISABLED_BY_DEFAULT): cv.boolean,
            cv.Optional(CONF_INTERNAL): cv.boolean,
        }
    ),
)


def _entity_key(value):
    value = cv.string_strict(value)
    if value not in HUB_KEYS:
        raise cv.Invalid(f"visonic: `{value}` is not a hub entity. Keys: {', '.join(sorted(HUB_KEYS))}")
    return value


def _device_class(value):
    value = cv.string_strict(value).lower()
    if value == "auto":
        # ha-surface.md 3.3 option 3: set at boot from the sensor type. Not proven on host yet.
        raise cv.Invalid(
            "visonic: zones.device_class: auto is not supported in this release. Set one class "
            "here (for example `opening`) and give other zones their own class under "
            "zones.overrides, such as `motion` for a PIR or `smoke` for a smoke detector."
        )
    from esphome.components import binary_sensor

    return binary_sensor.validate_device_class(value)


def _zone_name(value):
    """A zone's name in Apple Home. Apple's own rule for names (letters, digits, spaces and
    apostrophes, with a letter or digit at each end): Home may drop a name that breaks it."""
    value = cv.string_strict(value)
    if len(value.encode()) > 39:
        raise cv.Invalid("a zone's name has 39 bytes at most")
    if not all(c.isalnum() or c in " '\u2019" for c in value) or not value or not (value[0].isalnum() and value[-1].isalnum()):
        raise cv.Invalid(
            "a zone's name has letters, digits, spaces and apostrophes only, and starts and ends "
            "with a letter or a digit: Apple Home may drop any other"
        )
    return value


ZONE_OVERRIDE = cv.Schema(
    {
        cv.Optional(CONF_DEVICE_CLASS): _device_class,
        cv.Optional(CONF_DISABLED_BY_DEFAULT): cv.boolean,
    }
)


def _zone_entities(value):
    value = cv.ensure_list(cv.one_of(*ZONE_KEYS, lower=True))(value)
    if len(set(value)) != len(value):
        raise cv.Invalid("visonic: zones.entities lists a key twice")
    if "state" not in value:
        raise cv.Invalid("visonic: zones.entities must hold `state`")
    return value


def _config_keys(value):
    value = cv.ensure_list(cv.string_strict)(value)
    for key in value:
        if key not in CONFIG_ENTITIES:
            raise cv.Invalid(
                f"visonic: config.entities: `{key}` is not one of the curated keys of "
                "docs/design/ha-surface.md section 2.3. This version builds only those: "
                + ", ".join(CONFIG_ENTITIES)
            )
    if len(set(value)) != len(value):
        raise cv.Invalid("visonic: config.entities lists a key twice")
    return value


def _zone_settings(value):
    value = cv.ensure_list(cv.one_of(*ZONE_SETTINGS, lower=True))(value)
    if not value:
        raise cv.Invalid("visonic: config.zone_entities: a zone needs at least one setting")
    if len(set(value)) != len(value):
        raise cv.Invalid("visonic: config.zone_entities lists a setting twice for one zone")
    return value


def _delay_s(value) -> int:
    """A panel delay in whole seconds for SurfaceOptions, 0 when unset."""
    return 0 if value is None else int(value.total_milliseconds // 1000)


def _period(low_s: int, high_s: int):
    return cv.All(
        cv.positive_time_period_milliseconds,
        cv.Range(min=cv.TimePeriod(seconds=low_s), max=cv.TimePeriod(seconds=high_s)),
    )


def built_only(name: str, validator, built):
    """An option whose other values are documented but not built yet. The value is checked
    as before, then anything but the built one is refused: a setting that validates and
    then does nothing sends debugging the wrong way."""
    want = validator(built)

    def check(value):
        value = validator(value)
        if value != want:
            raise cv.Invalid(
                f"visonic: {name}: only {built} is built in this version. Any other value "
                "would be accepted and change nothing, so it is refused. Leave it out."
            )
        return value

    return check


def not_built(name: str, why: str):
    """An option that this version accepts in no form. Writing it at all is refused, its
    default included: the firmware has no such setting, and a line that validates and then
    does nothing sends debugging the wrong way."""

    def check(value):
        raise cv.Invalid(f"visonic: {name} is not built in this version: {why} Remove the line.")

    return check


# Merged into the `zones:`, `captures:` and `config:` blocks of the component's schema.
ZONE_OPTIONS = {
    cv.Optional(CONF_ENTITIES, default=DEFAULT_ZONE_ENTITIES): _zone_entities,
    # The pulse acts only on a slot whose shape is "trigger", and the shape needs the sensor
    # metadata table, which is not ported (vc_decoded_model.cpp: every enrolled slot is
    # kUnknown). So both keys would be accepted and change nothing.
    cv.Optional(CONF_TRIGGER_PULSE): not_built(
        "zones.trigger_pulse",
        "the firmware does not know which zones are motion, shock or glass-break sensors yet "
        "(the sensor type table is not ported), so no zone would ever pulse. Use the "
        "`Zone NN trigger` event entity.",
    ),
    cv.Optional(CONF_TRIGGER_HOLD): not_built(
        "zones.trigger_hold", "it is only read with zones.trigger_pulse, which is not built either."
    ),
    cv.Optional(CONF_DEVICE_CLASS, default="window"): _device_class,
    # Each zone slot's entities on their own ESPHome sub-device, id `visonic_zone_NN_device`,
    # named "Zone NN". The component declares one per slot itself (_zone_devices): the YAML
    # needs no `esphome: devices:` list, and one written before is still accepted. Entity
    # names stay as they are. On an existing install HA moves the registry entries over and
    # keeps their entity ids; on a fresh install HA builds the id from the device name and
    # the entity name (binary_sensor.zone_01_zone_01). Entity names are not shortened for
    # that: the unique id ends with the compiled name. The device ids are identity (HA keys a
    # sub-device on their hash): never rename.
    cv.Optional("sub_devices", default=False): cv.boolean,
    cv.Optional(CONF_OVERRIDES, default={}): cv.Schema({cv.int_range(min=1, max=64): ZONE_OVERRIDE}),
    # What Apple Home and the board's page call a zone, in place of the panel's own location
    # name. Home Assistant's names stay as they are: they are identity there.
    cv.Optional(CONF_NAMES, default={}): cv.Schema({cv.int_range(min=1, max=64): _zone_name}),
}
# None of the three reaches the firmware. What it does is fixed: say so, and refuse the line.
CAPTURE_OPTIONS = {
    cv.Optional(CONF_BACKPRESSURE): not_built(
        "captures.backpressure",
        "the firmware always paces the panel, then drops the files the cloud cannot take "
        "(pace then drop), and has no setting for it.",
    ),
    cv.Optional(CONF_REQUEST_QUEUE): not_built(
        "captures.request_queue",
        "the firmware queues no capture requests: it writes each one to the panel at once, "
        "and the panel queues a second capture itself.",
    ),
    cv.Optional(CONF_FETCH_HOLD): not_built(
        "captures.fetch_hold",
        "a finished file always stays readable for 30 s (timing row T-N08), and the firmware "
        "has no setting for it.",
    ),
}
CONFIG_OPTIONS = {
    cv.Optional(CONF_ENTITIES, default=DEFAULT_CONFIG_ENTITIES): _config_keys,
    # Opt-in per-device settings: {zone: [alias, ...]}. None by default, so they cost nothing.
    cv.Optional("zone_entities", default={}): cv.Schema({cv.int_range(min=1, max=64): _zone_settings}),
}
# Top-level options of the `visonic:` block.
TOP_OPTIONS = {
    cv.Optional(CONF_ACTIONS, default={}): cv.Schema(
        {
            cv.Optional(CONF_RESPONSE_SIZE, default=4096): cv.All(
                cv.validate_bytes, cv.int_range(min=2048, max=MAX_RESPONSE)
            ),
            cv.Optional(CONF_INLINE_WAIT, default="20s"): _period(1, 25),
        }
    ),
    cv.Optional(CONF_DIAGNOSTICS, default={}): cv.Schema(
        {
            cv.Optional(CONF_FRAME_LOG, default="none"): built_only(
                "diagnostics.frame_log", cv.one_of("none", "redacted", lower=True), "none"
            ),
            cv.Optional(CONF_EXTRA_ENTITIES, default=[]): cv.ensure_list(
                cv.one_of("trouble_detail", "panel_event", lower=True)
            ),
        }
    ),
    cv.Optional(CONF_ENTITIES, default={}): cv.Schema({_entity_key: ENTITY_OVERRIDE}),
    # Only the surface's own timing row here (T-H08). The others come with their phases.
    cv.Optional(CONF_TIMING, default={}): cv.Schema(
        {cv.Optional(CONF_PANEL_QUIET, default="60s"): _period(45, 240)}
    ),
    # Host test builds only: the fake panel model of the 6b contract test.
    cv.Optional(CONF_FAKE_PANEL, default=False): cv.boolean,
}


# ---------------------------------------------------------------------------- rules


def block_rules(config):
    """What one `visonic:` block must hold for the surface (in the component's cv.All)."""
    zones = config["zones"]
    slots = zones["slots"]
    for slot in zones[CONF_OVERRIDES]:
        if slot > slots:
            raise cv.Invalid(
                f"visonic: zones.overrides names slot {slot}, and zones.slots is {slots}",
                path=["zones", CONF_OVERRIDES],
            )
    for slot in zones[CONF_NAMES]:
        if slot > slots:
            raise cv.Invalid(
                f"visonic: zones.names names slot {slot}, and zones.slots is {slots}",
                path=["zones", CONF_NAMES],
            )
    if zones[CONF_NAMES] and "apple_home" not in config and "web" not in config:
        raise cv.Invalid(
            "visonic: zones.names is read by apple_home and web only, and this build has neither. "
            "Rename a zone's device in Home Assistant instead",
            path=["zones", CONF_NAMES],
        )
    if not ha_built():
        _no_surface(config)
    engine = config["config"]
    if CONF_ENTITIES in (CORE.raw_config or {}).get("visonic", {}).get("config", {}) and not engine["enabled"]:
        raise cv.Invalid("visonic: config.entities needs config.enabled", path=["config"])
    zone_entities = engine["zone_entities"]
    if zone_entities and not engine["enabled"]:
        raise cv.Invalid("visonic: config.zone_entities needs config.enabled", path=["config", "zone_entities"])
    for slot in zone_entities:
        if slot > slots:
            raise cv.Invalid(
                f"visonic: config.zone_entities names zone {slot}, and zones.slots is {slots}",
                path=["config", "zone_entities"],
            )
    total = len(engine[CONF_ENTITIES]) + sum(len(v) for v in zone_entities.values())
    if engine["enabled"] and total > CONFIG_ENTITY_MAX:
        raise cv.Invalid(
            f"visonic: config.entities and config.zone_entities hold {total} entities together, "
            f"at most {CONFIG_ENTITY_MAX}",
            path=["config", "zone_entities"],
        )
    if config[CONF_FAKE_PANEL] and not CORE.is_host:
        raise cv.Invalid(
            "visonic: fake_panel is the host contract test's stand-in panel. A device build "
            "never has it: it would answer for a panel that is not there.",
            path=[CONF_FAKE_PANEL],
        )
    if config[CONF_FAKE_PANEL] and not ha_built():
        raise cv.Invalid("visonic: fake_panel needs `api:` (it exists only for the Home Assistant surface)")
    if config[CONF_ACTIONS][CONF_RESPONSE_SIZE] * 4 > API_RESPONSE_LIMIT:
        raise cv.Invalid("visonic: actions.response_size must stay at or below a quarter of 65,521 bytes")
    if ha_built():
        config["_ha"] = _expand(config)
        config["_ha"]["devices"] = _zone_devices(config)
    return config


# The options that only the Home Assistant surface reads (to_code below). The surface is built
# only with `api:`; without it each would be accepted and change nothing.
SURFACE_ONLY = (
    ("panel", "exit_delay"), ("panel", "entry_delay"), ("boot", "hold"), ("boot", "hold_zone_list"),
    ("zones", "slots"), ("zones", CONF_ENTITIES), ("zones", CONF_DEVICE_CLASS), ("zones", "sub_devices"),
    ("zones", CONF_OVERRIDES), ("config", CONF_ENTITIES), ("config", "zone_entities"),
    (CONF_ACTIONS,), (CONF_DIAGNOSTICS,), (CONF_ENTITIES,), (CONF_TIMING,),
)  # fmt: skip


def _no_surface(config):
    """A build without `api:` has no surface: refuse what only the surface reads. The
    home_assistant flags may be written false (rule R20 wants them written on a device
    build); one that is on would allow something that does not exist."""
    raw = (CORE.raw_config or {}).get("visonic") or {}
    if not isinstance(raw, dict):
        return
    for keys in SURFACE_ONLY:
        node = raw
        for key in keys[:-1]:
            node = node.get(key) if isinstance(node, dict) else None
        if isinstance(node, dict) and keys[-1] in node:
            name = ".".join(keys)
            raise cv.Invalid(
                f"visonic: {name} is read by the Home Assistant surface only, which is built "
                "when the YAML has `api:`. This build has none, so the option would be accepted "
                "and change nothing. Add `api:` or remove it.",
                path=list(keys),
            )
    on = [flag for flag, value in config["home_assistant"].items() if value]
    if on:
        raise cv.Invalid(
            f"visonic: home_assistant.{on[0]} is on, and this build has no `api:`, so there is "
            "no Home Assistant surface for it to apply to. Add `api:` or set it false.",
            path=["home_assistant"],
        )


def zone_device_id(slot: int) -> str:
    return f"visonic_zone_{slot:02d}_device"


def _user_device_ids() -> set[str]:
    """The device ids the YAML itself lists under `esphome: devices:`, before validation."""
    raw = ((CORE.raw_config or {}).get("esphome") or {}).get("devices") or []
    if isinstance(raw, dict):
        raw = [raw]
    return {str(dev["id"]) for dev in raw if isinstance(dev, dict) and dev.get("id") is not None}


def _zone_devices(config) -> list:
    """One sub-device per zone slot with zones.sub_devices, declared here so the ID pass
    knows them; final_validate hands them to core's `esphome: devices:`, which registers
    them exactly as it registers a listed device. A device the YAML lists already (a YAML
    written before this, or one that sets an area) is left to the YAML: same id, same hash."""
    if not config["zones"]["sub_devices"]:
        return []
    from esphome.core import config as core_config

    DEVICE_SCHEMA = core_config.DEVICE_SCHEMA
    # ESPHome 2026.12 asks how a sub-device relates to the board. "via" is what every release
    # before it did, so nothing moves in Home Assistant.
    relation = {"relation": "via"} if hasattr(core_config, "CONF_RELATION") else {}

    listed = _user_device_ids()
    return [
        DEVICE_SCHEMA({CONF_ID: zone_device_id(slot), CONF_NAME: f"Zone {slot:02d}", **relation})
        for slot in range(1, config["zones"]["slots"] + 1)
        if zone_device_id(slot) not in listed
    ]


def _register_zone_devices(config, full) -> None:
    # Moved, not shared: each device is then declared in one place of the final config.
    ours = config["_ha"].pop("devices", [])
    if not ours:
        return
    from esphome.helpers import fnv1a_32bit_hash

    core_conf = full["esphome"]
    devices = list(core_conf.get("devices") or [])
    seen = {fnv1a_32bit_hash(dev[CONF_ID].id): dev[CONF_ID].id for dev in devices}
    for dev in ours:
        key = fnv1a_32bit_hash(dev[CONF_ID].id)
        if seen.get(key, dev[CONF_ID].id) != dev[CONF_ID].id:
            raise cv.Invalid(
                f"visonic: zone device '{dev[CONF_ID].id}' has the same hash as the device "
                f"'{seen[key]}' of esphome: devices:. Give that device another id."
            )
        seen[key] = dev[CONF_ID].id
    # A new list, not an append: the default [] of the schema may be shared.
    core_conf["devices"] = devices + ours


def final_validate(config, full):
    if not ha_built():
        return
    _register_zone_devices(config, full)
    real_panel = bool(config.get("run_master")) and "host_serial" in config
    if CORE.is_host and config[CONF_FAKE_PANEL] is False and not real_panel:
        # A host build with the API and no fake panel would hold setup for a panel that
        # cannot come. Two host builds have the API: the contract test (the fake panel) and
        # the camera end-to-end test (tests/camera), whose master meets the mock panel over
        # host_serial.
        raise cv.Invalid("visonic: a host build with `api:` is the contract test and needs fake_panel: true")
    endpoint = config["captures"]["endpoint"]
    if CORE.is_esp32 and endpoint["enabled"]:
        from esphome.components import socket

        # The listener, one client and the server's control socket.
        socket.consume_sockets(3, "visonic.capture")(config)


# ---------------------------------------------------------------------------- entity configs


def _schema_entity(schema, name: str, eid: str, extra: dict | None = None) -> dict:
    conf = {CONF_NAME: name, CONF_ID: eid}
    conf.update(extra or {})
    return schema(conf)


def _override(config, key: str) -> dict:
    return dict(config[CONF_ENTITIES].get(key, {}))


def _expand(config) -> dict:
    """Run each platform's own schema over every generated entity, so ids are declared and
    names checked the normal way (spike B2, the hub's `_expand`)."""
    from esphome.components import alarm_control_panel, binary_sensor, button, event, select, sensor, switch, text_sensor

    HaAlarm, HaBypassSwitch, HaConfigSelect, HaConfigSwitch, HaRefreshButton = _classes()

    out: dict = {"panel": {}, "zones": [], "config": []}
    out["alarm"] = _schema_entity(
        alarm_control_panel.alarm_control_panel_schema(HaAlarm), "Alarm", "visonic_alarm", _override(config, "alarm")
    )
    cloud = config["cloud"]["enabled"]
    extras = config[CONF_DIAGNOSTICS][CONF_EXTRA_ENTITIES]
    for key, name, kind, dclass, category, _ent, when in PANEL_ENTITIES:
        if when == "cloud" and not cloud:
            continue
        if when == "trouble_detail" and "trouble_detail" not in extras:
            continue
        kw = {}
        if category:
            kw["entity_category"] = category
        if dclass and kind == "binary":
            kw["device_class"] = dclass
        if kind == "binary":
            schema = binary_sensor.binary_sensor_schema(**kw)
        elif kind == "text":
            schema = text_sensor.text_sensor_schema(**kw)
        else:
            schema = sensor.sensor_schema(accuracy_decimals=0, **kw)
        out["panel"][key] = _schema_entity(schema, name, f"visonic_{key}", _override(config, key))
    if config["config"]["enabled"]:
        out["refresh"] = _schema_entity(
            button.button_schema(HaRefreshButton, entity_category="config"),
            "Refresh panel config",
            "visonic_refresh_config",
            _override(config, "refresh_config"),
        )
        for index, key in enumerate(config["config"][CONF_ENTITIES]):
            name, is_switch = CONFIG_ENTITIES[key]
            schema = (
                switch.switch_schema(HaConfigSwitch, entity_category="config")
                if is_switch
                else select.select_schema(HaConfigSelect, entity_category="config")
            )
            out["config"].append(
                {"index": index, "key": key, "switch": is_switch, "conf": _schema_entity(schema, name, f"visonic_{key.lower()}")}
            )
        # Per-device settings: on the zone's own device page with zones.sub_devices.
        for slot, aliases in sorted(config["config"]["zone_entities"].items()):
            for alias in aliases:
                label, is_switch = ZONE_SETTINGS[alias]
                schema = (
                    switch.switch_schema(HaConfigSwitch, entity_category="config")
                    if is_switch
                    else select.select_schema(HaConfigSelect, entity_category="config")
                )
                extra = {"device_id": zone_device_id(slot)} if config["zones"]["sub_devices"] else {}
                out["config"].append(
                    {
                        "index": len(out["config"]),
                        "key": f"zone:{slot}:{alias}",
                        "switch": is_switch,
                        "conf": _schema_entity(schema, f"Zone {slot:02d} {label}", f"visonic_zone_{slot:02d}_{alias}", extra),
                    }
                )
    if "panel_event" in extras:
        out["panel_event"] = _schema_entity(event.event_schema(event.Event), "Panel event", "visonic_panel_event")

    zones = config["zones"]
    keys = zones[CONF_ENTITIES]
    bypass = config["home_assistant"]["allow_bypass"]
    for slot in range(1, zones["slots"] + 1):
        over = zones[CONF_OVERRIDES].get(slot, {})
        dclass = over.get(CONF_DEVICE_CLASS, zones[CONF_DEVICE_CLASS])
        hidden = {CONF_DISABLED_BY_DEFAULT: True} if over.get(CONF_DISABLED_BY_DEFAULT) else {}
        if zones["sub_devices"]:
            hidden = {**hidden, "device_id": zone_device_id(slot)}
        zone = {}
        prefix = f"Zone {slot:02d}"
        zid = f"visonic_zone_{slot:02d}"
        zone["state"] = _schema_entity(
            binary_sensor.binary_sensor_schema(device_class=dclass), prefix, f"{zid}_state", hidden
        )
        if "trigger" in keys:
            zone["trigger"] = _schema_entity(event.event_schema(event.Event), f"{prefix} trigger", f"{zid}_trigger", hidden)
        if bypass:
            zone["bypass"] = _schema_entity(
                switch.switch_schema(HaBypassSwitch, entity_category="config"), f"{prefix} bypass", f"{zid}_bypass", hidden
            )
        if "battery_low" in keys:
            zone["battery_low"] = _schema_entity(
                binary_sensor.binary_sensor_schema(device_class="battery", entity_category="diagnostic"),
                f"{prefix} battery low",
                f"{zid}_battery_low",
                hidden,
            )
        if "trouble" in keys:
            zone["trouble"] = _schema_entity(
                binary_sensor.binary_sensor_schema(device_class="problem", entity_category="diagnostic"),
                f"{prefix} trouble",
                f"{zid}_trouble",
                hidden,
            )
        if "tamper" in keys:
            zone["tamper"] = _schema_entity(
                binary_sensor.binary_sensor_schema(device_class="tamper", entity_category="diagnostic"),
                f"{prefix} tamper",
                f"{zid}_tamper",
                hidden,
            )
        out["zones"].append(zone)
    return out


def entity_count(config) -> dict:
    gen = config["_ha"]
    counts = {"alarm": 1}
    kinds = {row[0]: row[2] for row in PANEL_ENTITIES}
    for key in gen["panel"]:
        counts[kinds[key]] = counts.get(kinds[key], 0) + 1
    if "refresh" in gen:
        counts["button"] = counts.get("button", 0) + 1
    for _item in gen["config"]:
        counts["config"] = counts.get("config", 0) + 1
    if "panel_event" in gen:
        counts["event"] = counts.get("event", 0) + 1
    for zone in gen["zones"]:
        for key in zone:
            kind = {"state": "binary", "trigger": "event", "bypass": "switch"}.get(key, "binary")
            counts[kind] = counts.get(kind, 0) + 1
    return counts


# ---------------------------------------------------------------------------- code


def _bool(value: bool) -> str:
    return "true" if value else "false"


def _direct(config, block) -> str:
    """CommandFlags::Direct of `apple_home:` or `web:`, all off without the block."""
    flags = config.get(block, {})
    names = ("allow_arm", "allow_disarm", "allow_bypass", "allow_mute", "allow_capture_request")
    return "{" + ", ".join(_bool(bool(flags.get(name))) for name in names) + "}"


async def to_code(hub, config):
    """Generate the surface. `hub` is the VisonicHub variable."""
    if not ha_built():
        return
    from esphome.components import alarm_control_panel, binary_sensor, button, event, select, sensor, switch, text_sensor

    gen = config["_ha"]
    ha = cg.new_Pvariable(ID("visonic_ha", is_declaration=True, type=HaSurface))
    cg.add(hub.set_ha(ha))
    zones = config["zones"]
    slots = zones["slots"]
    cg.add_define("USE_VISONIC_HA")
    cg.add_define("VISONIC_HA_SLOTS", slots)
    cg.add_define("VISONIC_HA_CONFIG_ENTITIES", max(1, len(gen["config"])))
    # Component-owned actions that answer with data, and events fired from C++ (spike B2 D4, E1).
    cg.add_define("USE_API_USER_DEFINED_ACTION_RESPONSES")
    cg.add_define("USE_API_USER_DEFINED_ACTION_RESPONSES_JSON")
    cg.add_define("USE_API_HOMEASSISTANT_SERVICES")

    ha_flags = config["home_assistant"]
    cloud = config["cloud"]
    engine = config["config"]
    endpoint = config["captures"]["endpoint"]
    flags = (
        f"vcore::CommandFlags{{{_bool(ha_flags['allow_arm'])}, {_bool(ha_flags['allow_disarm'])}, "
        f"{_bool(ha_flags['allow_bypass'])}, {_bool(ha_flags['allow_mute'])}, {_bool(ha_flags['allow_panic'])}, "
        f"{_bool(ha_flags['allow_siren'])}, {_bool(ha_flags['allow_capture_request'])}, "
        f"{_bool(cloud['allow_arm'])}, {_bool(cloud['allow_mute'])}, {_direct(config, 'apple_home')}, "
        f"{_direct(config, 'web')}}}"
    )
    cg.add(ha.set_flags(cg.RawExpression(flags)))
    keys = zones[CONF_ENTITIES]
    extras = config[CONF_DIAGNOSTICS][CONF_EXTRA_ENTITIES]
    options = {
        "slots": slots,
        "zone_state": "state" in keys,
        "zone_trigger": "trigger" in keys,
        "zone_battery_low": "battery_low" in keys,
        "zone_trouble": "trouble" in keys,
        "zone_tamper": "tamper" in keys,
        # zones.trigger_pulse is not built (ZONE_OPTIONS): the surface's pulse stays off.
        "trigger_pulse": False,
        "arm_home_instant": ha_flags["arm_home_instant"],
        "arm_away_instant": ha_flags["arm_away_instant"],
        "hold_ms": config["boot"]["hold"].total_milliseconds,
        "hold_zone_list_ms": config["boot"]["hold_zone_list"].total_milliseconds,
        "panel_quiet_ms": config[CONF_TIMING][CONF_PANEL_QUIET].total_milliseconds,
        "inline_wait_ms": config[CONF_ACTIONS][CONF_INLINE_WAIT].total_milliseconds,
        "cloud_enabled": cloud["enabled"],
        "config_enabled": engine["enabled"],
        "config_allow_write": engine["allow_write"],
        "config_allow_enrol": engine["allow_enrol"],
        "endpoint_enabled": endpoint["enabled"],
        "trouble_detail": "trouble_detail" in extras,
        "panel_event": "panel_event" in extras,
        "config_entity_count": len(gen["config"]),
        "exit_delay_s": _delay_s(config["panel"].get("exit_delay")),
        "entry_delay_s": _delay_s(config["panel"].get("entry_delay")),
    }
    lines = ["esphome::visonic::SurfaceOptions visonic_ha_options;"]
    for key, value in options.items():
        rendered = _bool(value) if isinstance(value, bool) else str(int(value))
        lines.append(f"visonic_ha_options.{key} = {rendered};")
    lines.append(f"{ha}->set_options(visonic_ha_options);")
    cg.add(cg.RawStatement("{\n  " + "\n  ".join(lines) + "\n}"))
    size = config[CONF_ACTIONS][CONF_RESPONSE_SIZE]
    cg.add_global(cg.RawStatement(f"static char visonic_ha_response[{size}];"))
    cg.add(ha.set_response_buffer(cg.RawExpression("visonic_ha_response"), size))
    if endpoint["enabled"]:
        cg.add(ha.set_endpoint_port(endpoint[CONF_PORT]))
        if CORE.is_esp32:
            from esphome.components.esp32 import include_builtin_idf_component

            include_builtin_idf_component("esp_http_server")
            cg.add_define("USE_VISONIC_CAPTURE_ENDPOINT")
    if config[CONF_FAKE_PANEL]:
        cg.add_define("USE_VISONIC_FAKE_PANEL")
        cg.add(ha.set_fake_panel(True))

    features = 0
    if ha_flags["allow_arm"]:
        features |= 1 | 2  # ARM_HOME, ARM_AWAY
    if ha_flags["allow_siren"]:
        features |= 8  # TRIGGER
    alarm = await alarm_control_panel.new_alarm_control_panel(gen["alarm"])
    cg.add(alarm.set_surface(ha, features))
    cg.add(ha.set_alarm(alarm))

    ent_of = {row[0]: row[5] for row in PANEL_ENTITIES}
    kind_of = {row[0]: row[2] for row in PANEL_ENTITIES}
    for key, conf in gen["panel"].items():
        ent = cg.RawExpression(f"esphome::visonic::Ent::{ent_of[key]}")
        if kind_of[key] == "binary":
            var = await binary_sensor.new_binary_sensor(conf)
            cg.add(ha.set_binary(ent, var))
        elif kind_of[key] == "text":
            var = await text_sensor.new_text_sensor(conf)
            cg.add(ha.set_text(ent, var))
        else:
            var = await sensor.new_sensor(conf)
            cg.add(ha.set_sensor(ent, var))
    if "refresh" in gen:
        var = await button.new_button(gen["refresh"])
        cg.add(var.set_surface(ha))
    for item in gen["config"]:
        index, key, is_switch, conf = item["index"], item["key"], item["switch"], item["conf"]
        if is_switch:
            var = await switch.new_switch(conf)
            cg.add(ha.set_config_switch(index, key, var))
        else:
            # The options are set at boot from the settings table that was linked.
            var = await select.new_select(conf, options=[])
            cg.add(ha.set_config_select(index, key, var))
        cg.add(var.set_surface(ha, index))
    if "panel_event" in gen:
        var = await event.new_event(gen["panel_event"], event_types=["panel_event"])
        cg.add(ha.set_panel_event(var))
    for slot, zone in enumerate(gen["zones"], start=1):
        for key, conf in zone.items():
            if key == "trigger":
                var = await event.new_event(conf, event_types=["triggered"])
                cg.add(ha.set_zone_event(slot, var))
            elif key == "bypass":
                var = await switch.new_switch(conf)
                cg.add(var.set_surface(ha, slot))
                cg.add(ha.set_zone_bypass(slot, var))
            else:
                var = await binary_sensor.new_binary_sensor(conf)
                zkey = cg.RawExpression(f"static_cast<esphome::visonic::ZoneKey>({ZONE_KEY_INDEX[key]})")
                cg.add(ha.set_zone_binary(slot, zkey, var))

    counts = entity_count(config)
    total = sum(counts.values())
    ram = sum(RAM_EACH.get(kind, 40) * n for kind, n in counts.items())
    import logging

    logging.getLogger(__name__).info(
        "visonic Home Assistant surface: %d entities compiled (%s), about %d bytes of static RAM for them, "
        "a %d byte response buffer",
        total,
        ", ".join(f"{kind} {n}" for kind, n in sorted(counts.items())),
        ram,
        size,
    )
