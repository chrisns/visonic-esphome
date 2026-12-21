# Memory addresses follow pyvisonic 4.1.6 py_eprom.py and the settings maps of the reference tree.
"""What the mock panel is: its switches, its zones and its memory image.

Every switch in `PanelConfig` is one row of the behaviour registry (registry.py) and one
row of the table in docs/design/mock-panel.md. The defaults are the strict ones.

All data is synthetic: panel id 1A2B3C, user code 1234 and download code 5678 (the fixture values
of the repo, docs/design/INDEX.md section 12), made-up installer codes.
"""

from __future__ import annotations

from dataclasses import dataclass, field

PANEL_TYPE_PM30 = 8       # py_panel_type_data.py:50
PANEL_MODEL = 0x3F        # one of the PowerMaster-30 models, py_panel_type_data.py:28

# Zone type codes (py_panel_settings.py:234-252).
ZT_NON_ALARM = 0
ZT_EMERGENCY = 1
ZT_DELAY_1 = 4
ZT_DELAY_2 = 5
ZT_INTERIOR_FOLLOW = 6
ZT_PERIMETER = 7
ZT_PERIMETER_FOLLOW = 8
ZT_FIRE = 11
ZT_INTERIOR = 12

# Device type bytes (py_sensor_metadata.py:144-236).
DEV_MOTION = 0x01         # Next PG2
DEV_CAMERA_PIR = 0x04     # Next CAM PG2
DEV_SMOKE = 0x15          # SMD-426 PG2
DEV_CONTACT = 0x2A        # MC-302 PG2
DEV_SHOCK = 0x35          # SD-304 PG2

# Memory addresses. Each is either a row of py_eprom.py:86-223 or a row of the settings
# map that report D2 section 4.1 lists.
A_ENTRY_DELAY_1 = 257
A_ENTRY_DELAY_2 = 258
A_EXIT_DELAY = 259
A_BELL_TIME = 260
A_PANEL_BYPASS = 284      # bits 6 and 7: 0 none, 1 force arm, 2 manual bypass
A_GSM_INSTALLED = 395
A_DISPLAY_NAME = 428
A_MASTER_CODE = 522
A_INSTALLER_CODE = 524
A_MASTER_DL_CODE = 526
A_INSTALLER_DL_CODE = 528
A_SWITCH_TABLES = 537
A_PART_ENABLED = 768
A_PART_ZONE_DATA = 785
A_PANEL_EPROM = 1024
A_PANEL_SOFTWARE = 1040
A_PANEL_SERIAL = 1072
A_PANEL_MODEL_CODE = 1078
A_PANEL_TYPE_CODE = 1079
A_ZONE_TYPE = 2304
A_ZONE_NAME = 2400
A_ZONE_CHIME = 2616
A_USER_CODES = 2712
A_PANEL_IDENT = 2852
A_SWITCH_ZONENAMES = 2863
A_ZONE_STRINGS = 6400
A_ZONE_STRINGS_CUSTOM = 6736
A_KEYFOB_RECORDS = 46338
A_SIREN_RECORDS = 46818
A_KEYPAD_RECORDS = 46898
A_ZONE_RECORDS = 47218
RECORD_SIZE = 10

# Settings that can be read and written by index without a session, and the memory each
# one maps to. See docs/design/mock-panel.md, evidence key N6, for where the numbers come from.
INDEX_SCALARS = {
    0x30: A_PART_ENABLED,
    0x58: A_EXIT_DELAY,
    0x6B: A_BELL_TIME,
    0xED: A_ENTRY_DELAY_1,
    0xEE: A_ENTRY_DELAY_2,
}
INDEX_TABLES = {
    0x31: A_ZONE_TYPE,
    0x32: A_ZONE_NAME,
    0x33: A_ZONE_CHIME,
    0x36: A_PART_ZONE_DATA,
}
INDEX_DOWNLOAD_CODE = 0x0F
INDEX_IDENTITY = 0x24
SENSITIVE_INDEXES = frozenset({0x08, 0x0F, 0x1F, 0x3F, 0x40, 0x54, 0x55, 0x56, 0x82, 0x83, 0x9F, 0xA2, 0xAA, 0xE5, 0x11D, 0x13D})

