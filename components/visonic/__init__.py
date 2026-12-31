"""visonic: the ESPHome adapter for the portable core in `visonic_core`.

This is the only component that includes ESPHome headers. It wires the core's interfaces
(clock, random, log, store, serial port, TCP client, HTTPS jobs) to ESPHome and drives
`Core::tick` from `loop()`. Contracts: docs/design/core-contracts.md.

THE SCHEMA is the one of docs/design/yaml-schema.md, section 3, as far as the build rules
need it. Every option it accepts reaches the firmware (yaml-schema.md section 3.10 traces
each one). An option that is documented but not built is refused when it is written, or
accepts only the value the firmware has (ha_codegen.not_built, ha_codegen.built_only): a
line that validates and then does nothing is never accepted in silence. Names are those of
docs/design/INDEX.md section 8.

THE BUILD RULES are R1 to R25 of docs/design/yaml-schema.md section 2 and the checks a to m
of docs/design/safety-gates.md section 5. R23 is new here (a build secret on a device build
comes through !secret) and is not in that document yet. Each is enforced in final validation, or in the
schema where one block is enough to decide. `make validate` holds an accepted and a refused
YAML for every one of them (tests/esphome/validate/).

BUILD SECRETS: `panel.download_code`, `panel.user_code`, `panel.panel_id`,
`cloud.encryption_key` and `captures.endpoint.token`. A secret is taken out of the
configuration BEFORE anything looks at it, whatever it is (text, a number, anything), and
is kept beside it. `(hidden)` stands in its place. So nothing ESPHome prints or writes
from the configuration can hold it, valid or refused: not `esphome config`, not the block
ESPHome shows under a validation error, not the comment block ESPHome puts into main.cpp,
not a log line. On a device build a secret must be written as `!secret name` (rule R23). It reaches C++ as data in
one generated source file, `visonic_secrets.cpp`, and never as a compiler flag. No message
of this component repeats a secret's value. `make secrets-proof` builds twice with
different secrets and shows that nothing else in the build differs.

The panel settings table is generated here. `panel.maps` lists the maps to bake in and
`panel.map_variant` says whether display text goes in too. Each name is checked against
third_party/visonic-maps while the configuration is read. Code generation runs
tools/mapgen and writes the table to the top of the build's src/ directory.
"""

import importlib.util
import ipaddress
import logging
from pathlib import Path
import re
import sys

import esphome.codegen as cg
from esphome.components import uart
import esphome.config_validation as cv
from esphome.const import (
    CONF_ADDRESS,
    CONF_DEBUG,
    CONF_ID,
    CONF_LEVEL,
    CONF_MODE,
    CONF_PORT,
    CONF_REBOOT_TIMEOUT,
    CONF_RX_BUFFER_SIZE,
    CONF_TX_BUFFER_SIZE,
    CONF_UART_ID,
)
from esphome.core import CORE
import esphome.final_validate as fv
from esphome.helpers import write_file_if_changed

from . import ha_codegen

_LOGGER = logging.getLogger(__name__)

CODEOWNERS = ["@chrisns"]
def _serves_directly() -> bool:
    """Does the YAML have `apple_home:` or `web:`? Read before validation, for AUTO_LOAD."""
    raw = (CORE.raw_config or {}).get("visonic")
    return isinstance(raw, dict) and (CONF_APPLE_HOME in raw or CONF_WEB in raw)


def AUTO_LOAD():
    return [*_auto_load(), *(["visonic_home"] if _serves_directly() else [])]


def _auto_load():
    # The entity platforms and json come with the Home Assistant surface, which is built
    # when the YAML has `api:` (ha_codegen.py). Host builds without it stay as they were.
    if ha_codegen.ha_built():
        return ["visonic_core", "alarm_control_panel", "binary_sensor", "button", "event", "json",
                "select", "sensor", "switch", "text_sensor"]  # fmt: skip
    return ["visonic_core"]

# Host-only options of the skeleton. They are not part of the device schema.
CONF_HOST_SERIAL = "host_serial"
CONF_HTTPS_STUB_PORT = "https_stub_port"
CONF_SELF_TEST = "self_test"
CONF_RUN_MASTER = "run_master"
CONF_TIME_SYNC = "time_sync"
CONF_BUILD_LAYOUT_PROBE = "build_layout_probe"

CONF_PANEL = "panel"
CONF_TYPE = "type"
CONF_MAPS = "maps"
CONF_MAP_VARIANT = "map_variant"
CONF_DOWNLOAD_CODE = "download_code"
CONF_USER_CODE = "user_code"
CONF_PANEL_ID = "panel_id"
CONF_BAUD = "baud"
CONF_EXIT_DELAY = "exit_delay"
CONF_ENTRY_DELAY = "entry_delay"
CONF_BOOT = "boot"
CONF_HOLD = "hold"
CONF_HOLD_ZONE_LIST = "hold_zone_list"
CONF_ZONES = "zones"
CONF_SLOTS = "slots"
CONF_CAPTURES = "captures"
CONF_SLOT_SIZE = "slot_size"
CONF_ENDPOINT = "endpoint"
CONF_ENABLED = "enabled"
CONF_TOKEN = "token"
CONF_HOME_ASSISTANT = "home_assistant"
CONF_CLOUD = "cloud"
CONF_DRY_RUN = "dry_run"
CONF_HOST = "host"
CONF_HTTPS_PORT = "https_port"
CONF_TLS_VERIFY = "tls_verify"
CONF_CA_CERTIFICATE = "ca_certificate"
CONF_ENCRYPTION_KEY = "encryption_key"
CONF_LTE = "lte"
CONF_UPDATE_NEEDS_PANEL = "update_needs_panel"
CONF_LINK_GRACE = "link_grace"
CONF_FAIL_AFTER = "fail_after"
CONF_RETURN_AFTER = "return_after"
CONF_CONFIG = "config"
CONF_ADVANCED = "advanced"
CONF_BENCH = "bench"
CONF_ACK_POLICY = "ack_policy"
CONF_IMAGE_ACK = "image_ack"
CONF_APPLE_HOME = "apple_home"
CONF_WEB = "web"
CONF_SETUP_CODE = "setup_code"
CONF_PASSWORD = "password"
CONF_NAME = "name"

# Every allow flag is off unless the YAML turns it on.
HA_ALLOW_FLAGS = (
    "allow_arm", "allow_disarm", "allow_bypass", "allow_mute", "allow_panic", "allow_siren",
    "allow_capture_request",
)  # fmt: skip
# allow_code_reads: the cloud may be sent settings and memory that hold codes. allow_mute:
# the cloud may silence a sounding alarm. All six reach the cloud role (set_cloud).
CLOUD_ALLOW_FLAGS = ("allow_arm", "allow_write", "allow_download", "allow_images", "allow_code_reads", "allow_mute")
CONFIG_ALLOW_FLAGS = ("allow_write", "allow_enrol")
# Apple Home, and the board's own page: flags of their own (G-N26). allow_pictures: the newest
# picture of each camera is kept in RAM for whoever is let in. Neither can sound an alarm.
APPLE_HOME_ALLOW_FLAGS = ("allow_arm", "allow_disarm", "allow_bypass", "allow_capture_request", "allow_pictures")
WEB_ALLOW_FLAGS = (
    "allow_arm", "allow_disarm", "allow_bypass", "allow_mute", "allow_capture_request", "allow_pictures",
    "allow_write", "allow_enrol",
)  # fmt: skip
# Not gates: how the entity's two arm commands are sent.
HA_OPTIONS = ("arm_home_instant", "arm_away_instant")

MODE_MASTER = "master"
MODE_OBSERVER = "observer"

# The panel UART's driver rings. Receive: the 2048 bytes the design counts on (about half a
# second at 38400 baud). Transmit: room for the longest frame (266 bytes) and more.
MIN_RX_BUFFER = 2048
MIN_TX_BUFFER = 512
BOOT_BAUD = 9600

visonic_ns = cg.esphome_ns.namespace("visonic")
VisonicHub = visonic_ns.class_("VisonicHub", cg.Component)

# The table generator lives in this repo, beside the components directory. An external
# component is always used from a checkout of the whole repo, so the path holds.
MAPGEN_DIR = Path(__file__).resolve().parents[2] / "tools" / "mapgen"
MAP_TABLE = "visonic_map_table"


def _mapgen():
    """tools/mapgen/mapgen.py, loaded by path. It is standard library only."""
    name = "visonic_mapgen"
    if name not in sys.modules:
        source = MAPGEN_DIR / "mapgen.py"
        if not source.is_file():
            raise cv.Invalid(
                f"visonic: the settings table generator is missing ({source}). The component "
                "must be used from a checkout of the whole repository: it needs tools/mapgen "
                "and third_party/visonic-maps."
            )
        spec = importlib.util.spec_from_file_location(name, source)
        module = importlib.util.module_from_spec(spec)
        sys.modules[name] = module
        try:
            spec.loader.exec_module(module)
        except Exception:
            del sys.modules[name]
            raise
    return sys.modules[name]


def _map_name(value):
    """One entry of panel.maps: a map that third_party/visonic-maps holds."""
    value = cv.string_strict(value)
    problems = _mapgen().check_names([value])
    if problems:
        raise cv.Invalid(
            f"{problems[0]} `panel.maps` lists settings maps by name, one per panel version "
            "this firmware should know. `python3 tools/mapgen/mapgen.py --list` prints them all."
        )
    return value


# The PowerMaster models and their panel type numbers (pyvisonic pmPanelType). A PowerMaster-33
# reports type 10 or 15; both behave the same. PowerMax panels (types 0 to 6) are out of scope.
PANEL_TYPES = {
    "powermaster_10": 7,
    "powermaster_30": 8,
    "powermaster_33": 10,
    "powermaster_360": 13,
    "powermaster_360r": 16,
}
# The maps baked in when panel.maps is not set. Only the PowerMaster-30 map has run on a real
# panel; for other models list your panel's own map (pmax_<type>_<revision>), which the
# firmware names in its log when it finds none.
DEFAULT_MAPS = {"powermaster_30": ["pmax_8_63"]}


def _panel_default_maps(panel):
    if CONF_MAPS not in panel:
        panel[CONF_MAPS] = list(DEFAULT_MAPS.get(panel[CONF_TYPE], []))
    return panel


def _map_list(value):
    value = cv.ensure_list(_map_name)(value)
    for name in value:
        if value.count(name) > 1:
            raise cv.Invalid(f"{name} is listed twice")
    return value


# ---------------------------------------------------------------------------- build secrets

# What stands in the checked configuration where a secret was. It is all ESPHome ever sees.
HIDDEN = "(hidden)"
_DATA_KEY = "visonic"

