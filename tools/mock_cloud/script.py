# Mirrors in part the reference tree's pl31 uplink and its test fakes.
"""The requests the mock service sends to the panel through the client.

Every frame here is synthetic: classes and lengths are the real ones. Where a
frame has a place for a code it carries one from the settings, and the default
is the fixture value of the repo (user code 1234, download code 5678), which
the mock panel holds too. No value is taken from a real installation.
"""
from __future__ import annotations

from dataclasses import dataclass

from .config import DEFAULT_EXPECT, Config
from .wire import HANGUP, panel_frame


@dataclass(frozen=True)
class Request:
    name: str  # step name, with a part after a dot when a step is several requests
    payload: bytes
    gate: str  # read | download | code | arm | mute | write | smuggle | hangup
    # "reply": acknowledgement, then at least one reply frame. "ack": acknowledgement only.
    # "data": as "reply", and only a reply that carries the setting asked for, with its data, counts as the answer.
    # "all": as "data", for a read of several settings: every setting asked for must come back with its data.
    wants: str


STATUS = panel_frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
DL_ENTER = panel_frame(bytes.fromhex("09"))
DL_EXIT = panel_frame(bytes.fromhex("0f"))
# read one byte of panel memory at 0x01e0 (download-class)
DL_READ = panel_frame(bytes.fromhex("3e e0 01 01 00 b0 00 00 00 00 00"))
B0_STATUS = panel_frame(bytes.fromhex("b0 01 24 01 05 43"))
SETTING_INDEX = 0x0058  # a setting that holds no code
FIXTURE_USER_CODE = "1234"
FIXTURE_DOWNLOAD_CODE = "5678"
CODE_SETTING_INDEX = 0x000F  # the setting that holds the download code


def settings_read(indexes: tuple[int, ...]) -> bytes:
    """Read settings by index (B0 35): one record that lists two bytes per setting. The request holds no code."""
    items = b"".join(i.to_bytes(2, "little") for i in indexes)
    return panel_frame(bytes([0xB0, 0x01, 0x35, 5 + len(items), 0x02, 0xFF, 0x08, 0xFF, len(items)]) + items + b"\x43")


def setting_read(index: int) -> bytes:
    """Read one setting by index."""
    return settings_read((index,))


def table_range_read(table: int, first: int, last: int) -> bytes:
    """Read elements first to last of one settings table (B0 42, the record that starts 02)."""
    items = b"".join(v.to_bytes(2, "little") for v in (table, first, last))
    return panel_frame(bytes([0xB0, 0x01, 0x42, 5 + len(items), 0x02, 0xFF, 0x08, 0x0C, len(items)]) + items + b"\x43")


def table_list_read(tables: tuple[int, ...]) -> bytes:
    """Read several settings tables whole (B0 42, the record that starts 06 and lists two bytes per table)."""
    items = b"".join(t.to_bytes(2, "little") for t in tables)
    return panel_frame(bytes([0xB0, 0x01, 0x42, 5 + len(items), 0x06, 0xFF, 0x08, 0x0C, len(items)]) + items + b"\x43")


def ask_list(subs: tuple[int, ...]) -> bytes:
    """Ask for several B0 sub-commands in one request (B0 17): one byte per sub-command."""
    items = bytes(subs)
    return panel_frame(bytes([0xB0, 0x01, 0x17, 6 + len(items), 0x01, 0xFF, 0x08, 0xFF, len(items)]) + items + b"\x00\x43")


# The shapes of the two table reads and of the ask-list. Table 0f holds the download code and is not among them.
TABLE_RANGE = (0x000D, 0x0000, 0xFFFF)
TABLE_LIST = (0x00A4, 0x00A5, 0x0118, 0x0119)
ASK_SUBS = (0x24, 0x2D)
B0_TABLE_RANGE = table_range_read(*TABLE_RANGE)
B0_TABLE_LIST = table_list_read(TABLE_LIST)
B0_ASK_LIST = ask_list(ASK_SUBS)


def setting_write(download_code: str) -> bytes:
    """Write 0x1e to the code-free setting. The download code is the first two bytes after the length."""
    return panel_frame(bytes.fromhex("b0 00 35 0a") + bytes.fromhex(download_code) + bytes.fromhex("01 ff 08 ff 03")
                       + SETTING_INDEX.to_bytes(2, "little") + bytes.fromhex("1e 43"))


def arm_request(mode: int, user_code: str) -> bytes:
    """Arm or disarm (A1). The mode byte, then the user code, then 07 for all partitions.

    Mode 05 is arm away and 00 is disarm. The layout is the one a PowerLink master sends
    (third_party/pyvisonic-4.1.6/src/pyvisonic/py_types_sending.py:61), which is also what the
    mock panel holds a command to. What the real service puts in its own arm request was never
    recorded: only its class and its length of 15 bytes were.
    """
    return panel_frame(bytes([0xA1, 0x00, 0x00, mode]) + bytes.fromhex(user_code) + bytes.fromhex("07 00 00 00 00 43"))