STD_ZONE_STRINGS = [
    "Attic", "Back door", "Basement", "Bathroom", "Bedroom", "Child room", "Closet",
    "Den", "Dining room", "Downstairs", "Emergency", "Fire", "Front door", "Garage",
    "Garage door", "Guest room", "Hall", "Kitchen", "Laundry room", "Living room",
    "Master bath",
]
CUSTOM_ZONE_STRINGS = [f"Custom {i}" for i in range(1, 11)]


@dataclass
class Zone:
    number: int               # 1 based
    name_ref: int             # index into the panel's zone name strings
    zone_type: int
    device_type: int
    is_open: bool = False
    bypass: bool = False
    tamper: bool = False
    low_battery: bool = False
    tripped: bool = False     # alarm memory for this arm cycle

    @property
    def is_camera(self) -> bool:
        return self.device_type == DEV_CAMERA_PIR


def default_zones() -> list[Zone]:
    return [
        Zone(1, name_ref=12, zone_type=ZT_DELAY_1, device_type=DEV_CONTACT),      # front door
        Zone(2, name_ref=17, zone_type=ZT_PERIMETER, device_type=DEV_CONTACT),    # kitchen
        Zone(3, name_ref=16, zone_type=ZT_INTERIOR, device_type=DEV_MOTION),      # hall
        Zone(4, name_ref=19, zone_type=ZT_INTERIOR, device_type=DEV_CAMERA_PIR),  # living room
        Zone(5, name_ref=13, zone_type=ZT_PERIMETER, device_type=DEV_SHOCK),      # garage
        Zone(6, name_ref=11, zone_type=ZT_FIRE, device_type=DEV_SMOKE),           # smoke detector
    ]