SECRET_DOWNLOAD_CODE = "panel.download_code"
SECRET_USER_CODE = "panel.user_code"
SECRET_PANEL_ID = "panel.panel_id"
SECRET_ENCRYPTION_KEY = "cloud.encryption_key"
SECRET_TOKEN = "captures.endpoint.token"
SECRET_SETUP_CODE = "apple_home.setup_code"
SECRET_WEB_PASSWORD = "web.password"


# Where each secret sits in the block.
SECRET_PLACES = {
    SECRET_DOWNLOAD_CODE: (CONF_PANEL, CONF_DOWNLOAD_CODE),
    SECRET_USER_CODE: (CONF_PANEL, CONF_USER_CODE),
    SECRET_PANEL_ID: (CONF_PANEL, CONF_PANEL_ID),
    SECRET_ENCRYPTION_KEY: (CONF_CLOUD, CONF_ENCRYPTION_KEY),
    SECRET_TOKEN: (CONF_CAPTURES, CONF_ENDPOINT, CONF_TOKEN),
    SECRET_SETUP_CODE: (CONF_APPLE_HOME, CONF_SETUP_CODE),
    SECRET_WEB_PASSWORD: (CONF_WEB, CONF_PASSWORD),
}


def _secrets() -> dict:
    """The secrets of this run, by option path. Kept in CORE.data, which ESPHome clears
    between configurations and never writes anywhere."""
    return CORE.data.setdefault(_DATA_KEY, {}).setdefault("secrets", {})


def _taken() -> dict:
    """What was taken out of the block before validation, by option path: the value as
    the YAML loader made it, and how it was written."""
    return CORE.data.setdefault(_DATA_KEY, {}).setdefault("taken", {})


def _written_as(value) -> str:
    """How the YAML wrote this value: "secret" for `!secret name`, "env" for `!env_var`,
    "literal" for anything else, and for a value whose place in a file is not known.

    This reads the YAML text at the place the loader says the value came from. ESPHome's
    own `is_secret` cannot answer the question: it goes by the value, so a literal that
    happens to equal something in the secrets file counts as a secret there.
    """
    mark = getattr(getattr(value, "esp_range", None), "start_mark", None)
    if mark is None:
        return "literal"
    try:
        line = Path(mark.document).read_text(encoding="utf-8").splitlines()[mark.line]
    except (OSError, IndexError, UnicodeDecodeError, TypeError):
        return "literal"
    text = line[mark.column :].lstrip()
    if text.startswith("!secret ") or text.startswith("!secret\t"):
        return "secret"
    if text.startswith("!env_var"):
        return "env"
    return "literal"


def _take_secrets(value):
    """The first thing done to a `visonic:` block: every secret leaves it.

    The mapping is changed in place, because ESPHome prints that same mapping under a
    validation error. Whatever stood there (text, a number that YAML read from unquoted
    digits, anything else) is kept aside with how it was written, and `(hidden)` takes
    its place. The checks of shape and of origin come later and work on what was kept.
    """
    if isinstance(value, list):
        # Refused by R16 next, and ESPHome prints the list under the refusal: each entry
        # loses its secrets first.
        for entry in value:
            _take_secrets(entry)
        return value
    if not isinstance(value, dict):
        return value
    for path, keys in SECRET_PLACES.items():
        node = value
        for key in keys[:-1]:
            node = node.get(key) if isinstance(node, dict) else None
        if not isinstance(node, dict) or keys[-1] not in node:
            continue
        raw = node[keys[-1]]
        if isinstance(raw, str) and raw == HIDDEN and path in _taken():
            continue  # taken before, in this run
        _taken()[path] = (raw, _written_as(raw))
        # Keep the place in the file, so that an error still points at the right line.
        from esphome import yaml_util

        node[keys[-1]] = yaml_util.make_data_base(HIDDEN, raw) if hasattr(raw, "esp_range") else HIDDEN
    return value


# The placeholders examples/secrets.example.yaml ships, by secret, compared after
# upper-casing. Copied as they are, the token would let anyone who read the example in, and
# an all-zero key is no key. panel.panel_id 000000 is refused only with the cloud on
# (_cross_rules): nothing else reads the id.
EXAMPLE_PLACEHOLDER = "the placeholder from examples/secrets.example.yaml"
PLACEHOLDERS = {
    SECRET_DOWNLOAD_CODE: ("XXXX",),
    SECRET_USER_CODE: ("XXXX",),
    SECRET_TOKEN: ("REPLACE-WITH-A-LONG-RANDOM-TOKEN",),
    SECRET_SETUP_CODE: ("XXX-XX-XXX",),
    SECRET_WEB_PASSWORD: ("REPLACE-WITH-A-LONG-PASSWORD",),
    SECRET_ENCRYPTION_KEY: ("0" * 32, "0" * 48, "0" * 64),
}
PANEL_ID_PLACEHOLDER = "000000"


def _secret(path: str, pattern: str, shape: str, normalise=None, refuse=None):
    """A validator for one secret: check its shape and where it came from, keep it.

    It is given `(hidden)`: the value itself was taken out by _take_secrets. The refusal
    never repeats the value, whatever was wrong with it. A placeholder of the example
    secrets file is refused before the shape, so that the message says what to do.
    `refuse`: (value, message) pairs of values that have the shape and still cannot work.
    """
    matcher = re.compile(pattern)

    def validator(value):
        if path in _secrets() and value == HIDDEN:
            return HIDDEN  # checked before, in this run
        if path not in _taken() or value != HIDDEN:
            raise cv.Invalid(
                f"{path} was not taken out of the configuration before it was checked. This is "
                "a fault in the component, not in the YAML. The value is not shown here."
            )
        raw, written = _taken()[path]
        # R18: the mirror image on host. A test binary is built from dummy values that
        # stand in the YAML, never from a secrets file or the environment.
        if CORE.is_host and written != "literal":
            raise cv.Invalid(
                f"{path}: a host build must not use !secret or !env_var. Host builds carry "
                "dummy literal values only, so that no real secret can reach a test "
                "binary. The value is not shown here."
            )
        # R23: on a device build a secret is never written in the YAML itself. The device
        # YAML is kept in a repository, and the secrets file is not.
        if not CORE.is_host and written != "secret":
            raise cv.Invalid(
                f"{path} must come from the secrets file on a device build: write "
                f"`!secret <name>` and put the value in secrets.yaml. A value written in the "
                "YAML itself (or taken from a substitution or the environment) is refused, "
                "so that no code lands in a file that is shared. The value is not shown here."
            )
        if not isinstance(raw, str):
            raise cv.Invalid(
                f"{path} must be written as text: {shape}. A number in YAML loses leading "
                "zeros and may be read in another base. Put the value in quotes, in the "
                "secrets file as well. The value is not shown here."
            )
        text = raw.strip()
        if text.upper() in PLACEHOLDERS.get(path, ()):
            raise cv.Invalid(
                f"{path} is {EXAMPLE_PLACEHOLDER}. Replace it in secrets.yaml with your own "
                f"value: {shape}. The value is not shown here."
            )
        if matcher.fullmatch(text) is None:
            raise cv.Invalid(f"{path} must be {shape}. The value is not shown here.")
        for value, message in refuse or ():
            if text.upper() == value:
                raise cv.Invalid(f"{path} {message} The value is not shown here.")
        _secrets()[path] = normalise(text) if normalise is not None else text
        return HIDDEN

    return validator


def _loopback_address(text: str) -> bool:
    """A dotted IPv4 address in 127.0.0.0/8 and nothing else, as vcore::is_loopback_ipv4."""
    if re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}", text) is None:
        return False
    try:
        return ipaddress.IPv4Address(text).is_loopback
    except ValueError:
        return False


def _host_name(value):
    value = cv.string_strict(value)
    if not value or any(ch.isspace() for ch in value):
        raise cv.Invalid("cloud.host is a host name or an IPv4 address, with no spaces")
    return value


def _is_address(value) -> bool:
    try:
        ipaddress.ip_address(str(value))
    except ValueError:
        return False
    return True


def _one_block(value):
    """R16: one panel line, so one `visonic:` block."""
    if isinstance(value, list):
        raise cv.Invalid(
            "visonic: one `visonic:` block only. A device has one panel line, and the block "
            "is a mapping, not a list."
        )
    return value


def _flags(names):
    return {cv.Optional(flag, default=False): cv.boolean for flag in names}


def _duration(low: str, high: str):
    return cv.All(
        cv.positive_time_period_milliseconds,
        cv.Range(min=cv.TimePeriod(**_period(low)), max=cv.TimePeriod(**_period(high))),
    )


def _period(text: str) -> dict:
    number, unit = int(text[:-1]), text[-1]
    return {"seconds": number} if unit == "s" else {"minutes": number}


def _capture_slots(value):
    # 0 (every capture acknowledged and dropped) is documented but not built: the arena
    # keeps one slot and pictures are still stored and published.
    value = cv.int_(value)
    if value == 0:
        raise cv.Invalid(
            "visonic: captures.slots: 0 is not built in this version. The firmware would "
            "still keep one slot and store every picture. Use 2 to 8."
        )
    return value