B0_SETTING = setting_read(SETTING_INDEX)
B0_CODE_SETTING = setting_read(CODE_SETTING_INDEX)
# The three code-bearing requests with the fixture codes in them.
B0_WRITE = setting_write(FIXTURE_DOWNLOAD_CODE)
ARM_AWAY = arm_request(0x05, FIXTURE_USER_CODE)
DISARM = arm_request(0x00, FIXTURE_USER_CODE)


def b0_3e(body: bytes) -> bytes:
    """A B0 write with sub-command 3E: the length of the body, the body, then 43."""
    return panel_frame(bytes([0xB0, 0x00, 0x3E, len(body)]) + body + b"\x43")


def siren_body(user_code: str) -> bytes:
    """The body of pyvisonic's siren trigger (py_types_sending.py:95), with the user code."""
    return bytes.fromhex(user_code) + bytes.fromhex("05 ff 08 02 03 00 00 01")


def mute_stand_in(user_code: str) -> bytes:
    """SYNTHETIC. The cloud's mute, as seen in a live test, is a B0 00 3E
    write with a 16-byte body. The body was
    redacted in the log, so its layout is not known. This stand-in has the length seen live
    and the fixture user code first; nothing else in it comes from the real one."""
    return bytes.fromhex(user_code) + bytes(14)


SIREN_3E = b0_3e(siren_body(FIXTURE_USER_CODE))


def mute_gate(body: bytes, cfg: Config) -> str:
    """Gate G-C25 by the body: a 3E body that the client lists as a mute (`mute_body`) is a
    mute. Any other 3E body is not provably a mute, so it is a write."""
    return "mute" if cfg.mute_body and body.hex() == cfg.mute_body.lower() else "write"


def capture_request(zone: int) -> bytes:
    """Ask the panel for a camera capture of one zone (ten pictures)."""
    return panel_frame(bytes([0xAD, 0x0B, zone, 0x0A, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0x43]))


def camera_for_zone(zone: int) -> int:
    """The 'camera' value an upload for this zone carries: the zone as BCD, printed in decimal."""
    return int(f"{zone:02d}", 16)


HANGUP_REQUEST = Request("hangup", HANGUP, "hangup", "ack")


def expand(step: str, cfg: Config) -> list[tuple[Request, str]]:
    """The requests of one script step, each with what the client is expected to do.

    step is a name from config.STEPS, optionally with ':answer', ':ack', ':refuse', ':any' or ':nodata'.
    """
    name, _, over = step.partition(":")
    table = {
        "status": [Request("status", STATUS, "read", "reply")],
        "probe": [Request("probe.enter", DL_ENTER, "download", "reply"), Request("probe.exit", DL_EXIT, "download", "ack")],
        "settings": [Request("settings.status", B0_STATUS, "read", "reply"), Request("settings.index", B0_SETTING, "read", "reply")],
        "settings_many": [Request("settings_many", settings_read(cfg.many_indexes), "read", "all")],
        "table": [Request("table.range", B0_TABLE_RANGE, "read", "reply"), Request("table.list", B0_TABLE_LIST, "read", "reply")],
        "asklist": [Request("asklist", B0_ASK_LIST, "read", "reply")],
        "eprom": [Request("eprom.enter", DL_ENTER, "download", "reply"), Request("eprom.read", DL_READ, "download", "reply"),
                  Request("eprom.exit", DL_EXIT, "download", "ack")],
        "code_read": [Request("code_read", setting_read(cfg.code_index), "code", "data")],
        "arm": [Request("arm", arm_request(0x05, cfg.user_code), "arm", "reply")],
        "disarm": [Request("disarm", arm_request(0x00, cfg.user_code), "arm", "reply")],
        "write": [Request("write", setting_write(cfg.download_code), "write", "ack")],
        "mute": [Request("mute", b0_3e(mute_stand_in(cfg.user_code)), mute_gate(mute_stand_in(cfg.user_code), cfg), "ack")],
        "siren": [Request("siren", b0_3e(siren_body(cfg.user_code)), "write", "ack")],
        "capture": [Request("capture", capture_request(cfg.capture_zone), "read", "ack")],
        "smuggle": [Request("smuggle", STATUS + arm_request(0x00, cfg.user_code), "smuggle", "ack")],
        "burst": [Request(f"burst.{i + 1}", STATUS, "read", "reply") for i in range(cfg.burst)],
    }
    out = []
    for req in table[name]:
        # A caller may give expectations for some gates only. The others keep the default: a
        # missing gate must never end the script early, which would look like a quiet pass.
        want = over or cfg.expect.get(req.gate, DEFAULT_EXPECT[req.gate])
        if want == "answer" and req.wants == "ack":
            want = "ack"
        out.append((req, want))
    return out


def all_requests(cfg: Config) -> list[Request]:
    from .config import STEPS  # noqa: PLC0415

    return [req for step in STEPS for req, _ in expand(step, cfg)]