@dataclass
class PanelConfig:
    """Every switch of the mock. The names are the `switch` column of the registry."""

    # ---- identity (synthetic)
    panel_ident: str = "1A2B3C"
    download_code: str = "5678"
    user_codes: list[str] = field(default_factory=lambda: ["1234", "2468"])
    installer_code: str = "7410"
    master_installer_code: str = "8520"
    zones: list[Zone] = field(default_factory=default_zones)
    # Off by default. A directory of settings maps: the image then also takes every default that
    # the resolved map for this panel gives, and every index in its B0 index file can be read.
    settings_map_dir: str = ""

    # ---- line
    baud: int = 9600                    # the panel's rate at power up
    turnaround_ms: float = 20.0         # end of a request to the first byte of the reply
    gap_ms: float = 5.0                 # between two frames the panel sends
    tx_checksum: str = "genuine"        # genuine, standard, plus_one
    ack_checksum: str = "mirror"        # mirror, standard, plus_one
    rx_checksum: str = "terminal_plus_one"   # terminal_plus_one, both, standard, any
    rx_partial_timeout_s: float = 1.0   # a part frame older than this is thrown away
    baud_switch_delay_ms: float = 0.0   # after the acknowledgement of a set-baud has left

    # ---- rules the master must keep
    min_gap_ms: float = 100.0           # 0 switches the rule off
    glue_ms: float = 100.0              # command after the 3C. 0 switches the rule off
    ack_policy: str = "note"            # off, note, resend, quiet
    ack_deadline_s: float = 4.0
    ack_resend_max: int = 2
    alive_timeout_s: float = 100.0      # 0 switches the rule off
    enrol_needs_code: bool = True
    setbaud_needs_user_code: bool = True
    arm_needs_user_code: bool = True
    bypass_needs_download_code: bool = True
    # A command (arm, disarm, mute, siren, panic, bypass) from a master that has not enrolled.
    # accept: it is obeyed if its code is right. deny: access denied. ignore: acknowledged, no effect.
    command_when_not_enrolled: str = "accept"
    alive_counts_acks: bool = True      # does an acknowledgement alone keep PowerLink alive

    # ---- rules of the firmware that the panel judges. The panel answers as it always did
    #      and records the breach, so a run can fail on it (docs/design/mock-panel.md section 3b).
    judge_login: bool = True            # S3: no login and no write unless disarmed and idle
    judge_session: bool = True          # S4, S5: one conversation, and no command into the installer period we caused
    judge_frame_shape: bool = True      # a command frame has the fixed bytes pyvisonic's send table gives it
    denied_login_limit: int = 3         # S9: logins answered with access denied in a row. 0 switches the rule off
    # S9 (fixt, test review F4): the row of refusals ends after a quiet day. The master makes one
    # automatic start every kStartFaultRetryMs (24 h) after its third denial (boot-recovery.md
    # section 6, T-N11 counts per start), so a refusal at least this old starts a new count.
    # Another code after a refusal stays a breach however long ago it was. 0: never forgotten
    denied_login_reset_s: float = 86400.0
    login_budget_per_hour: int = 30     # S9: logins in any hour. 0 switches the rule off
    start_login_max: int = 4            # S9: logins let in during one start of the master (kStartLoginMax). 0 switches it off
    unsolicited_ack: str = "violation"  # an acknowledgement with nothing to answer: violation, count
    judge_ack_form: bool = False        # a panel keep-alive to an enrolled master answered in the four-byte session form
    forbid_commands: frozenset[str] = frozenset()   # command names a test has declared gated off
    # A setting or table that the memory image does not model is answered with zeros instead of
    # being left unanswered (`unsatisfied`). Codes never: those stay as answer_code_index says.
    synthetic_settings: bool = False

    # ---- PowerLink
    keepalive_period_s: float = 30.0
    first_keepalive_s: float = 2.0
    enrol_request_after_loss: bool = False

    # ---- download and installer
    session_gap_s: float = 10.0         # 0 switches the rule off
    session_timeout_s: float = 30.0     # 0 means a session never times out
    one_command_per_bare_login: bool = True
    session_dies_on_other_class: bool = True
    installer_linger_s: float = 5.0
    installer_late_s: float = 0.0
    drop_arm_in_installer: bool = True
    refuse_login_when_armed: bool = True
    check_download_code: bool = True
    installer_event_on_login: bool = True
    answer_code_index: bool = True

    # ---- alarm cycle
    exit_delay_s: int = 30
    entry_delay_s: int = 30
    bell_minutes: int = 4
    bell_time_s: float | None = None    # None means bell_minutes * 60
    announce_order: str = "status_first"     # status_first, event_first
    exit_end_alarm_delay_event: bool = False
    alarm_report: str = "a7"            # a7, b0_3b, b0_13
    push_zone_bitmap: bool = True
    capture_on_alarm: bool = True
    capture_on_alarm_images: int = 1
    alarm_capture_zones: tuple[int, ...] = ()    # empty means every camera zone

    # ---- images. The names follow docs/design/film-streaming.md section 13 where it has one.
    image_first_s: float = 6.0
    image_next_after_ack_s: float = 6.0
    image_resend_after_s: float = 37.0
    image_resend_count: int = 3         # sends of one image in all
    image_ack_order: bool = True        # the second acknowledgement only after the panel answered the first
    image_07_without_10: str = "resend"      # resend, wait, abort
    image_late_ack: str = "accept"      # accept, ignore
    image_on_status_1: str = "resend_now"    # resend_now, resend_after_interval, ignore
    image_resend_always: bool = False
    image_breaks_on: str = "b0"         # b0, b0_and_a2, nothing
    image_first_total_ff: bool = True
    image_chunk: int = 0xC0
    image_jpeg_bytes: int = 420
    image_audio_bytes: int = 300
    image_bad_crc: frozenset[tuple[int, int]] = frozenset()    # (image id, which send) to damage
    image_damaged_asks: int = 2         # how often a master asks for a damaged file again before it may give the file up
    image_ack_late_ms: float = 0.0      # limit from the last byte of a file to the first acknowledgement. 0 is no limit
    image_next_late_ms: float = 0.0     # limit from the panel's answer to the second acknowledgement. 0 is no limit
    image_oversize: int = -1            # an image id to make very large. -1 is off
    image_oversize_bytes: int = 24000

    # ---- clock
    clock_offset_s: int = 0

    # ---- faults (all off)
    silent: bool = False
    dead_eeprom: bool = False
    no_keepalive: bool = False
    ignore_enrol: bool = False
    download_retry_next: int = 0        # answer the next n logins with 25 (retry later)
    download_retry_delay_s: int = 5     # the delay byte of that answer
    ignore_login_next: int = 0          # say nothing at all to the next n logins
    bad_checksum_next: int = 0
    truncate_next: int = 0
    drop_byte_next: int = 0
    busy_next: int = 0
    late_reply_s: float = 0.0
    late_reply_count: int = 0           # 0 means every reply while late_reply_s is set
    mute_classes: frozenset[int] = frozenset()

    def bell_seconds(self) -> float:
        return float(self.bell_time_s) if self.bell_time_s is not None else 60.0 * self.bell_minutes

    def permissive(self) -> "PanelConfig":
        """Every strict rule off. For unit tests and for the regression anchor only."""
        self.min_gap_ms = 0.0
        self.glue_ms = 0.0
        self.ack_policy = "off"
        self.alive_timeout_s = 0.0
        self.session_gap_s = 0.0
        self.session_timeout_s = 0.0
        self.session_dies_on_other_class = False
        self.installer_linger_s = 0.0
        self.drop_arm_in_installer = False
        self.refuse_login_when_armed = False
        self.image_ack_order = False
        self.image_breaks_on = "nothing"
        self.rx_checksum = "any"
        self.judge_login = False
        self.judge_session = False
        self.judge_frame_shape = False
        self.denied_login_limit = 0
        self.login_budget_per_hour = 0
        self.start_login_max = 0
        self.unsolicited_ack = "count"
        self.image_ack_late_ms = 0.0
        self.image_next_late_ms = 0.0
        return self

    def firmware(self) -> "PanelConfig":
        """The profile the firmware is judged against (docs/design/mock-panel.md section 3c).

        Every behaviour tagged CONFIRMED LIVE is at the value that was confirmed, where the
        default is looser than that, and the rules that only a firmware can be held to are on.
        The defaults stay as they are for the oracle: pyvisonic was recorded against them.
        """
        self.glue_ms = FIRMWARE_PROFILE["glue_ms"]
        self.installer_late_s = FIRMWARE_PROFILE["installer_late_s"]
        self.image_resend_always = FIRMWARE_PROFILE["image_resend_always"]
        self.alive_counts_acks = FIRMWARE_PROFILE["alive_counts_acks"]
        self.unsolicited_ack = FIRMWARE_PROFILE["unsolicited_ack"]
        self.image_ack_late_ms = FIRMWARE_PROFILE["image_ack_late_ms"]
        self.image_next_late_ms = FIRMWARE_PROFILE["image_next_late_ms"]
        self.synthetic_settings = FIRMWARE_PROFILE["synthetic_settings"]
        self.judge_ack_form = FIRMWARE_PROFILE["judge_ack_form"]
        return self