def _block_rules(config):
    """What one `visonic:` block must hold, whatever the rest of the YAML says."""
    observer = config[CONF_MODE] == MODE_OBSERVER
    panel = config[CONF_PANEL]
    cloud = config[CONF_CLOUD]
    engine = config[CONF_CONFIG]
    captures = config[CONF_CAPTURES]
    endpoint = captures[CONF_ENDPOINT]

    # The two codes are build secrets and there is no default for either (R-03, S6). An
    # observer sends nothing, so it needs neither.
    if not observer:
        for key, what in (
            (CONF_DOWNLOAD_CODE, "the panel's download code, 4 hex digits"),
            (CONF_USER_CODE, "one of the panel's own user codes, 4 digits"),
        ):
            if key not in panel:
                raise cv.Invalid(
                    f"panel.{key} is required: {what}. It is a build secret: give it with "
                    "!secret. There is no default and the firmware never guesses a code.",
                    path=[CONF_PANEL],
                )

    # R19: an observer has no transmit function, so nothing it could be allowed to send.
    if observer:
        on = [f"home_assistant.{flag}" for flag in HA_ALLOW_FLAGS if config[CONF_HOME_ASSISTANT][flag]]
        on += [f"cloud.{flag}" for flag in CLOUD_ALLOW_FLAGS if cloud[flag]]
        on += [f"config.{flag}" for flag in CONFIG_ALLOW_FLAGS if engine[flag]]
        on += [key for key in (CONF_APPLE_HOME, CONF_WEB) if key in config]
        if on:
            raise cv.Invalid(
                f"mode: observer cannot send anything, and {', '.join(on)} is on. An "
                "observer build has every allow flag off."
            )
        if cloud[CONF_ENABLED]:
            raise cv.Invalid(
                "mode: observer cannot serve the cloud: cloud.enabled must be false in an "
                "observer build."
            )

    # The cloud role: nothing about where it dials has a default (plan core contract 6).
    if cloud[CONF_ENABLED]:
        for key in (CONF_HOST, CONF_PORT, CONF_HTTPS_PORT, CONF_TLS_VERIFY):
            if key not in cloud:
                raise cv.Invalid(
                    f"cloud.{key} is required when cloud.enabled is true. It has no default.",
                    path=[CONF_CLOUD],
                )
        if CONF_PANEL_ID not in panel:
            raise cv.Invalid(
                "panel.panel_id is required when cloud.enabled is true: 6 hex digits, a build "
                "secret.",
                path=[CONF_PANEL],
            )
        if _secrets().get(SECRET_PANEL_ID) == PANEL_ID_PLACEHOLDER:
            raise cv.Invalid(
                f"panel.panel_id is {EXAMPLE_PLACEHOLDER}. Replace it in secrets.yaml with "
                "your panel's own id (6 hex digits) before the cloud role speaks as it. The "
                "value is not shown here.",
                path=[CONF_PANEL],
            )
        if cloud[CONF_TLS_VERIFY] == "ca" and CONF_CA_CERTIFICATE not in cloud:
            raise cv.Invalid("cloud.tls_verify: ca needs cloud.ca_certificate", path=[CONF_CLOUD])
        # fixc (review 2, M4): with ca the certificate is checked against cloud.host, and the
        # service's certificate names a host, not an address.
        if cloud[CONF_TLS_VERIFY] == "ca":
            if _is_address(cloud[CONF_HOST]):
                raise cv.Invalid(
                    "cloud.tls_verify: ca needs cloud.host to be the host name the certificate "
                    "carries, not an address",
                    path=[CONF_CLOUD],
                )
            if "-----BEGIN CERTIFICATE-----" not in cloud[CONF_CA_CERTIFICATE]:
                raise cv.Invalid(
                    "cloud.ca_certificate must be one PEM certificate "
                    "(-----BEGIN CERTIFICATE-----)",
                    path=[CONF_CLOUD],
                )
    elif CONF_LTE in cloud:
        raise cv.Invalid(
            "cloud.lte needs cloud.enabled: LTE carries the control centre's traffic and nothing else.",
            path=[CONF_CLOUD],
        )
    elif cloud[CONF_DRY_RUN]:
        raise cv.Invalid("cloud.dry_run needs cloud.enabled", path=[CONF_CLOUD])
    if cloud["allow_images"] and captures[CONF_SLOTS] == 0:
        raise cv.Invalid("cloud.allow_images needs captures.slots above 0", path=[CONF_CLOUD])

    # The configuration engine.
    if engine[CONF_ENABLED] and not panel[CONF_MAPS]:
        raise cv.Invalid("config.enabled needs at least one map in panel.maps", path=[CONF_CONFIG])
    for flag in CONFIG_ALLOW_FLAGS:
        if engine[flag] and not engine[CONF_ENABLED]:
            raise cv.Invalid(f"config.{flag} needs config.enabled", path=[CONF_CONFIG])

    # The page changes the panel only where the whole build may.
    for flag in CONFIG_ALLOW_FLAGS:
        if config.get(CONF_WEB, {}).get(flag) and not engine[flag]:
            raise cv.Invalid(f"web.{flag} needs config.{flag} as well", path=[CONF_WEB])
    for block in (CONF_APPLE_HOME, CONF_WEB):
        flags = config.get(block, {})
        if flags.get("allow_capture_request") and not flags["allow_pictures"]:
            raise cv.Invalid(f"{block}.allow_capture_request needs {block}.allow_pictures", path=[block])

    # The capture endpoint serves pictures of the inside of the house: never without its token.
    if endpoint[CONF_ENABLED]:
        if captures[CONF_SLOTS] == 0:
            raise cv.Invalid("captures.endpoint.enabled needs captures.slots above 0", path=[CONF_CAPTURES])
        if CONF_TOKEN not in endpoint:
            raise cv.Invalid(
                "captures.endpoint.token is required when the endpoint is enabled: 16 to 64 "
                "characters, a build secret.",
                path=[CONF_CAPTURES, CONF_ENDPOINT],
            )

    boot = config[CONF_BOOT]
    if boot[CONF_HOLD_ZONE_LIST] < boot[CONF_HOLD]:
        raise cv.Invalid("boot.hold_zone_list must not be below boot.hold", path=[CONF_BOOT])
    return config


def _platform_rules(config):
    """A real UART on esp32. On host a TCP link to the mock panel and no UART."""
    if CONF_RUN_MASTER not in config:
        config[CONF_RUN_MASTER] = (
            not CORE.is_host and config[CONF_MODE] != MODE_OBSERVER and not config[CONF_SELF_TEST]
        )
    # Checked here and not in to_code, so that `esphome config` refuses them too.
    # Check l: bench keys change how the firmware talks to the panel. Host builds too: no
    # oracle or test YAML needs them without bench.
    advanced = config.get(CONF_ADVANCED)
    if advanced is not None and not advanced[CONF_BENCH]:
        raise cv.Invalid(
            "advanced: is for bench work. It is refused unless it also holds `bench: true`.",
            path=[CONF_ADVANCED],
        )
    # The clock write is the master's: without it nothing would ever write the clock.
    if config[CONF_TIME_SYNC] and not config[CONF_RUN_MASTER]:
        raise cv.Invalid(
            "time_sync needs the master (run_master: true, mode: master). Without it nothing "
            "writes the panel's clock, and the option would change nothing.",
            path=[CONF_TIME_SYNC],
        )
    # The same for panel.baud: 9600. Only the master sends the baud command it holds back.
    if config[CONF_PANEL][CONF_BAUD] == "9600" and not config[CONF_RUN_MASTER]:
        raise cv.Invalid(
            "panel.baud: 9600 needs the master (run_master: true, mode: master). Without it "
            "nothing ever moves the line to 38400, and the option would change nothing.",
            path=[CONF_PANEL, CONF_BAUD],
        )
    if config[CONF_RUN_MASTER]:
        if config[CONF_MODE] == MODE_OBSERVER:
            raise cv.Invalid("run_master needs mode: master (an observer cannot transmit)", path=[CONF_RUN_MASTER])
        if config[CONF_SELF_TEST]:
            raise cv.Invalid("run_master and self_test both want the panel line; pick one", path=[CONF_RUN_MASTER])
    if CORE.is_host:
        if CONF_UART_ID in config:
            raise cv.Invalid(
                "On host the panel link is TCP to 127.0.0.1 (host_serial). The stock host "
                "UART cannot change baud, so uart_id is not accepted here."
            )
        return config
    if not CORE.is_esp32:
        raise cv.Invalid("visonic builds for esp32 (esp-idf) and for host only")
    # R15: esp-tls, the IDF UART driver and esp_http_server.
    if CORE.target_framework != "esp-idf":
        raise cv.Invalid(
            "visonic needs the esp-idf framework on esp32 (esp-tls, the IDF UART driver). "
            "Set `esp32: framework: type: esp-idf`."
        )
    for key in (CONF_HOST_SERIAL, CONF_HTTPS_STUB_PORT):
        if key in config:
            raise cv.Invalid(f"{key} is a host test option", path=[key])
    if config[CONF_SELF_TEST]:
        raise cv.Invalid(
            "self_test sends test bytes and is for the host build only",
            path=[CONF_SELF_TEST],
        )
    if CONF_UART_ID not in config:
        raise cv.Invalid("uart_id is required on esp32")
    # Sockets: one outbound TLS socket for the HTTPS worker and one for the TCP client.
    # Recorded here, during validation, because the socket component adds its consumers
    # up before code generation.
    from esphome.components import socket

    # cloud.lte adds two: the name lookup over LTE, and the probe that finds Wi-Fi well again.
    socket.consume_sockets(4 if CONF_LTE in config[CONF_CLOUD] else 2, "visonic")(config)
    # HomeKit asks for 8 controllers at once; the page serves 3.
    for block, clients in ((CONF_APPLE_HOME, 8), (CONF_WEB, 3)):
        if block in config:
            socket.consume_sockets(clients, f"visonic {block}")(config)
            socket.consume_sockets(1, f"visonic {block}", socket.SocketType.TCP_LISTEN)(config)
    return config


CONFIG_SCHEMA = cv.All(
    # Secrets first, before any check can refuse the block and have it printed.
    _take_secrets,
    _one_block,
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(VisonicHub),
            cv.Optional(CONF_UART_ID): cv.use_id(uart.UARTComponent),
            # observer: the transmit function is compiled out of the core and the adapter.
            cv.Optional(CONF_MODE, default=MODE_MASTER): cv.one_of(
                MODE_MASTER, MODE_OBSERVER, lower=True
            ),
            # Host only. The address is deliberately not checked here: the C++ adapter
            # refuses anything that is not loopback before it makes a socket call, and a
            # test builds a non-loopback config to prove that.
            cv.Optional(CONF_HOST_SERIAL): cv.Schema(
                {
                    cv.Optional(CONF_ADDRESS, default="127.0.0.1"): cv.string_strict,
                    cv.Required(CONF_PORT): cv.port,
                }
            ),
            cv.Optional(CONF_HTTPS_STUB_PORT): cv.port,
            cv.Optional(CONF_SELF_TEST, default=False): cv.boolean,
            # The PowerLink master runs (vc_master.h). On by default on esp32 in master
            # mode (a device build without it would do nothing); off by default on host, so
            # that a build of the self-tests never takes the line. `time_sync` writes the
            # panel's clock from a trusted wall clock: off in the schema (plan, decisions).
            cv.Optional(CONF_RUN_MASTER): cv.boolean,
            cv.Optional(CONF_TIME_SYNC, default=False): cv.boolean,
            cv.Optional(CONF_BUILD_LAYOUT_PROBE, default=False): cv.boolean,
            cv.Optional(CONF_PANEL, default={}): cv.All(cv.Schema(
                {
                    # The PowerMaster model. The panel's own type from its 3C wins once it
                    # arrives; this one stands in until then (and picks the default maps).
                    cv.Optional(CONF_TYPE, default="powermaster_30"): cv.one_of(
                        *PANEL_TYPES, lower=True
                    ),
                    # The settings maps to bake in. An empty list is allowed: the firmware
                    # then has no map and leaves configuration off. Default: by panel.type.
                    cv.Optional(CONF_MAPS): _map_list,
                    # full: with labels, menu paths and option names. lean: without.
                    cv.Optional(CONF_MAP_VARIANT, default="full"): cv.one_of(
                        "full", "lean", lower=True
                    ),
                    cv.Optional(CONF_DOWNLOAD_CODE): _secret(
                        SECRET_DOWNLOAD_CODE, r"[0-9A-Fa-f]{4}", "exactly 4 hex digits", str.upper,
                        refuse=(("0000", "is the value that turns the panel's download "
                                 "off, so the master could never log in. Use the code of the "
                                 "installer menu (panel defaults are 5650 or AAAA)."),),
                    ),  # fmt: skip
                    cv.Optional(CONF_USER_CODE): _secret(
                        SECRET_USER_CODE, r"[0-9]{4}", "exactly 4 digits, 0 to 9"
                    ),
                    cv.Optional(CONF_PANEL_ID): _secret(
                        SECRET_PANEL_ID, r"[0-9A-Fa-f]{6}", "exactly 6 hex digits", str.upper
                    ),
                    # auto: the last working baud from the store, then the other, and the
                    # move to 38400 once PowerLink is up. 9600: the baud command is never
                    # sent (MasterConfig::no_baud_change); the probe still tries both rates.
                    cv.Optional(CONF_BAUD, default="auto"): cv.All(
                        cv.string, cv.one_of("auto", "9600", lower=True)
                    ),
                    # The panel's own exit and entry delays, as its installer set them. Only
                    # told to Home Assistant (the `seconds` of esphome.visonic_alarm_event):
                    # the firmware never reads them from the panel. Unset: sent empty.
                    cv.Optional(CONF_EXIT_DELAY): _duration("0s", "255s"),
                    cv.Optional(CONF_ENTRY_DELAY): _duration("0s", "255s"),
                }
            ), _panel_default_maps),
            cv.Optional(CONF_BOOT, default={}): cv.Schema(
                {
                    cv.Optional(CONF_HOLD, default="20s"): _duration("5s", "60s"),
                    cv.Optional(CONF_HOLD_ZONE_LIST, default="90s"): _duration("30s", "300s"),
                }
            ),
            cv.Optional(CONF_ZONES, default={}): cv.Schema(
                {cv.Optional(CONF_SLOTS, default=36): cv.int_range(min=1, max=64), **ha_codegen.ZONE_OPTIONS}
            ),
            cv.Optional(CONF_CAPTURES, default={}): cv.Schema(
                {
                    cv.Optional(CONF_SLOTS, default=2): cv.All(_capture_slots, cv.int_range(min=2, max=8)),
                    cv.Optional(CONF_SLOT_SIZE, default=16384): cv.All(
                        cv.validate_bytes, cv.int_range(min=8192, max=65536)
                    ),
                    cv.Optional(CONF_ENDPOINT, default={}): cv.Schema(
                        {
                            cv.Optional(CONF_ENABLED, default=False): cv.boolean,
                            cv.Optional(CONF_PORT, default=8080): cv.port,
                            # Check g: 16 is the floor. Printable ASCII, no spaces.
                            cv.Optional(CONF_TOKEN): _secret(
                                SECRET_TOKEN, r"[\x21-\x7e]{16,64}",
                                "16 to 64 printable ASCII characters with no spaces",
                            ),  # fmt: skip
                        }
                    ),
                    **ha_codegen.CAPTURE_OPTIONS,
                }
            ),
            cv.Optional(CONF_HOME_ASSISTANT, default={}): cv.Schema(
                _flags(HA_ALLOW_FLAGS + HA_OPTIONS)
            ),
            # After an update over the network: reach the panel in this time, or go back to the
            # firmware before it. Off when it is not set.
            cv.Optional(CONF_UPDATE_NEEDS_PANEL): _duration("3m", "30m"),
            cv.Optional(CONF_CLOUD, default={}): cv.Schema(
                {
                    cv.Optional(CONF_ENABLED, default=False): cv.boolean,
                    cv.Optional(CONF_DRY_RUN, default=False): cv.boolean,
                    # No default for where the cloud role dials (plan core contract 6).
                    cv.Optional(CONF_HOST): _host_name,
                    cv.Optional(CONF_PORT): cv.port,
                    cv.Optional(CONF_HTTPS_PORT): cv.port,
                    cv.Optional(CONF_TLS_VERIFY): cv.one_of("none", "ca", lower=True),
                    cv.Optional(CONF_CA_CERTIFICATE): cv.string_strict,
                    cv.Optional(CONF_ENCRYPTION_KEY): _secret(
                        SECRET_ENCRYPTION_KEY, r"([0-9A-Fa-f]{32}|[0-9A-Fa-f]{48}|[0-9A-Fa-f]{64})",
                        "32, 48 or 64 hex digits", str.lower,
                    ),  # fmt: skip
                    # A second way out for the control centre's traffic, over the `modem:`
                    # component. Nothing else in the build can use it (va_lte.h).
                    cv.Optional(CONF_LTE): cv.Schema(
                        {
                            # Wi-Fi gone for this long: LTE takes over.
                            cv.Optional(CONF_LINK_GRACE, default="15s"): _duration("5s", "10m"),
                            # Wi-Fi up, and the control centre out of reach for this long. It
                            # marks a panel offline after about 4 minutes.
                            cv.Optional(CONF_FAIL_AFTER, default="75s"): _duration("30s", "10m"),
                            # The least time on LTE before Wi-Fi, once proven, is used again.
                            cv.Optional(CONF_RETURN_AFTER, default="5min"): _duration("1m", "60m"),
                        }
                    ),
                    **_flags(CLOUD_ALLOW_FLAGS),
                }
            ),
            # Apple Home, straight from the board (docs/apple-home.md). R26.
            cv.Optional(CONF_APPLE_HOME): cv.Schema(
                {
                    cv.Required(CONF_SETUP_CODE): _secret(
                        SECRET_SETUP_CODE, r"(?!(\d)\1\1-\1\1-\1\1\1)(?!123-45-678)(?!876-54-321)[0-9]{3}-[0-9]{2}-[0-9]{3}",
                        "8 digits written as 123-45-678, and not one of the easy ones Apple forbids",
                    ),  # fmt: skip
                    cv.Optional(CONF_NAME, default="Alarm"): cv.All(cv.string_strict, cv.Length(min=1, max=48)),
                    cv.Optional(CONF_PORT, default=51827): cv.port,
                    **_flags(APPLE_HOME_ALLOW_FLAGS),
                }
            ),
            # The board's own page. R26.
            cv.Optional(CONF_WEB): cv.Schema(
                {
                    cv.Required(CONF_PASSWORD): _secret(
                        SECRET_WEB_PASSWORD, r"[\x20-\x7e]{12,64}", "12 to 64 printable ASCII characters",
                    ),  # fmt: skip
                    cv.Optional(CONF_PORT, default=80): cv.port,
                    **_flags(WEB_ALLOW_FLAGS),
                }
            ),
            cv.Optional(CONF_CONFIG, default={}): cv.Schema(
                {
                    cv.Optional(CONF_ENABLED, default=False): cv.boolean,
                    **_flags(CONFIG_ALLOW_FLAGS),
                    **ha_codegen.CONFIG_OPTIONS,
                }
            ),
            cv.Optional(CONF_ADVANCED): cv.Schema(
                {
                    cv.Optional(CONF_BENCH, default=False): cv.boolean,
                    cv.Optional(CONF_ACK_POLICY, default="spaced"): ha_codegen.built_only(
                        "advanced.ack_policy", cv.one_of("spaced", "prompt", lower=True), "spaced"
                    ),
                    cv.Optional(CONF_IMAGE_ACK, default="two_step"): ha_codegen.built_only(
                        "advanced.image_ack", cv.one_of("two_step", "paired", lower=True), "two_step"
                    ),
                }
            ),
            **ha_codegen.TOP_OPTIONS,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _block_rules,
    _platform_rules,
    ha_codegen.block_rules,
)


# ---------------------------------------------------------------------------- final validation
# One function per rule. Each names its rule of docs/design/yaml-schema.md section 2.


def _milliseconds(value):
    return value.total_milliseconds if hasattr(value, "total_milliseconds") else int(value)


def _check_api(full):
    api = full.get("api")
    if api is None:
        return
    # R1
    if _milliseconds(api[CONF_REBOOT_TIMEOUT]) != 0:
        raise cv.Invalid(
            "visonic: api reboot_timeout must be 0s. Home Assistant being away must never "
            "reboot the alarm master. Set `api: reboot_timeout: 0s`."
        )
    # R6. Waived on host: the encryption libraries need a download there.
    if not CORE.is_host and not (api.get("encryption") or {}).get("key"):
        raise cv.Invalid(
            "visonic: api needs `encryption: key:`. The alarm master has an API key of its "
            "own, and an API with no key lets anyone on the network command it."
        )
    # R9
    for key in ("custom_services", "homeassistant_services"):
        if not api.get(key):
            raise cv.Invalid(
                f"visonic: api needs `{key}: true`. The firmware's own actions and the "
                "events it fires go through them."
            )


def _check_wifi(full):
    wifi = full.get("wifi")
    if wifi is None:
        return
    # R2. The checked config always carries a value (the default is 15 min), so "written
    # out" has to be read from the YAML as it was before the schema filled it in.
    raw = (CORE.raw_config or {}).get("wifi") or {}
    if CONF_REBOOT_TIMEOUT not in raw:
        raise cv.Invalid(
            "visonic: wifi reboot_timeout must be written out. The default (15 min) would "
            "reboot the alarm master during a Wi-Fi outage. Choose a value and set "
            "`wifi: reboot_timeout: ...` (0s turns the reboot off)."
        )
    # R10
    if wifi.get("ap") is not None:
        raise cv.Invalid(
            "visonic: wifi must not have `ap:`. A fallback access point on an alarm is an "
            "open door, and it costs flash the firmware needs."
        )


def _check_modem(config, full):
    # R24: LTE is for the control centre alone. The guard that keeps it so (va_lte.h) is built
    # by cloud.lte, so a modem without it would be an open second network.
    modem = full.get("modem")
    lte = CONF_LTE in config[CONF_CLOUD]
    if modem is None:
        if lte:
            raise cv.Invalid("visonic: cloud.lte needs the `modem:` component. There is no LTE without it.")
        return
    if not lte:
        raise cv.Invalid(
            "visonic: `modem:` needs `cloud: lte:`. Only that builds the guard which keeps "
            "everything but the control centre's traffic off LTE. Without it the API, updates "
            "and the capture endpoint would be reachable over the mobile network."
        )
    if "wifi" not in full:
        raise cv.Invalid("visonic: cloud.lte is a backup for Wi-Fi and needs `wifi:`.")
    if not config[CONF_RUN_MASTER]:
        raise cv.Invalid("visonic: cloud.lte needs the master (run_master: true, mode: master).")
    # The default is 10 minutes, and a missing SIM or a network fault would reach it.
    if _milliseconds(modem.get(CONF_REBOOT_TIMEOUT, 1)) != 0:
        raise cv.Invalid(
            "visonic: modem reboot_timeout must be 0s. No mobile network must never reboot the "
            "alarm master. Set `modem: reboot_timeout: 0s`."
        )