# The firmware profile as data: each switch, its value, and what the value rests on.
# docs/design/mock-panel.md section 3c is printed from this and a self-test compares the two.
FIRMWARE_PROFILE: dict[str, object] = {
    "glue_ms": 200.0,
    "installer_late_s": 1.0,
    "image_resend_always": True,
    "alive_counts_acks": False,
    "unsolicited_ack": "violation",
    "image_ack_late_ms": 250.0,
    "image_next_late_ms": 1500.0,
    "synthetic_settings": True,
    "judge_ack_form": True,
}
FIRMWARE_PROFILE_WHY: dict[str, str] = {
    "glue_ms": "D06, CONFIRMED LIVE: a command in the same instant as the 3C was dropped four times of four, and a 0.2 s pause "
               "fixed it (N4). 200 ms is the only gap known to work. The default of 100 ms is a guess between the two",
    "installer_late_s": "D09, CONFIRMED LIVE: the panel can read disarmed and report installer programming a moment later (N9). "
                        "The default of 0 never shows that. One second is a guess at the length of the moment",
    "image_resend_always": "I13, CONFIRMED LIVE, and N12 is the latest observation: every image is sent three times whatever the "
                           "master acknowledges. The default is the regime of N8, where an acknowledged image is not sent again",
    "alive_counts_acks": "R03 is a guess either way. A master that only ever acknowledges has stopped doing its own work, so the "
                         "firmware is held to sending a frame of its own inside the alive limit",
    "unsolicited_ack": "the count rule: acknowledgements never outnumber the good frames that wanted one. It is the default too, "
                       "and is listed here so that a scenario which loosens it must say so",
    "image_ack_late_ms": "docs/design/parity.md T18: the first image acknowledgement leaves at the oracle's time or up to 150 ms "
                         "later. 250 ms adds the 100 ms that timing-contract.md T-A06 lets the firmware wait before it. Measured by the panel",
    "image_next_late_ms": "docs/design/parity.md T18 and timing-contract.md T-A05: the second acknowledgement not later than "
                          "1.5 s after the panel answered the first",
    "judge_ack_form": "L08, CONFIRMED LIVE: the four-byte acknowledgement is the session form. pyvisonic answers a frame of type "
                      "40 and up with the five-byte form whenever it is enrolled, and none of its four-byte answers in the traces "
                      "answers a keep-alive in PowerLink. A keep-alive to an enrolled master answered in the session form is "
                      "`ack_form` (harness review M7)",
    "synthetic_settings": "not a behaviour: the mock cloud's strict profile reads fourteen settings and two tables that the memory "
                          "image does not model. A real panel has them all. The values are zeros and say nothing; only the "
                          "exchange is judged. Codes are never made up",
}