def _check_update_trial(config, full):
    # R25: safe_mode keeps a new image when it has run for boot_is_good_after, or at an
    # orderly restart. Either would end the trial before the panel had its say.
    limit = config.get(CONF_UPDATE_NEEDS_PANEL)
    if limit is None:
        return
    if CORE.is_host or not config[CONF_RUN_MASTER]:
        raise cv.Invalid("visonic: update_needs_panel needs an esp32 build with the master.")
    safe_mode = full.get("safe_mode")
    if not isinstance(safe_mode, dict) or safe_mode.get("disabled"):
        raise cv.Invalid(
            "visonic: update_needs_panel needs `safe_mode:`, which turns the bootloader's rollback on."
        )
    if _milliseconds(safe_mode.get("boot_is_good_after", 0)) <= _milliseconds(limit):
        raise cv.Invalid(
            "visonic: safe_mode boot_is_good_after must be longer than update_needs_panel. "
            "Otherwise a new firmware is kept before it has had to reach the panel."
        )
    if safe_mode.get("boot_is_good_on_shutdown", False):
        raise cv.Invalid(
            "visonic: update_needs_panel needs `safe_mode: boot_is_good_on_shutdown: false`. "
            "Otherwise a restart during the trial keeps the new firmware."
        )
    advanced = ((full.get("esp32") or {}).get("framework") or {}).get("advanced") or {}
    if not advanced.get("enable_ota_rollback", True):
        raise cv.Invalid("visonic: update_needs_panel needs esp32 enable_ota_rollback, which is off.")


def _check_no_portal(full):
    # R10
    for name in ("captive_portal", "web_server"):
        if name in full:
            raise cv.Invalid(
                f"visonic: {name} must not be in this build. It serves pages from the alarm "
                "master and costs flash the firmware needs. Remove it."
            )
    # R10, the same listener by other names. prometheus auto-loads web_server_base, and
    # the web_server OTA platform needs it: with no web_server there is no auth on it, so
    # it serves entity state in clear and ESPHome keeps its plaintext /update open.
    for name in ("prometheus", "web_server_base"):
        if name in full:
            raise cv.Invalid(
                f"visonic: {name} must not be in this build. It opens a web listener on the "
                "alarm master with no authentication: entity state in clear, and a "
                "plaintext firmware upload. Remove it."
            )
    # R10, the same door by other names: a way to give the node new network settings
    # without the YAML.
    for name in ("esp32_improv", "improv_serial"):
        if name in full:
            raise cv.Invalid(
                f"visonic: {name} must not be in this build. It lets someone near the "
                "alarm master give it another network. Remove it."
            )


def _check_no_other_reboot(full):
    """R1 and R2 say that nothing being away may reboot the alarm master. Two more
    components can do the same thing."""
    mqtt = full.get("mqtt")
    if mqtt is not None and _milliseconds(mqtt.get(CONF_REBOOT_TIMEOUT, 1)) != 0:
        raise cv.Invalid(
            "visonic: mqtt reboot_timeout must be 0s. A broker being away must never reboot "
            "the alarm master, and the default is 15 minutes. Set `mqtt: reboot_timeout: 0s`."
        )
    if "deep_sleep" in full:
        raise cv.Invalid(
            "visonic: deep_sleep must not be in this build. The alarm master answers the "
            "panel all the time: asleep, it loses the panel link."
        )


def _check_no_mqtt_surface(full):
    """R6: every entity of the surface takes the stock platform schema, which gives it an
    MQTT component when `mqtt:` is in the build. A broker has no API key: a plain DISARM
    on a command topic would reach the panel."""
    if "mqtt" in full and "api" in full:
        raise cv.Invalid(
            "visonic: mqtt must not be in a build with api. Every alarm entity would take "
            "commands from the broker (DISARM, bypass, config writes), which has no API key "
            "and is often open to the whole network. Remove mqtt."
        )


_TOO_CHATTY = ("VERBOSE", "VERY_VERBOSE")

# Where each hardware UART puts its pins when nobody moves them (TX, RX), per chip. UART0's
# TX is also where the boot ROM prints at every reset. A chip that is not here is taken as
# the classic ESP32.
_UART_PINS = {
    "ESP32": {"UART0": (1, 3), "UART1": (10, 9), "UART2": (17, 16)},
    "ESP32S3": {"UART0": (43, 44), "UART1": (17, 18)},
}


def _uart_pins(full):
    variant = str((full.get("esp32") or {}).get("variant", "ESP32")).upper()
    return _UART_PINS.get(variant, _UART_PINS["ESP32"])


def _pin_number(pin):
    if isinstance(pin, dict):
        pin = pin.get("number")
    return pin if isinstance(pin, int) else None


def _check_logger(config, full):
    logger = full.get("logger")
    if logger is None:
        return
    # R3. The global level is the only one to check: ESPHome itself refuses a per-tag level
    # (`logs:`) that is more talkative than the global one.
    level = logger.get(CONF_LEVEL)
    if str(level).upper() in _TOO_CHATTY:
        raise cv.Invalid(
            f"visonic: logger level is {level}. Levels above DEBUG make ESPHome components "
            "print raw UART and API traffic, which can carry panel codes. Use DEBUG or lower."
        )
    # R14: log text on the panel line. The serial log of a classic ESP32 leaves on the
    # default pins of its hardware UART unless `baud_rate: 0` turns it off.
    if CONF_UART_ID not in config:
        return
    # UART0's TX is where the ROM and the bootloader print at every reset (GPIO1 on a classic ESP32),
    # whatever the logger is told. The panel must never be on it.
    boot_tx_pin = _uart_pins(full)["UART0"][0]
    for bus in full.get("uart") or []:
        if bus.get(CONF_ID) != config[CONF_UART_ID]:
            continue
        if boot_tx_pin in (_pin_number(bus.get("tx_pin")), _pin_number(bus.get("rx_pin"))):
            raise cv.Invalid(
                f"visonic: the panel UART uses GPIO{boot_tx_pin}. The boot ROM and the bootloader "
                "print there at every reset, with the logger off as well, and the panel would "
                "be sent that text. Use other pins."
            )
    if not logger.get("baud_rate"):
        return
    hardware = str(logger.get("hardware_uart", "UART0")).upper()
    logger_pins = _uart_pins(full).get(hardware)
    if logger_pins is None:
        return
    for bus in full.get("uart") or []:
        if bus.get(CONF_ID) != config[CONF_UART_ID]:
            continue
        shared = {_pin_number(bus.get("tx_pin")), _pin_number(bus.get("rx_pin"))} & set(logger_pins)
        if shared:
            raise cv.Invalid(
                f"visonic: the logger writes to {hardware}, whose pins (GPIO{logger_pins[0]} "
                f"and GPIO{logger_pins[1]}) the panel UART uses. Log text would go to the "
                "panel. Move the logger to another hardware_uart, or set `logger: baud_rate: 0`."
            )


def _same_id(value, ours) -> bool:
    return hasattr(value, "id") and hasattr(ours, "id") and value.id == ours.id


def _uart_users(node, ours, path):
    """Every place in the checked configuration that names our UART, under any key and in
    any lambda: (path, what names it).

    A component names its UART with `uart_id`. The stock action `uart.write` names it with
    `id`. A lambda names it with `id(...)` in its text. All three can write to the panel.
    """
    from esphome.core import Lambda

    if isinstance(node, dict):
        for key, value in node.items():
            if _same_id(value, ours) or (key == CONF_UART_ID and value == ours):
                yield path, f"`{key}:`"
            else:
                yield from _uart_users(value, ours, [*path, str(key)])
    elif isinstance(node, list):
        for index, value in enumerate(node):
            yield from _uart_users(value, ours, [*path, str(index)])
    elif isinstance(node, Lambda):
        # `id(panel_uart)` is in requires_ids. The bare name is a global of main.cpp and
        # compiles as well, so the text is searched for it too. Crude, and it may refuse a
        # lambda that only mentions the name in a comment: that is the safe side.
        named = re.search(rf"(?<![A-Za-z0-9_]){re.escape(str(ours.id))}(?![A-Za-z0-9_])", str(node.value))
        if named or any(_same_id(needed, ours) for needed in node.requires_ids):
            yield path, "a lambda"


def _allows_other_uses(pin) -> bool:
    return isinstance(pin, dict) and bool(pin.get("allow_other_uses"))


def _check_uart(config, full):
    if CONF_UART_ID not in config:
        return
    ours = config[CONF_UART_ID]
    for bus in full.get("uart") or []:
        if bus.get(CONF_ID) != ours:
            continue
        # R4
        if CONF_DEBUG in bus:
            raise cv.Invalid(
                f"visonic: uart '{ours}' has `debug:` set. UART debug logs every panel "
                "byte, codes included. Remove it."
            )
        # R13: the boot settings of the line. The firmware changes baud itself.
        if bus.get("baud_rate") != BOOT_BAUD:
            raise cv.Invalid(
                f"visonic: uart '{ours}' must have baud_rate {BOOT_BAUD}. That is the rate "
                "every start begins at. The firmware moves the panel to 38400 itself."
            )
        if bus.get("data_bits") != 8 or str(bus.get("parity")) != "NONE" or bus.get("stop_bits") != 1:
            raise cv.Invalid(
                f"visonic: uart '{ours}' must be 8 data bits, no parity, 1 stop bit. That "
                "is the panel's serial format."
            )
        if bus.get(CONF_RX_BUFFER_SIZE, 0) < MIN_RX_BUFFER:
            raise cv.Invalid(
                f"visonic: uart '{ours}' needs rx_buffer_size of at least {MIN_RX_BUFFER}. "
                "The panel sends an image without pause and the ring has to hold what "
                "arrives between two loop passes."
            )
        if config[CONF_MODE] != MODE_OBSERVER and bus.get(CONF_TX_BUFFER_SIZE, 0) < MIN_TX_BUFFER:
            raise cv.Invalid(
                f"visonic: uart '{ours}' needs tx_buffer_size of at least {MIN_TX_BUFFER}. "
                "Without a transmit ring a write waits for the line, and nothing in the "
                "loop may wait."
            )
        # R5: nobody else on the panel's pins. ESPHome refuses a pin that two places use,
        # unless each of them says `allow_other_uses`. The panel UART never says it, so a
        # second UART on the same pins (with `debug:`, or with a stream_server on it) and
        # a GPIO output on the transmit pin are refused by ESPHome itself.
        for which in ("rx_pin", "tx_pin"):
            if _allows_other_uses(bus.get(which)):
                raise cv.Invalid(
                    f"visonic: uart '{ours}' sets allow_other_uses on its {which}. The panel "
                    "line has one owner: a second user of its pins could read every panel "
                    "byte or write to the panel. Remove allow_other_uses."
                )
        # R19: an observer has no wire to the panel's receive line at all. Its firmware
        # has no transmit function of the core's, and without a transmit pin nothing else
        # in the build can put a byte on the line either.
        if config[CONF_MODE] == MODE_OBSERVER and bus.get("tx_pin") is not None:
            raise cv.Invalid(
                f"visonic: mode: observer, and uart '{ours}' has a tx_pin. An observer only "
                "listens: its UART must have no transmit pin, so that nothing in the build "
                "can send to the panel. Remove tx_pin."
            )
    # R5: the panel UART has one owner. A stream_server on it is the old bridge: a second
    # reader, and a TCP path to write to the panel. Any other component is no better.
    # That holds for a component (`uart_id:`), for the stock action `uart.write` (`id:`) and
    # for a lambda that names the UART with id(...).
    # Another `uart:` entry is checked too, all but its own id: a `debug: sequence:` on a
    # second UART runs automations, and one of them can name the panel UART.
    for domain, section in full.items():
        if domain == "visonic":
            continue
        if domain == "uart":
            section = [
                {key: value for key, value in bus.items() if key != CONF_ID}
                for bus in section or []
                if bus.get(CONF_ID) != ours
            ]
        for path, how in _uart_users(section, ours, [domain]):
            raise cv.Invalid(
                f"visonic: {domain} uses uart '{ours}' (at {'.'.join(path)}, through {how}). The panel UART "
                "has one owner: a second reader would steal bytes and a second writer could "
                f"talk to the panel. Remove {domain} from this UART."
            )


def _check_ota(full):
    # R7: an update is encrypted, and a plaintext upload is refused. In this ESPHome
    # (2026.10.2) that is what an `encryption:` block on the esphome OTA entry does: the
    # firmware is built with USE_OTA_ENCRYPTION_REQUIRED. A password alone is not enough:
    # with an API key in the build such a device still takes a plaintext upload from
    # whoever has the password, and the image crosses the network in clear.
    # The key is the API key: ESPHome keeps one key per device and refuses an OTA key
    # that differs from it. So whoever holds the API key can update the firmware.
    for entry in full.get("ota") or []:
        if entry.get("platform") == "web_server":
            raise cv.Invalid(
                "visonic: ota platform web_server must not be in this build. It takes a "
                "plaintext firmware upload, and the image holds both alarm codes. Use the "
                "esphome platform with `encryption:`."
            )
        if entry.get("platform") == "esphome" and entry.get("encryption") is None:
            raise cv.Invalid(
                "visonic: the ota entry of platform esphome needs an `encryption:` block. With "
                "it the alarm master refuses an update that is not encrypted. A `password` "
                "alone still lets the firmware, with the alarm codes in it, cross the "
                "network in clear."
            )


def _check_secrets_differ(full):
    # R8: one leaked secret must not open the others. The values are compared and never
    # shown. With OTA encryption there is no OTA secret of its own (R7: the key is the API
    # key), so what is left to keep apart is the API key and the capture token, and an
    # OTA password where one is still written for the install that migrates a device.
    held = {}
    key = ((full.get("api") or {}).get("encryption") or {}).get("key")
    if key:
        held["the API key"] = str(key)
    for entry in full.get("ota") or []:
        if entry.get("platform") == "esphome" and entry.get("password"):
            held["the OTA password"] = str(entry["password"])
    if SECRET_TOKEN in _secrets():
        held["the capture token"] = _secrets()[SECRET_TOKEN]
    if SECRET_WEB_PASSWORD in _secrets():
        held["the page's password"] = _secrets()[SECRET_WEB_PASSWORD]
    names = list(held)
    for index, first in enumerate(names):
        for second in names[index + 1 :]:
            if held[first] == held[second]:
                raise cv.Invalid(
                    f"visonic: {first} and {second} are the same value. The API key, the "
                    "capture token and an OTA password, where one is written, must each be "
                    "its own secret."
                )


def _check_identity(full):
    esphome = full.get("esphome") or {}
    # R12
    if not esphome.get("friendly_name"):
        raise cv.Invalid(
            "visonic: `esphome: friendly_name:` must be set. It is the first part of every "
            "entity id in Home Assistant."
        )


def _check_time(config, full):
    # R17
    if SECRET_ENCRYPTION_KEY in _secrets() and config[CONF_CLOUD].get(CONF_ENCRYPTION_KEY) and "time" not in full:
        raise cv.Invalid(
            "visonic: cloud.encryption_key needs a `time:` component. Encrypted frames "
            "carry a time stamp, and the firmware has no other clock."
        )
    # fixm (review 2 F3): the panel keeps local time. Without a `time:` component the
    # firmware has neither a trusted clock nor a time zone, so it would write UTC.
    if config.get(CONF_TIME_SYNC) and "time" not in full:
        raise cv.Invalid(
            "visonic: time_sync needs a `time:` component with a time zone. The panel keeps "
            "local time, and the firmware takes the clock and the zone from it."
        )


def _check_host(config):
    # R18. A host build runs on a developer's machine, against the mocks.
    if not CORE.is_host:
        return
    from esphome import yaml_util

    # A build secret of this component that was written as `!secret` or `!env_var`: read
    # from the YAML text itself, so it does not rest on anything ESPHome keeps private.
    for path, (_raw, written) in _taken().items():
        if written != "literal":
            raise cv.Invalid(
                f"visonic: a host build must not use !secret or !env_var ({path}). Host "
                "builds carry dummy literal values only, so that no real secret can reach "
                "a test binary."
            )
    # Any other value of the YAML from a secrets file. This asks ESPHome's own record of
    # the secrets it handed out. If a later ESPHome drops that record, the rule must not
    # pass in silence: it stops the build and says why.
    if not hasattr(yaml_util, "_SECRET_VALUES"):
        raise cv.Invalid(
            "visonic: this ESPHome no longer keeps the record that rule R18 reads "
            "(yaml_util._SECRET_VALUES), so the rule cannot tell whether a host build uses "
            "a secrets file. The component must be brought up to this ESPHome."
        )
    if yaml_util._SECRET_VALUES:
        raise cv.Invalid(
            "visonic: a host build must not use !secret. Host builds carry dummy literal "
            "values only, so that no real secret can reach a test binary."
        )
    host = config[CONF_CLOUD].get(CONF_HOST)
    if host is not None and not _loopback_address(host):
        raise cv.Invalid(
            f"visonic: on host, cloud.host must be a loopback address (127.x.x.x), not '{host}'. "
            "A host build talks to the mock cloud on this machine and to nothing else."
        )


def _check_flags_written(config):
    # R20: on a device build every allow flag of a block in use is a visible choice. Read
    # from the YAML as it was before defaults were filled in. An observer has no choice to
    # make: its flags are all off by rule R19.
    if CORE.is_host or config[CONF_MODE] == MODE_OBSERVER:
        return
    raw = (CORE.raw_config or {}).get("visonic") or {}
    blocks = [(CONF_HOME_ASSISTANT, HA_ALLOW_FLAGS)]
    if config[CONF_CLOUD][CONF_ENABLED]:
        blocks.append((CONF_CLOUD, CLOUD_ALLOW_FLAGS))
    if config[CONF_CONFIG][CONF_ENABLED]:
        blocks.append((CONF_CONFIG, CONFIG_ALLOW_FLAGS))
    if CONF_APPLE_HOME in config:
        blocks.append((CONF_APPLE_HOME, APPLE_HOME_ALLOW_FLAGS))
    if CONF_WEB in config:
        blocks.append((CONF_WEB, WEB_ALLOW_FLAGS))
    for block, flags in blocks:
        written = raw.get(block) or {}
        missing = [flag for flag in flags if flag not in written]
        if missing:
            raise cv.Invalid(
                f"visonic: {block}.{missing[0]} is not written in the YAML. On a device "
                f"build every allow flag of `{block}:` must be written out, true or false, "
                f"so that each one is a choice somebody made. Missing: {', '.join(missing)}."
            )


SDK_COREDUMP_FLASH = "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH"
SDK_CURVE_P256 = "CONFIG_MBEDTLS_ECP_DP_SECP256R1_ENABLED"
# fixc (review 2, M4). The two esp-tls options that switch certificate checks off for every
# esp-tls user of the image. cloud.tls_verify: none is kept to the cloud's own connection,
# through the certificate bundle's attach hook, which needs the bundle option on.
SDK_TLS_GLOBAL_OFF = ("CONFIG_ESP_TLS_INSECURE", "CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY")
SDK_CERT_BUNDLE = "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE"


def _sdkconfig_options(full) -> dict:
    framework = (full.get("esp32") or {}).get("framework") or {}
    return {str(key): str(value).strip().lower() for key, value in (framework.get("sdkconfig_options") or {}).items()}


def _check_sdkconfig(config, full):
    if not CORE.is_esp32:
        return
    options = _sdkconfig_options(full)
    # R21: a core dump would copy the capture arena, which holds pictures, and the codes
    # out of RAM into flash, where they outlive a power cycle.
    if options.get(SDK_COREDUMP_FLASH) in ("y", "true", "1"):
        raise cv.Invalid(
            f"visonic: {SDK_COREDUMP_FLASH} must stay off. A core dump in flash would hold "
            "the alarm codes and the camera pictures that were in RAM."
        )
    # R22: the cloud's HTTPS service refuses a client that offers no P-256.
    if config[CONF_CLOUD][CONF_ENABLED] and options.get(SDK_CURVE_P256) in ("n", "false", "0"):
        raise cv.Invalid(
            f"visonic: {SDK_CURVE_P256} must stay on while cloud.enabled is true. The cloud's "
            "HTTPS service accepts curve P-256 and refuses a client that offers P-384 alone."
        )
    # fixc (review 2, M4): no certificate check is switched off for the whole image.
    for option in SDK_TLS_GLOBAL_OFF:
        if options.get(option) in ("y", "true", "1"):
            raise cv.Invalid(
                f"visonic: {option} must stay off. It turns certificate checks off for every "
                "esp-tls user in the image (OTA, http_request, MQTT). cloud.tls_verify: none "
                "applies to the cloud's own connection only."
            )
    cloud = config[CONF_CLOUD]
    if (
        cloud[CONF_ENABLED]
        and cloud.get(CONF_TLS_VERIFY) == "none"
        and options.get(SDK_CERT_BUNDLE) in ("n", "false", "0")
    ):
        raise cv.Invalid(
            f"visonic: {SDK_CERT_BUNDLE} must stay on with cloud.tls_verify: none. The cloud's "
            "connection skips its check through the bundle's attach hook, on that connection only."
        )


def _check_endpoint(config, full):
    endpoint = config[CONF_CAPTURES][CONF_ENDPOINT]
    if not endpoint[CONF_ENABLED]:
        return
    # The endpoint is generated with the Home Assistant surface (ha_codegen.to_code), which
    # is built only with `api:`. Without it the listener would silently not exist.
    if "api" not in full:
        raise cv.Invalid(
            "visonic: captures.endpoint.enabled needs api. The endpoint is built with the "
            "Home Assistant surface, and without `api:` there would be no listener at all."
        )
    taken = {"the API": (full.get("api") or {}).get("port")}
    for entry in full.get("ota") or []:
        taken[f"ota ({entry.get('platform')})"] = entry.get("port")
    for what, port in taken.items():
        if port is not None and port == endpoint[CONF_PORT]:
            raise cv.Invalid(
                f"visonic: captures.endpoint.port {port} is the port of {what}. Choose another."
            )