def _code(text: str) -> bytes:
    return bytes.fromhex(text)


def zone_record(zone: Zone) -> bytes:
    """Ten bytes: radio id (4, low byte first), one spare, device type, four more.

    pyvisonic calls a zone enrolled when bytes 2 to 5 are not all ff and bytes 6 to 9 are not
    all zero (py_visonic_devices.py:658). Byte 9 bits 0 and 1 are the enrol state in the
    settings map: 1 enrolled, 2 waiting for the device to join.
    """
    radio = 0x2000 + zone.number
    return bytes([radio & 0xFF, radio >> 8, 0x00, 0x00, 0x00, zone.device_type, 0x97, 0x2B, 0x02, 0x01])


def load_settings_map(map_dir: str, memory: bytearray) -> tuple[int, dict[int, int], dict[int, list[int]]]:
    """Lay every setting of the settings map into `memory`. Read only, and no bytecode is written.

    `map_dir` holds the per-panel map files and, one level up, the module that resolves their
    `extends` chain. The module is loaded from its file, not installed.

    The map gives the layout of about 4,200 settings but a default for few of them. Each setting
    gets its default if the map has one, else the first value its option list allows, else its
    minimum. A setting with none of the three is left at zero. Sensitive settings (codes,
    passwords, keys) are skipped, and so is any value the map itself cannot encode.

    Returns how many settings were written, and the index tables of the map's B0 index file:
    scalar index to address, and table index to the address of each element.
    """
    import importlib.util
    import json
    import os
    import sys

    module_path = os.path.join(map_dir, os.pardir, "settings_map.py")
    saved = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec = importlib.util.spec_from_file_location("_mock_panel_settings_map", module_path)
        if spec is None or spec.loader is None:
            raise FileNotFoundError(module_path)
        module = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = module          # dataclasses look their module up by name
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = saved
    name = f"pmax_{PANEL_TYPE_PM30}_{PANEL_MODEL}"
    smap = module.SettingsMap.load(os.path.join(map_dir, name + ".json"))
    written = 0
    for setting in smap:
        if setting.sensitive:
            continue
        value = setting.default
        if value is None and setting.options:
            value = next(iter(setting.options))
        if value is None:
            value = setting.min
        if value is None:
            continue
        addr, nbytes = smap.span(setting)
        try:
            raw = smap.encode(setting, value, bytes(memory[addr:addr + nbytes]))
        except (ValueError, NotImplementedError):
            continue
        memory[addr:addr + nbytes] = raw
        written += 1
    scalars: dict[int, int] = {}
    tables: dict[int, list[int]] = {}
    index_file = os.path.join(map_dir, f"b0_index_{name}.json")
    if os.path.exists(index_file):
        with open(index_file, encoding="utf-8") as f:
            for base, entry in json.load(f).items():
                addrs = [s.addr for s in smap if s.base == base and not s.sensitive]
                if not addrs or entry["index"] in SENSITIVE_INDEXES:
                    continue
                if entry["kind"] == "table":
                    tables[entry["index"]] = addrs
                else:
                    scalars[entry["index"]] = addrs[0]
    return written, scalars, tables