def _check_direct(config, full):
    # R26: Apple Home and the board's own page.
    used = [key for key in (CONF_APPLE_HOME, CONF_WEB) if key in config]
    if not used:
        return
    if "api" not in full:
        raise cv.Invalid(
            f"visonic: {used[0]} needs `api:`. Both use the same parts as the Home Assistant "
            "surface, and updates over the network use the API key. Nothing has to connect to it."
        )
    if not config[CONF_RUN_MASTER] and not config.get(ha_codegen.CONF_FAKE_PANEL):
        raise cv.Invalid(f"visonic: {used[0]} needs the master (run_master: true, mode: master).")
    if CONF_APPLE_HOME in config and not CORE.is_host:
        if "mdns" not in full or (full.get("mdns") or {}).get("disabled"):
            raise cv.Invalid("visonic: apple_home needs `mdns:`. An iPhone finds the board through it.")
    taken = {"the API": (full.get("api") or {}).get("port")}
    if config[CONF_CAPTURES][CONF_ENDPOINT][CONF_ENABLED]:
        port = config[CONF_CAPTURES][CONF_ENDPOINT][CONF_PORT]
        taken["captures.endpoint"] = port
        taken["captures.endpoint (its control port)"] = port + 1
    for entry in full.get("ota") or []:
        taken[f"ota ({entry.get('platform')})"] = entry.get("port")
    for key in used:
        for what, port in taken.items():
            if port == config[key][CONF_PORT]:
                raise cv.Invalid(f"visonic: {key}.port {port} is the port of {what}. Choose another.")
        taken[key] = config[key][CONF_PORT]
        # A picture is up to 64 KB, one for each camera, for as long as the board runs.
        if config[key]["allow_pictures"] and not CORE.is_host and "psram" not in full:
            raise cv.Invalid(f"visonic: {key}.allow_pictures needs `psram:`, a board with memory for pictures.")


def _final_validate(config):
    full = fv.full_config.get()
    _check_identity(full)
    _check_api(full)
    _check_wifi(full)
    _check_modem(config, full)
    _check_update_trial(config, full)
    _check_no_portal(full)
    _check_no_other_reboot(full)
    _check_no_mqtt_surface(full)
    _check_logger(config, full)
    _check_uart(config, full)
    _check_ota(full)
    _check_secrets_differ(full)
    _check_time(config, full)
    _check_host(config)
    _check_flags_written(config)
    _check_sdkconfig(config, full)
    _check_endpoint(config, full)
    _check_direct(config, full)
    ha_codegen.final_validate(config, full)
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


# ---------------------------------------------------------------------------- code generation

GENERATED_H = """\
#pragma once
// Written by components/visonic/__init__.py for this build. Do not edit.
#include <cstdint>

namespace visonic_generated {

extern const char BUILD_SUMMARY[];
// `git describe` of the component when it was built, "unknown" when git could not say.
extern const char COMPONENT_VERSION[];
extern const uint16_t ZONE_SLOTS;
// The settings table this build was generated with: the id the generator reported, the
// number of maps and the bytes of read-only data. The hub compares them with the table
// that was actually linked.
extern const uint32_t MAP_TABLE_ID;
extern const uint16_t MAP_COUNT;
extern const uint32_t MAP_TABLE_BYTES;
// Returns a number only this generated file knows, so a caller proves that it was linked.
uint32_t link_proof();

}  // namespace visonic_generated
"""

GENERATED_CPP = """\
// Written by components/visonic/__init__.py for this build. Do not edit.
#include "visonic_generated.h"

namespace visonic_generated {{

const char BUILD_SUMMARY[] = {summary};
const char COMPONENT_VERSION[] = {version};
const uint16_t ZONE_SLOTS = {zone_slots};
const uint32_t MAP_TABLE_ID = {map_table_id}u;
const uint16_t MAP_COUNT = {map_count};
const uint32_t MAP_TABLE_BYTES = {map_table_bytes}u;
uint32_t link_proof() {{ return 0x56434F52u; }}

}}  // namespace visonic_generated
"""

SECRETS_H = """\
#pragma once
// Written by components/visonic/__init__.py for this build. Do not edit.
// The build secrets, as data. This header says what exists. The values are in the .cpp.
#include <cstdint>

namespace visonic_generated {

// Each is all zeros, with its flag false, when the YAML gave none.
extern const bool HAVE_DOWNLOAD_CODE;
extern const uint8_t DOWNLOAD_CODE[2];
extern const bool HAVE_USER_CODE;
extern const uint8_t USER_CODE[2];
extern const bool HAVE_PANEL_ID;
extern const uint8_t PANEL_ID[3];
// 0 when there is no key. Otherwise 16, 24 or 32.
extern const uint8_t ENCRYPTION_KEY_BYTES;
extern const uint8_t ENCRYPTION_KEY[32];
// An empty string when there is no token.
extern const char CAPTURE_TOKEN[65];
// Apple Home's setup code and the page's password. Empty when there is none.
extern const char HOME_SETUP_CODE[11];
extern const char WEB_PASSWORD[65];

}  // namespace visonic_generated
"""

# No line of this file may say anything about a value. The values are the initialisers.
SECRETS_CPP = """\
// Written by components/visonic/__init__.py for this build. Do not edit.
// This file holds build secrets. Keep the build directory as you keep the secrets file.
#include "visonic_secrets.h"

namespace visonic_generated {{

const bool HAVE_DOWNLOAD_CODE = {have_download_code};
const uint8_t DOWNLOAD_CODE[2] = {{{download_code}}};
const bool HAVE_USER_CODE = {have_user_code};
const uint8_t USER_CODE[2] = {{{user_code}}};
const bool HAVE_PANEL_ID = {have_panel_id};
const uint8_t PANEL_ID[3] = {{{panel_id}}};
const uint8_t ENCRYPTION_KEY_BYTES = {key_bytes};
const uint8_t ENCRYPTION_KEY[32] = {{{key}}};
const char CAPTURE_TOKEN[65] = {{{token}}};
const char HOME_SETUP_CODE[11] = {{{setup_code}}};
const char WEB_PASSWORD[65] = {{{web_password}}};

}}  // namespace visonic_generated
"""

SWEPT_PROBE_CPP = """\
// Written by components/visonic/__init__.py when build_layout_probe is on.
// Nothing refers to this. It exists to show what ESPHome does with a generated source
// file that sits under src/esphome/: see docs/design/core-contracts.md, "Build layout".
namespace visonic_generated { unsigned swept_probe() { return 7; } }
"""


def _write_map_table(config):
    """Run the table generator for this build's map list and place its two files.

    Returns the generator's size report. The table goes to the top of src/, as every
    generated source must (docs/design/core-contracts.md, "Build layout"). A file is only
    rewritten when its content changed, so an unchanged list does not recompile the table.
    """
    mapgen = _mapgen()
    panel = config[CONF_PANEL]
    try:
        built = mapgen.build(panel[CONF_MAPS], variant=panel[CONF_MAP_VARIANT], name=MAP_TABLE)
    except (mapgen.PackError, OSError, ValueError) as err:
        raise cv.Invalid(f"visonic: the settings table could not be generated: {err}") from err
    write_file_if_changed(CORE.relative_src_path(f"{MAP_TABLE}.h"), built["header"])
    write_file_if_changed(CORE.relative_src_path(f"{MAP_TABLE}.cpp"), built["source"])
    # The size report is not a source file: it goes beside src/, not into it.
    write_file_if_changed(
        CORE.relative_build_path(f"{MAP_TABLE}.size.json"), mapgen.report_text(built["report"])
    )
    _LOGGER.info("visonic settings table: %s", mapgen.summary(built["report"]))
    return built["report"]


def _byte_list(data: bytes, size: int) -> str:
    return ", ".join(f"0x{byte:02X}" for byte in data.ljust(size, b"\0"))


def _secret_value(config, block, key, path):
    """The secret behind a HIDDEN place of the checked configuration, or None."""
    if block.get(key) is None:
        return None
    value = _secrets().get(path)
    if value is None:
        raise cv.Invalid(
            f"visonic: {path} is set and its value was not kept at validation. This is a "
            "fault in the component, not in the YAML."
        )
    return value


def _write_secrets(config):
    """The one generated file that holds secrets. Each value is data and nothing else: it
    is in no comment, no log line and no compiler flag."""
    panel = config[CONF_PANEL]
    download = _secret_value(config, panel, CONF_DOWNLOAD_CODE, SECRET_DOWNLOAD_CODE)
    user = _secret_value(config, panel, CONF_USER_CODE, SECRET_USER_CODE)
    panel_id = _secret_value(config, panel, CONF_PANEL_ID, SECRET_PANEL_ID)
    key = _secret_value(config, config[CONF_CLOUD], CONF_ENCRYPTION_KEY, SECRET_ENCRYPTION_KEY)
    token = _secret_value(config, config[CONF_CAPTURES][CONF_ENDPOINT], CONF_TOKEN, SECRET_TOKEN)
    key_bytes = bytes.fromhex(key) if key else b""
    # The token as character codes, so that no string literal of it exists to be copied about.
    def codes(text):
        return ", ".join(str(ord(ch)) for ch in text) if text else "0"

    token_codes = codes(token)
    setup_code = _secret_value(config, config.get(CONF_APPLE_HOME, {}), CONF_SETUP_CODE, SECRET_SETUP_CODE)
    password = _secret_value(config, config.get(CONF_WEB, {}), CONF_PASSWORD, SECRET_WEB_PASSWORD)
    write_file_if_changed(CORE.relative_src_path("visonic_secrets.h"), SECRETS_H)
    write_file_if_changed(
        CORE.relative_src_path("visonic_secrets.cpp"),
        SECRETS_CPP.format(
            have_download_code="true" if download else "false",
            # On the wire a code is two bytes that read as its four digits.
            download_code=_byte_list(bytes.fromhex(download) if download else b"", 2),
            have_user_code="true" if user else "false",
            user_code=_byte_list(bytes.fromhex(user) if user else b"", 2),
            have_panel_id="true" if panel_id else "false",
            panel_id=_byte_list(bytes.fromhex(panel_id) if panel_id else b"", 3),
            key_bytes=len(key_bytes),
            key=_byte_list(key_bytes, 32),
            token=token_codes,
            setup_code=codes(setup_code),
            web_password=codes(password),
        ),
    )
    return {
        "download_code": bool(download), "user_code": bool(user), "panel_id": bool(panel_id),
        "encryption_key": bool(key), "capture_token": bool(token), "setup_code": bool(setup_code),
        "web_password": bool(password),
    }  # fmt: skip


def _component_version():
    """`git describe` of this component, for the debug dump. Never fails the build."""
    import subprocess

    try:
        out = subprocess.run(
            ["git", "describe", "--tags", "--always", "--dirty"],
            cwd=str(Path(__file__).resolve().parent),
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        ).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        out = ""
    # The dump keeps only these characters anyway; anything else means git said something odd.
    return out if out and len(out) <= 64 and re.fullmatch(r"[A-Za-z0-9._+-]+", out) else "unknown"


def _write_generated(config):
    """Generated sources go to the top of the build's src/ directory, next to main.cpp."""
    report = _write_map_table(config)
    held = _write_secrets(config)
    allow = [f"ha.{flag}" for flag in HA_ALLOW_FLAGS if config[CONF_HOME_ASSISTANT][flag]]
    allow += [f"cloud.{flag}" for flag in CLOUD_ALLOW_FLAGS if config[CONF_CLOUD][flag]]
    allow += [f"config.{flag}" for flag in CONFIG_ALLOW_FLAGS if config[CONF_CONFIG][flag]]
    allow += [f"apple_home.{flag}" for flag in APPLE_HOME_ALLOW_FLAGS if config.get(CONF_APPLE_HOME, {}).get(flag)]
    allow += [f"web.{flag}" for flag in WEB_ALLOW_FLAGS if config.get(CONF_WEB, {}).get(flag)]
    captures = config[CONF_CAPTURES]
    cloud = config[CONF_CLOUD]
    maps = config[CONF_PANEL][CONF_MAPS]
    # Every option goes into the summary, which the firmware logs at boot. A secret goes
    # in as "it is set" and never as its value.
    summary = (
        f"mode={config[CONF_MODE]} zones={config[CONF_ZONES][CONF_SLOTS]} "
        f"maps={'+'.join(maps) if maps else 'none'} "
        f"map_variant={config[CONF_PANEL][CONF_MAP_VARIANT]} "
        f"baud={config[CONF_PANEL][CONF_BAUD]} "
        f"captures={captures[CONF_SLOTS]}x{captures[CONF_SLOT_SIZE]} "
        f"endpoint={'on' if captures[CONF_ENDPOINT][CONF_ENABLED] else 'off'} "
        f"cloud={'dry_run' if cloud[CONF_DRY_RUN] else 'on' if cloud[CONF_ENABLED] else 'off'} "
        f"lte={'on' if CONF_LTE in cloud else 'off'} "
        f"apple_home={'on' if CONF_APPLE_HOME in config else 'off'} "
        f"web={'on' if CONF_WEB in config else 'off'} "
        f"config={'on' if config[CONF_CONFIG][CONF_ENABLED] else 'off'} "
        f"secrets={'+'.join(name for name, there in held.items() if there) or 'none'} "
        f"allow={'+'.join(allow) if allow else 'none'}"
    )
    write_file_if_changed(CORE.relative_src_path("visonic_generated.h"), GENERATED_H)
    write_file_if_changed(
        CORE.relative_src_path("visonic_generated.cpp"),
        GENERATED_CPP.format(
            summary=cg.safe_exp(summary),
            version=cg.safe_exp(_component_version()),
            zone_slots=config[CONF_ZONES][CONF_SLOTS],
            map_table_id=int(report["table_id"], 16),
            map_count=report["maps"],
            map_table_bytes=report["rodata_bytes"],
        ),
    )
    if config[CONF_BUILD_LAYOUT_PROBE]:
        swept = Path(CORE.relative_src_path("esphome", "components", "visonic"))
        swept.mkdir(parents=True, exist_ok=True)
        probe = swept / "visonic_swept_probe.cpp"
        write_file_if_changed(probe, SWEPT_PROBE_CPP)
        # tests/esphome/layout_proof.sh looks for this line, then for the file.
        _LOGGER.info("visonic layout probe: wrote %s (exists now: %s)", probe, probe.is_file())


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    # Core options are compiler flags: the core does not include ESPHome's defines.h.
    # Secrets are never flags: a flag is printed in build logs.
    if config[CONF_MODE] == MODE_OBSERVER:
        cg.add_build_flag("-DVCORE_OBSERVER=1")
    # Integration: the capture arena's shape (captures.slots, captures.slot_size) reaches the
    # core; before this the arena kept its defaults whatever the YAML said. 0 slots (every
    # capture acknowledged and dropped) is not built yet: the arena keeps one slot then.
    captures = config[CONF_CAPTURES]
    cg.add_build_flag(f"-DVCORE_CAPTURE_SLOTS={max(1, captures[CONF_SLOTS])}")
    cg.add_build_flag(f"-DVCORE_CAPTURE_SLOT_BYTES={captures[CONF_SLOT_SIZE]}")
    advanced = config.get(CONF_ADVANCED)
    if advanced is not None:
        _LOGGER.warning(
            "visonic: advanced bench options are set: %s",
            ", ".join(f"{key}={value}" for key, value in sorted(advanced.items())),
        )

    if CORE.is_esp32:
        from esphome.components import esp32

        parent = await cg.get_variable(config[CONF_UART_ID])
        cg.add(var.set_uart(parent))
        # TLS for the HTTPS worker: esp-tls alone (the core builds HTTP/1.1 itself), with
        # mbedTLS record buffers taken from the heap only while a session needs them.
        esp32.request_tls()
        esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_DYNAMIC_BUFFER", True)
        esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_DYNAMIC_FREE_CONFIG_DATA", True)
        esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_DYNAMIC_FREE_CA_CERT", True)
        # Keep the UART interrupt runnable while flash is written (NVS saves, OTA).
        esp32.add_idf_sdkconfig_option("CONFIG_UART_ISR_IN_IRAM", True)
        # Pictures come with PSRAM. What the network has queued goes there too: a stream, a phone and
        # a page at once took up to 17 KB of the internal memory that TLS and Wi-Fi need.
        if any(config.get(key, {}).get("allow_pictures") for key in ("apple_home", "web")):
            esp32.add_idf_sdkconfig_option("CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP", True)
        # R21: no core dump to flash, whatever else is in the build. The YAML may not turn
        # it on (final validation) and the built sdkconfig is checked (make layout-proof).
        esp32.add_idf_sdkconfig_option(SDK_COREDUMP_FLASH, False)
        # R22: curve P-256 for the cloud's HTTPS service, which refuses P-384 alone.
        if config[CONF_CLOUD][CONF_ENABLED]:
            esp32.add_idf_sdkconfig_option(SDK_CURVE_P256, True)
            # fixc (review 2, M4): how the cloud's certificate is checked, per connection.
            # ca: against the one root in the YAML (esp-tls's cacert_buf, with the host name).
            # none: not checked on this connection. esp-tls has no per-connection "skip", so
            # the worker hands it an attach hook in place of the certificate bundle, which
            # turns verification off for that connection only; the hook needs the bundle
            # option. Turning the bundle on takes nothing away from any other user.
            cloud = config[CONF_CLOUD]
            if cloud[CONF_TLS_VERIFY] == "ca":
                cg.add(var.set_cloud_tls(cloud[CONF_CA_CERTIFICATE]))
            else:
                esp32.add_idf_sdkconfig_option(SDK_CERT_BUNDLE, True)
                cg.add(var.set_cloud_tls(cg.RawExpression("nullptr")))
            if (lte := cloud.get(CONF_LTE)) is not None:
                cg.add_define("USE_VISONIC_LTE")
                # The guard's inbound half (va_lte.cpp): lwIP's PPP calls these two itself.
                cg.add_build_flag("-Wl,--wrap=ip4_input")
                cg.add_build_flag("-Wl,--wrap=ip6_input")
                # Each network keeps its own name servers: the carrier's must not replace
                # the LAN's while LTE only stands by.
                esp32.add_idf_sdkconfig_option("CONFIG_ESP_NETIF_SET_DNS_PER_DEFAULT_NETIF", True)
                cg.add(
                    var.set_lte(
                        cloud[CONF_HOST], cloud[CONF_PORT], cloud[CONF_HTTPS_PORT],
                        lte[CONF_LINK_GRACE], lte[CONF_FAIL_AFTER], lte[CONF_RETURN_AFTER],
                    )
                )  # fmt: skip
    else:
        serial = config.get(CONF_HOST_SERIAL)
        if serial is not None:
            cg.add(var.set_host_serial(serial[CONF_ADDRESS], serial[CONF_PORT]))
        if CONF_HTTPS_STUB_PORT in config:
            cg.add(var.set_https_stub_port(config[CONF_HTTPS_STUB_PORT]))
        if config[CONF_SELF_TEST]:
            cg.add_define("USE_VISONIC_SELF_TEST")

    if config[CONF_RUN_MASTER]:
        cg.add_define("USE_VISONIC_MASTER")
        if (limit := config.get(CONF_UPDATE_NEEDS_PANEL)) is not None:
            cg.add_define("USE_VISONIC_UPDATE_CHECK")
            cg.add(var.set_update_check(limit))
        cg.add_define("VISONIC_PANEL_TYPE", PANEL_TYPES[config[CONF_PANEL][CONF_TYPE]])
        if config[CONF_TIME_SYNC]:
            cg.add_define("USE_VISONIC_TIME_SYNC")
        # panel.baud: 9600 (MasterConfig::no_baud_change, read in va_master.cpp).
        if config[CONF_PANEL][CONF_BAUD] == "9600":
            cg.add_define("USE_VISONIC_NO_BAUD_CHANGE")
        # Integration: the cloud role on the master's line, and the config engine's flags.
        cloud = config[CONF_CLOUD]
        if cloud[CONF_ENABLED]:
            cg.add(
                var.set_cloud(
                    cloud[CONF_HOST], cloud[CONF_PORT], cloud[CONF_HTTPS_PORT],
                    *[cloud[flag] for flag in CLOUD_ALLOW_FLAGS], cloud[CONF_DRY_RUN],
                )
            )  # fmt: skip
        engine = config[CONF_CONFIG]
        cg.add(var.set_config(engine[CONF_ENABLED], engine["allow_write"], engine["allow_enrol"]))

    home, web = config.get(CONF_APPLE_HOME, {}), config.get(CONF_WEB, {})
    if home or web:
        cg.add_define("USE_VISONIC_HOME")
        values = (
            cg.safe_exp(home.get(CONF_NAME, "")), home.get(CONF_PORT, 0), web.get(CONF_PORT, 0),
            *[str(bool(flag)).lower() for flag in (
                home.get("allow_pictures"), web.get("allow_pictures"), web.get("allow_write"), web.get("allow_enrol"),
            )],
        )  # fmt: skip
        cg.add(var.set_home(cg.RawExpression(f"visonic::HomeOptions{{{', '.join(str(v) for v in values)}}}")))
        for zone, name in config[CONF_ZONES][ha_codegen.CONF_NAMES].items():
            cg.add(var.set_zone_name(zone, name))

    _write_generated(config)
    await ha_codegen.to_code(var, config)