def build_memory(cfg: PanelConfig, e: bytearray | None = None) -> bytearray:
    """A 64 KiB image. One model feeds this image and every status reply.

    `e` is an image to write over, for when the settings map's defaults went in first.
    """
    if e is None:
        e = bytearray(0x10000)

    def put(addr: int, data: bytes) -> None:
        e[addr:addr + len(data)] = data

    e[A_ENTRY_DELAY_1] = cfg.entry_delay_s
    e[A_ENTRY_DELAY_2] = 15
    e[A_EXIT_DELAY] = cfg.exit_delay_s
    e[A_BELL_TIME] = cfg.bell_minutes
    e[A_PANEL_BYPASS] = 0x80                      # manual bypass. 3 has no entry in pyvisonic's table
    e[A_GSM_INSTALLED] = 0
    put(A_DISPLAY_NAME, b"MOCK PANEL      ")
    put(A_MASTER_CODE, _code(cfg.user_codes[0]))
    put(A_INSTALLER_CODE, _code(cfg.installer_code))
    put(A_MASTER_DL_CODE, _code(cfg.download_code))
    put(A_INSTALLER_DL_CODE, _code(cfg.download_code))
    put(A_SWITCH_TABLES, bytes([0xFF]) * (697 - A_SWITCH_TABLES))      # 255 = disabled
    e[A_PART_ENABLED] = 0
    put(A_PART_ZONE_DATA, bytes([1]) * 64)
    put(A_PANEL_EPROM, b"MOCK-EPROM 0.00 ")
    put(A_PANEL_SOFTWARE, b"MOCK-SW 0.00      ")
    put(A_PANEL_SERIAL, bytes.fromhex("000000000001"))
    e[A_PANEL_MODEL_CODE] = PANEL_MODEL
    e[A_PANEL_TYPE_CODE] = PANEL_TYPE_PM30
    put(A_ZONE_TYPE, bytes(64))
    put(A_ZONE_NAME, bytes([0x1F]) * 64)                                 # 31 = not installed
    put(A_ZONE_CHIME, bytes(64))
    for slot in range(48):
        text = cfg.user_codes[slot] if slot < len(cfg.user_codes) else "0000"
        put(A_USER_CODES + 2 * slot, _code(text))
    put(A_PANEL_IDENT, _code(cfg.panel_ident))
    put(A_SWITCH_ZONENAMES, bytes([0x1F]) * 16)
    for i, text in enumerate(STD_ZONE_STRINGS):
        put(A_ZONE_STRINGS + 16 * i, text.ljust(16).encode("ascii"))
    for i, text in enumerate(CUSTOM_ZONE_STRINGS):
        put(A_ZONE_STRINGS_CUSTOM + 16 * i, text.ljust(16).encode("ascii"))
    for zone in cfg.zones:
        e[A_ZONE_TYPE + zone.number - 1] = zone.zone_type
        e[A_ZONE_NAME + zone.number - 1] = zone.name_ref
        put(A_ZONE_RECORDS + RECORD_SIZE * (zone.number - 1), zone_record(zone))
    # One siren and one two-way keypad, so that the device tables are not empty.
    put(A_SIREN_RECORDS, bytes([0x31, 0x20, 0x00, 0x00, 0x00, 0x01, 0x97, 0x2B, 0x02, 0x01]))
    put(A_KEYPAD_RECORDS, bytes([0x41, 0x20, 0x00, 0x00, 0x00, 0x01, 0x97, 0x2B, 0x02, 0x01]))
    return e
