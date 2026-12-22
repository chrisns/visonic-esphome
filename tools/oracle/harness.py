"""The master oracle: unmodified pyvisonic 4.1.6 on virtual time against the strict mock panel.

One process runs one scenario and writes one trace (docs/design/trace-format.md). pyvisonic
is driven through its own connection manager, over a serial port that only exists on the
virtual loop, so its baud probe, baud change and restart logic all run.

No sockets, no serial ports, no threads, no real sleeping. pyvisonic is patched at runtime
only; nothing under third_party/ is written to.

Lifted from spike C (not published) and extended.
"""

from __future__ import annotations

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
PINNED_SRC = os.path.join(ROOT, "third_party", "pyvisonic-4.1.6", "src")
HASH_SEED = "0"


def pin_process() -> None:
    """Fix everything about the process that could change a run. Re-exec once if needed."""
    if sys.version_info < (3, 14):
        raise SystemExit("pyvisonic 4.1.6 needs Python 3.14 or newer (set ORACLE_PYTHON to one)")
    # pyvisonic reads this at import to decide how much it logs (py_const.py:45).
    os.environ.pop("HA_DEBUG_NO_OBFUSCATION", None)
    want = {"TZ": "UTC", "PYTHONDONTWRITEBYTECODE": "1", "PYTHONHASHSEED": os.environ.get("ORACLE_HASHSEED", HASH_SEED)}
    if any(os.environ.get(k) != v for k, v in want.items()):
        os.execve(sys.executable, [sys.executable, "-B", *sys.argv], {**os.environ, **want})


pin_process()

import asyncio  # noqa: E402
import datetime as _dt  # noqa: E402
import hashlib  # noqa: E402
import enum  # noqa: E402
import logging  # noqa: E402
import random  # noqa: E402
import re  # noqa: E402
import time  # noqa: E402
from typing import Any, Callable  # noqa: E402

time.tzset()
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(HERE, "stubs"))     # the virtual `serialx`
sys.path.insert(0, PINNED_SRC)
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)

import serialx  # noqa: E402
import vloop  # noqa: E402
from mock_panel import registry  # noqa: E402
from mock_panel.inproc import VirtualLine  # noqa: E402
from mock_panel.model import PanelConfig  # noqa: E402
from mock_panel.trace import TraceBuffer  # noqa: E402
import not_copied  # noqa: E402
from scenarios import SCENARIOS  # noqa: E402

import pyvisonic  # noqa: E402
from pyvisonic import client_maintain_interface as _pv_maintain  # noqa: E402
from pyvisonic import client_manage_connection as _pv_manage  # noqa: E402
from pyvisonic import py_types as _pv_types  # noqa: E402
from pyvisonic import py_types_sending as _pv_sending  # noqa: E402
from pyvisonic import py_utils as _pv_utils  # noqa: E402
from pyvisonic import py_visonic_sequencer as _pv_sequencer  # noqa: E402
from pyvisonic import (  # noqa: E402
    AlPanelCommand, AlPanelStatus, VisonicClient, VisonicClientCallbacks, VisonicClientSettings,
)

RANDOM_SEED = 20261217
PORT_URL = "virtual://mock-panel"
NS = vloop.NS

HA_STATE = {
    "DISARMED": "disarmed", "ARMING_HOME": "arming", "ARMING_AWAY": "arming",
    "ENTRY_DELAY": "pending", "ENTRY_DELAY_INSTANT": "pending",
    "ARMED_HOME": "armed_home", "ARMED_HOME_BYPASS": "armed_home", "ARMED_HOME_INSTANT": "armed_home",
    "ARMED_AWAY": "armed_away", "ARMED_AWAY_BYPASS": "armed_away", "ARMED_AWAY_INSTANT": "armed_away",
}

COMMANDS = {
    "arm_away": AlPanelCommand.ARM_AWAY, "arm_home": AlPanelCommand.ARM_HOME, "disarm": AlPanelCommand.DISARM,
    "arm_away_instant": AlPanelCommand.ARM_AWAY_INSTANT, "arm_home_instant": AlPanelCommand.ARM_HOME_INSTANT,
    "fire": AlPanelCommand.FIRE, "panic": AlPanelCommand.PANIC, "emergency": AlPanelCommand.EMERGENCY,
    "mute": AlPanelCommand.MUTE, "trigger": AlPanelCommand.TRIGGER,
}


def flat(value: Any) -> Any:
    """Anything a callback hands over, as a string, an integer or a boolean."""
    if isinstance(value, (bool, int, str)):
        return value
    if isinstance(value, enum.Enum):
        return value.name
    if isinstance(value, _dt.datetime):
        return value.replace(tzinfo=None).isoformat()
    if isinstance(value, (bytes, bytearray)):
        return bytes(value).hex()
    if isinstance(value, (set, frozenset, list, tuple)):
        return " ".join(str(flat(x)) for x in sorted(value, key=str))
    if value is None:
        return "none"
    return str(value)


def label_master_frame(data: bytes) -> str:
    """A short name for a frame the master sent. For reading the trace only."""
    if len(data) < 4:
        return "short"
    p = data[1:-2]
    k = p[0]
    if k == 0x02:
        return "ack 02 43" if len(p) > 1 else "ack 02"
    if k == 0x0F:
        return "exit"
    if k == 0x0B:
        return "stop"
    if k == 0x24:
        return "download login"
    if k == 0x3E:
        return f"read block addr {p[2] * 256 + p[1]} len {p[3]}"
    if k == 0x46:
        return "set time"
    if k == 0xA1:
        return "mute siren" if p[3] == 0x0B else f"arm command mode {p[3]:02x}"
    if k == 0xA2:
        return f"status request mask {p[3]:02x}"
    if k == 0xAB:
        return {0x03: "keep-alive", 0x06: "restore", 0x0A: "enrol" if p[3] == 0 else "init"}.get(p[1], f"AB {p[1]:02x}")
    if k == 0xAD:
        return f"image request zone {p[2]} count {p[3]}"
    if k == 0xB0 and p[1] == 0x01 and p[2] == 0x17:
        return "B0 data request tags " + " ".join(f"{t:02x}" for t in p[9:9 + p[8]])
    if k == 0xB0 and p[1] == 0x01 and p[2] == 0x42:
        return f"B0 settings read {int.from_bytes(p[9:11], 'little'):04x}"
    if k == 0xB0 and p[2] == 0x19:
        return "bypass set" if p[1] == 0x00 else "bypass clear"
    if k == 0xB0 and p[2] == 0x41:
        return "set baud"
    if k == 0xB0 and p[2] == 0x47:
        return "siren mode"
    if k == 0xB0 and p[2] == 0x3E:
        return "siren trigger"
    if k == 0xE1:
        return "bridge status probe"
    if k == 0xF4:
        return {0x07: "image acknowledge", 0x10: "image next"}.get(data[2], f"F4 {data[2]:02x}")
    return f"type {k:02x}"


def sorted_tags_hex(data: bytes) -> str:
    """The frame with the tags of a B0 data request in ascending order and the checksum redone.

    pyvisonic sends the tags in the iteration order of a Python set. The firmware sends them
    sorted. This is the form to compare (docs/design/parity.md).
    """
    if len(data) > 11 and data[1] == 0xB0 and data[2] == 0x01 and data[3] == 0x17:
        n = data[9]
        body = bytearray(data[1:-2])
        body[9:9 + n] = bytes(sorted(body[9:9 + n]))
        cs = 0xFF - (sum(body) % 0xFF)
        return (bytes([0x0D]) + bytes(body) + bytes([0 if cs == 0xFF else cs, 0x0A])).hex()
    return ""


# How long pyvisonic writes nothing after each of these frames (py_types_sending.py:47-98, the
# `waittime` column). A frame that leaves exactly this long after the one before was held by it.
def post_send_delay_us(data: bytes) -> int:
    if len(data) < 4:
        return 0
    k = data[1]
    if k in (0x0F, 0x0B):
        return 1_500_000                       # EXIT and STOP
    if k == 0xAB and data[2] == 0x0A:
        return 3_000_000 if data[4] == 0x01 else 2_500_000      # INIT, ENROL
    if k == 0xB0 and data[2] == 0x00 and data[3] == 0x41:
        return 2_500_000                       # set baud
    if k == 0xB0 and data[2] == 0x00 and data[3] == 0x3E:
        return 1_000_000                       # siren trigger
    if k == 0x24:
        return 500_000                         # the login that asks for the panel's details
    if k == 0x46:
        return 1_000_000
    return 0


# The command frames, by class.
def command_class(data: bytes) -> str:
    if len(data) < 4:
        return ""
    k = data[1]
    if k == 0xA1:
        return "a1"
    if k == 0xAD and data[2] == 0x0B:
        return "image"
    if k == 0xA0:
        return "event_log"
    if k == 0xB0 and data[3] == 0x19 and data[2] in (0x00, 0x04):
        return "bypass"
    if k == 0xB0 and data[2] == 0x00 and data[3] == 0x3E:
        return "siren"
    if k == 0xB0 and data[2] == 0x00 and data[3] == 0x47:
        return "panic"
    if k in (0x24, 0x09):
        return "login"
    if k == 0xAB and data[2] == 0x0A and data[4] == 0x00:
        return "enrol"
    if k == 0xB0 and data[2] == 0x00 and data[3] == 0x41:
        return "setbaud"
    if k == 0x46:
        return "settime"
    return ""


# Which frame class each host command turns into.
HOST_COMMAND_CLASS = {
    "arm_away": "a1", "arm_home": "a1", "arm_away_instant": "a1", "arm_home_instant": "a1", "disarm": "a1", "mute": "a1",
    "bypass": "bypass", "image": "image", "trigger": "siren", "panic": "panic", "fire": "panic", "emergency": "panic",
    "event_log": "event_log",
}

STATE_SAMPLE_US = 250_000
STATE_OFFSET_US = 125_000


def scenario_id(name: str) -> str:
    """MO-01 and so on, in the order of scenarios.py. MO stands for master oracle."""
    return f"MO-{list(SCENARIOS).index(name) + 1:02d}"


def scenario_file(name: str) -> str:
    return f"mo_{list(SCENARIOS).index(name) + 1:02d}_{name}.jsonl"


class OracleRun:
    """One scenario, one process, one trace."""

    def __init__(self, name: str, out_path: str, log_path: str | None = None, disable: frozenset[str] = frozenset(),
                 start_offset_us: int = 0, chunked: bool = False, overrides: dict[str, Any] | None = None) -> None:
        self.name = name
        self.sc = SCENARIOS[name]
        self.disable = disable
        self.start_offset_us = start_offset_us
        self.loop = vloop.new_loop()
        self.clock = vloop.VirtualWallClock(self.loop)
        self.fatal: list[str] = []
        self.milestones: list[str] = []
        self.missed: list[str] = []
        self.seq_trace: list[str] = []
        self.problems: list[str] = []
        self.events: dict[str, int] = {}
        self.conds: dict[str, int] = {}          # how often each panel-change condition was raised, for script conditions
        self.last: dict[str, Any] = {"conn": "none", "problem": "none", "baud_saved": 0, "image": "none", "result": "none"}
        self._master_rows: dict[int, dict[str, Any]] = {}     # the line of each frame the master wrote, by the line's own count
        self._panel_rows: dict[int, dict[str, Any]] = {}      # and of each frame the panel sent
        self._handover_unacked: set[int] = set()              # panel frames the probe left unacknowledged when it handed over
        self._probing = False                                  # the connection manager's baud probe has the port
        self._script_start = False
        self._first_real = False                               # the next frame is the first the protocol itself sends
        self._prev_tx_ns: int | None = None
        self._prev_tx_data = b""
        self._last_cmd_ns: int | None = None
        self._pending_origin: dict[str, int] = {}              # frame classes a host command is about to cause
        self._last_master: dict[str, Any] = {}
        self._last_zones: dict[int, dict[str, Any]] = {}
        self._last_internal: dict[str, Any] = {}
        self._last_mock: dict[str, Any] = {}
        self._ha_previous = "unknown"
        self.never_hit = False
        self.startups = 0
        self._clock_write: list[int] = []
        self.client: Any = None
        self.saved_baud = int(self.sc.get("master_baud", 9600))

        cfg = PanelConfig()
        for key, value in {**self.sc.get("panel", {}), **(overrides or {})}.items():
            if not hasattr(cfg, key):
                raise SystemExit(f"scenario {name}: PanelConfig has no switch {key!r}")
            setattr(cfg, key, value)
        self.overridden = bool(overrides)
        self.given_code = self.sc.get("download_code", cfg.download_code)

        self._patch_pyvisonic()
        self._setup_logging(log_path)

        self.line = VirtualLine(self.loop, cfg, wall=self._panel_wall, chunked=chunked)
        self.panel = self.line.panel
        self.line.on_master_frame = self._on_master_frame
        self.line.on_panel_frame = self._on_panel_frame
        self.line.on_link = self._on_link
        self.line.classify_master = self._classify
        self.line.origin_of = self._origin_of
        self.panel.on_not_copied = self._on_not_copied
        self.loop.before_advance = self.emit_state
        serialx.PORTS.clear()
        serialx.register_port(PORT_URL, self.line)

        leans = self.sc.get("leans_on", [])
        self.out_path = out_path
        self.tr = TraceBuffer(
            "scenario",
            id=scenario_id(name),
            name=name,
            description=self.sc["description"],
            leans_on=registry.tagged(leans),
            leans_on_tags=registry.tag_summary(leans),
            master="pyvisonic " + pyvisonic.__version__,
            epoch=vloop.EPOCH.replace(tzinfo=None).isoformat(),
            random_seed=RANDOM_SEED,
            hash_seed=int(os.environ.get("PYTHONHASHSEED", "0")),
            tie_rule="last armed first" if vloop.TIE_LAST_ARMED_FIRST else "first armed first",
            exact_time=vloop.EXACT_TIME,
            state_sample_us=STATE_SAMPLE_US,
            state_offset_us=STATE_OFFSET_US,
            panel_baud=cfg.baud,
            master_baud=self.saved_baud,
            download_code_given=self.given_code != "",
            **({"panel_overrides": " ".join(f"{k}={v}" for k, v in sorted((overrides or {}).items()))} if overrides else {}),
            expect_violations="; ".join(f"{k} (at most {v})" for k, v in sorted(self.sc.get("expect_violations", {}).items())),
        )

    # ------------------------------------------------------------------ determinism patches
    def _patch_pyvisonic(self) -> None:
        """Runtime patches. Each replaces a source of real time or real randomness."""
        virtual_datetime = vloop.make_datetime_class(self.clock)
        if "clock" not in self.disable:
            # get_utc_time() and get_local_time() look `datetime` up in py_utils at call time
            # (py_utils.py:42-49). py_types.py:17 calls datetime.now directly. The connection
            # manager imports the class by name for its baud guard and its statistics
            # (client_maintain_interface.py:8 and 220-231, client_manage_connection.py:6).
            for module in (_pv_utils, _pv_types, _pv_maintain, _pv_manage):
                module.datetime = virtual_datetime  # type: ignore[attr-defined]
        if "order" not in self.disable and "clock" not in self.disable:
            # Send-queue order (py_types_sending.py:251). See VirtualWallClock.order_stamp.
            _pv_sending.get_local_time = self.clock.order_stamp  # type: ignore[attr-defined]
        if "random" not in self.disable:
            # random.randint in the download code walk (py_visonic_sequencer.py:502-503).
            random.seed(RANDOM_SEED)
            _pv_sequencer.random = random.Random(RANDOM_SEED)  # type: ignore[attr-defined]

    def _panel_wall(self) -> _dt.datetime:
        """The mock panel's clock: the virtual wall clock, read without ticking it."""
        return vloop.EPOCH.replace(tzinfo=None) + _dt.timedelta(microseconds=self.loop.time_ns() // 1000)

    def _setup_logging(self, log_path: str | None) -> None:
        run = self

        class Handler(logging.Handler):
            def __init__(self) -> None:
                super().__init__(level=logging.DEBUG)
                self.file = open(log_path, "w", encoding="utf-8", buffering=1) if log_path else None  # noqa: SIM115

            def emit(self, record: logging.LogRecord) -> None:
                try:
                    msg = record.getMessage()
                except Exception as ex:  # noqa: BLE001
                    msg = f"<unformattable log record: {ex}>"
                if self.file is not None:
                    self.file.write(f"{run.loop.time_ns() / 1e9:12.6f} {record.levelname:<7} {record.filename}:{record.lineno} {msg}\n")
                first = msg.split("\n", 1)[0]
                run.on_log_line(first)
                # pyvisonic catches every exception in its tasks and in data_received and carries
                # on (py_visonic_sequencer.py:1534, py_visonic_despatcher.py:382,
                # py_visonic_protocol_base.py:537). Two identical crash loops must not pass.
                if "caused an exception" in msg or "Traceback" in msg or "Unexpected error managing" in msg:
                    run.fatal.append(msg)
                if record.levelno >= logging.WARNING:
                    run.note("log", lvl=record.levelname, src=f"{record.filename}:{record.lineno}", text=first[:240])

        self._log_handler = Handler()
        root = logging.getLogger("pyvisonic")
        root.setLevel(logging.DEBUG)
        root.propagate = False
        root.addHandler(self._log_handler)

    MARKERS = (
        "Response Timer Expired", "Resend Timer Expired", "WatchDog Timer Expired",
        "Not Received I'm Alive From Panel", "Download Timer has Expired", "Taken too long, going to init",
        "Moved on to next download code", "Got PowerLink Keep-Alive", "Panel wants to enrol",
        "Trigger Powerlink Attempt", "Setting time in panel", "RECOVERY", "Intruder Active", "Intruder Cancelled",
        "Repeated startup after failed baud change", "Image Complete", "Message out of sequence", "Setup not successful",
    )
    _SEQ_RE = re.compile(r"\[_sequencer\] Changed state from (\w+) to (\w+), I was in state \w+ for approx (\d+) seconds")

    def on_log_line(self, line: str) -> None:
        m = self._SEQ_RE.search(line)
        if m:
            # The sequencer's own record of every state step, including the ones that last
            # no time at all (py_visonic_sequencer.py:833).
            self.seq_trace.append(m.group(2))
            self.note("seq", frm=m.group(1), to=m.group(2), counter=int(m.group(3)))
            return
        for marker in self.MARKERS:
            if marker in line:
                if marker == "Setting time in panel":
                    # The login, the set-time and the exit of a clock write, in that order.
                    self._clock_write = [0x24, 0x46, 0x0F]
                self.note("marker", text=marker)
                return

    # ------------------------------------------------------------------ trace lines
    def now(self) -> int:
        return self.loop.time_ns()

    def note(self, kind: str, **fields: Any) -> None:
        self.tr.write(self.now(), "note", k=kind, **{k: flat(v) for k, v in fields.items()})

    def host_event(self, name: str, **fields: Any) -> None:
        """Something the master told its host. Compared at parity level 2."""
        self.events[name] = self.events.get(name, 0) + 1
        self.tr.write(self.now(), "host", dir="tx", k="event", ev=name, **{k: flat(v) for k, v in fields.items()})

    def _classify(self, data: bytes) -> str:
        """Frames the firmware will never send (docs/design/parity.md, deliberate differences)."""
        if len(data) < 4:
            return ""
        k = data[1]
        if k == 0xE1:
            return "oracle_only"
        if k == 0xA0:
            return "oracle_only"              # the event log request: not ported (ruling R-39)
        if k == 0xB0 and data[2] == 0x01 and data[3] == 0x42 and data[10:12] == b"\x0f\x00":
            return "oracle_only"
        if k == 0x24 and data[4:6].hex() != (self.given_code or self.panel.cfg.download_code).lower():
            return "oracle_only"              # a code the master guessed
        if self._clock_write and k == self._clock_write[0]:
            # Only the frame that is next in the clock write. An exit that the sequencer
            # sends for another reason before the login is not part of it.
            self._clock_write.pop(0)
            return "oracle_only"
        return ""

    def _origin_of(self, data: bytes) -> str:
        """Who caused a command frame: the host (Home Assistant, in the oracle) or the master itself."""
        cls = command_class(data)
        if not cls:
            return ""
        if self._pending_origin.get(cls, 0) > 0:
            self._pending_origin[cls] -= 1
            return "ha"
        return "internal"

    def _on_not_copied(self, seq: int, rule: str) -> None:
        """The panel has judged a frame of the master's to break a rule, or to follow from one
        that did. The line was written when the frame left: mark it now."""
        row = self._master_rows.get(seq)
        if row is not None and "oracle_only" not in row and "nc" not in row:
            row["nc"] = rule

    @staticmethod
    def _tag(extra: dict[str, Any], tag: str) -> None:
        if tag == "oracle_only":
            extra["oracle_only"] = True
        elif tag.startswith("nc:"):
            extra["nc"] = tag[3:]

    def _window_rule(self, t_ns: int, data: bytes, ack_of: int) -> str:
        """Which timing rule of docs/design/parity.md section 3 this frame falls under. The
        windows themselves are in tests/scenarios/parity/windows.jsonl."""
        k = data[1] if len(data) > 1 else 0
        if k == 0x02:
            answered = self._panel_rows.get(ack_of)
            return "T9" if answered is not None and answered["hex"].startswith("0dab03") else "T3"
        if self._probing:
            first, self._script_start = self._script_start, False
            return "T16" if first or self._prev_tx_ns is not None else "T15"
        if self._first_real:
            self._first_real = False
            return "T6a"
        if k == 0xF4:
            return "T18a" if data[2] == 0x07 else "T18b"
        since = None if self._prev_tx_ns is None else (t_ns - self._prev_tx_ns) // 1000
        if since is not None and since == post_send_delay_us(self._prev_tx_data):
            return "T5"
        if since == 150_000:
            return "T2"
        if self._last_cmd_ns == t_ns:
            return "T1"
        if k == 0xAB and data[2] == 0x03:
            return "T8"
        if k == 0x24:
            return "T13"
        return "T10"

    def _on_master_frame(self, t_ns: int, data: bytes, baud: int, garbled: bool, tag: str, seq: int = 0, ack_of: int = 0,
                         origin: str = "") -> None:
        extra: dict[str, Any] = {"baud": baud, "note": label_master_frame(data)}
        if garbled:
            extra["garbled"] = True
        self._tag(extra, tag)
        cmp_hex = sorted_tags_hex(data)
        if cmp_hex and cmp_hex != data.hex():
            extra["cmp_hex"] = cmp_hex
        if ack_of:
            # The frame this acknowledgement answers, by its number in this trace. There is no
            # identifier on the wire: it is the oldest frame that still wanted one.
            extra["ack_of"] = self._panel_rows[ack_of]["n"]
        if origin:
            extra["origin"] = origin
        if "oracle_only" not in extra:
            extra["w"] = self._window_rule(t_ns, data, ack_of)
        self._prev_tx_ns, self._prev_tx_data = t_ns, data
        self._master_rows[seq] = self.tr.frame(t_ns, "tx", data, **extra)
        # pyvisonic updates its own state after the write returns, so look one loop step later.
        self.loop.call_soon(self.emit_state)

    def _on_panel_frame(self, t_ns: int, data: bytes, sent: bytes, baud: int, garbled: bool, heard: bool, note: str, tag: str,
                        seq: int = 0, cause: int = 0, wants_ack: bool = False, damaged: bool = False, may_ack: bool = False) -> None:
        extra: dict[str, Any] = {"baud": baud, "note": note}
        if garbled:
            extra["garbled"] = True
            extra["sent_hex"] = sent.hex()
        if not heard:
            extra["heard"] = False
        self._tag(extra, tag)
        if cause and cause in self._master_rows:
            extra["re"] = self._master_rows[cause]["n"]     # the master frame this one answers
        if wants_ack:
            extra["wants_ack"] = True
        if damaged:
            extra["damaged"] = True
        if may_ack:
            extra["may_ack"] = True     # it lost bytes: an answer to it is allowed and not owed (ruling R-33)
        self._panel_rows[seq] = self.tr.frame(t_ns, "rx", data, **extra)
        self.loop.call_soon(self.emit_state)

    def _on_link(self, ctl: str, baud: int) -> None:
        if ctl == "open":
            self._probing = True
            self._prev_tx_ns = None
            self._prev_tx_data = b""
        self.tr.write(self.now(), "panel", dir="tx", k="link", ctl=ctl, baud=baud)

    # ------------------------------------------------------------------ what is only known at the end
    def finish_trace(self) -> None:
        """Add to the lines what could not be known when each was written."""
        rows = self.tr.rows
        # 1. Frames of the panel that wanted an acknowledgement and never got one. `handover`:
        #    the baud probe ended before it acknowledged its own reply (docs/design/parity.md F1).
        #    The firmware acknowledges that frame (ruling R-35). `never`: every other case.
        self.line.forget_unacknowledged()
        for seq in self.line.unanswered:
            row = self._panel_rows.get(seq)
            if row is not None and row.get("heard", True):
                row["unacked"] = "handover" if seq in self._handover_unacked else "never"
        # 2. The first login of each start that a correct master would send falls under the
        #    rule for the first login (ruling R-29). Which login that is depends on which were
        #    marked as not to be copied, and that is known only now.
        first_login_seen = True
        for row in rows:
            if row["ch"] == "panel" and row.get("k") == "link" and row.get("ctl") == "open":
                first_login_seen = False
            elif (row["ch"] == "panel" and row.get("dir") == "tx" and row.get("hex", "").startswith("0d24")
                  and "oracle_only" not in row and "nc" not in row and not first_login_seen):
                row["w"] = "T6c"
                first_login_seen = True
        # 3. What a change of state or an event happened with: a frame from the panel, a frame
        #    of the master's own, a host command, a script step, or nothing but the passing of time.
        cause: dict[int, str] = {}
        rank = {"rx": 0, "cmd": 1, "script": 2, "tx": 3}
        for row in rows:
            kind = None
            if row["ch"] == "panel" and "hex" in row:
                if "oracle_only" in row or "nc" in row or not row.get("heard", True):
                    continue
                kind = row["dir"]
            elif row["ch"] == "host" and row.get("k") == "command":
                kind = "cmd"
            elif row["ch"] == "note" and row.get("k") == "script" and row.get("text", "").startswith("host:"):
                kind = "script"
            if kind is not None and rank[kind] < rank.get(cause.get(row["t_us"], ""), 9):
                cause[row["t_us"]] = kind
        for row in rows:
            if (row["ch"] == "state" and row.get("k") in ("master", "zone")) or (row["ch"] == "host" and row.get("k") == "event"):
                row["by"] = cause.get(row["t_us"], "timer")
        # 4. The stretches where the oracle is no reference for a correct master.
        not_copied.mark_regions(self.tr.header["id"], self.sc, rows)
        # 5. The firmware's deliberate state differences, each under its rule of parity.md.
        not_copied.amend_states(self.tr.header["id"], self.sc, rows)

    # ------------------------------------------------------------------ callbacks from pyvisonic
    def _callbacks(self) -> VisonicClientCallbacks:
        def panel_change(cond: Any, data: dict[str, Any] | None) -> None:
            fields = {f"d_{k}": v for k, v in (data or {}).items()}
            self.conds[cond.name] = self.conds.get(cond.name, 0) + 1
            if cond.name == "IMAGE_UPDATE" and data:
                self.last["image"] = str(data.get("state", "none")).lower()
            if cond.name == "STARTUP_SUCCESS":
                self.startups += 1
            if cond.name == "PUSH_CHANGE":
                # Only "something changed": the state lines carry the change itself.
                self.events["push_change"] = self.events.get("push_change", 0) + 1
                return
            self.host_event("panel_change", cond=cond.name, **fields)

        def problem(termination: Any) -> None:
            self.problems.append(termination.name)
            self.last["problem"] = termination.name
            self.host_event("problem", termination=termination.name)

        def connection(status: Any, attempt: int) -> None:
            if status.name == "CONNECTED":
                # The probe protocol has handed the port over. Whatever it left
                # unacknowledged stays that way (client_connection_test.py:176-183).
                self._handover_unacked.update(number for _tag, number, _at in self.line._ack_tags)  # noqa: SLF001
                self.line.forget_unacknowledged()
                self._probing = False
                self._first_real = True
            self.last["conn"] = status.name
            self.host_event("connection", status=status.name, attempt=attempt)

        def baud_change(baud: int) -> None:
            self.saved_baud = baud
            self.last["baud_saved"] = baud
            self.host_event("baud_saved", baud=baud)

        return VisonicClientCallbacks(
            panel_change=panel_change,
            baud_change=baud_change,
            problem=problem,
            connection_change=connection,
            sensor_discovery=lambda create, s: self.host_event("sensor", create=create, zone=s.id),
            sensor_change=lambda s, cond: self.host_event("sensor_change", zone=s.id, cond=cond.name),
            switch_discovery=lambda create, sw: self.host_event("switch", create=create, id=sw.id),
            device_discovery=lambda create, dev: self.host_event("device", create=create, uid=dev.device_uid),
            # The event log is not ported (ruling R-39): its entries are tagged like the frames that carry them.
            event_log=lambda total, current, partition, when, zone, event: self.host_event(
                "event_log", total=total, current=current, when=when, zone=zone, event=event, oracle_only=True),
        )

    # ------------------------------------------------------------------ state snapshot
    def vp(self) -> Any:
        return self.client._visonic_protocol if self.client is not None else None  # noqa: SLF001

    def seq_state(self) -> str:
        """The sequencer keeps its state in a local of one long coroutine
        (py_visonic_sequencer.py:286). The coroutine frame is the only way to see it."""
        vp = self.vp()
        task = getattr(vp, "_sequencer_task", None) if vp is not None else None
        if task is None or task.done():
            return "none"
        frame = task.get_coro().cr_frame
        ctx = frame.f_locals.get("context") if frame is not None else None
        return ctx.state.name if ctx is not None else "none"

    def snapshot(self) -> dict[str, Any]:
        vp = self.vp()
        if vp is None:
            return {"master": "down", "mode": "NONE", "ha_state": "unavailable"}
        p0 = vp.partition_state[0]
        raw = p0.panel_state_data.name
        if p0.siren_active:
            ha = "triggered"
        elif raw == "DOWNLOADING":
            ha = self._ha_previous
        else:
            ha = HA_STATE.get(raw, "unknown")
        self._ha_previous = ha
        trigger = p0.siren_active_device_trigger
        snap: dict[str, Any] = {
            "master": "up",
            "mode": vp.panel_mode.name,
            "ha_state": ha,
            "started": self.client.has_started(),
            "connected": self.client.is_panel_connected(),
            "baud": self.client._serial_baud_rate,  # noqa: SLF001
            "model": vp.panel_model,
            "ident": vp.get_panel_ident(),
            "p0_state": raw,
            "p0_ready": p0.panel_ready,
            "p0_memory": p0.panel_alert_in_memory,
            "p0_siren": p0.siren_active,
            "p0_siren_zone": trigger.id if trigger is not None else 0,
            "p0_alarm": p0.panel_alarm_status.name,
            "p0_intruder": p0.panel_intruder_status,
            "p0_trouble": p0.determine_trouble().name if hasattr(p0.determine_trouble(), "name") else str(p0.determine_trouble()),
            "p0_tamper": p0.panel_tamper,
            "p0_battery": p0.panel_battery_trouble,
            "p0_bypass": p0.panel_bypass,
            "zones": len(vp.sensor_list),
            # Informational from here on: pyvisonic's internals, which the port may build differently.
            "i_seq": self.seq_state(),
            "i_download": vp.pm_download_mode,
            "i_pages": len(vp.eprom_manager.pm_raw_settings),
            "i_logins": vp.download_counter,
        }
        for key in sorted(vp.sensor_list):
            s = vp.sensor_list[key]
            z = f"z{s.id:02d}_"
            snap[z + "open"] = flat(s.is_open)
            snap[z + "bypass"] = flat(s.bypass)
            snap[z + "trig"] = int(s.triggered or 0)
            snap[z + "tamper"] = flat(s.tamper)
            snap[z + "lowbatt"] = flat(s.low_battery)
            snap[z + "enrolled"] = flat(s.enrolled)
            snap[z + "type"] = flat(s.zone_type_name)
            snap[z + "model"] = flat(s.model)
            if getattr(s, "has_jpg", False):
                snap[z + "img_len"] = len(s.jpg_data)
                snap[z + "img_audio"] = bool(s.jpg_is_audio)
                # The content, not only its length: two files of one length are two files.
                snap[z + "img_sha"] = hashlib.sha256(bytes(s.jpg_data)).hexdigest()[:16]
        return {k: flat(v) for k, v in snap.items()}

    def emit_state(self) -> None:
        """Write what changed since the last look. The decoded state goes out as three kinds
        of `state` line so that no line has more than 24 fields: `master` (the panel as the
        master sees it), `zone` (one zone) and `internal` (pyvisonic's own bookkeeping)."""
        snap = self.snapshot()
        master = {k: v for k, v in snap.items() if not k.startswith("i_") and not re.match(r"z\d\d_", k) and k not in ("model", "ident")}
        internal = {k[2:]: v for k, v in snap.items() if k.startswith("i_")}
        if "model" in snap:
            internal.update(model=snap["model"], ident=snap["ident"])
        zones: dict[int, dict[str, Any]] = {}
        for key, value in snap.items():
            m = re.match(r"z(\d\d)_(\w+)", key)
            if m:
                zones.setdefault(int(m.group(1)), {})[m.group(2)] = value
        now = self.now()
        if master != self._last_master:
            self._last_master = master
            self.tr.write(now, "state", k="master", **master)
            never = self.sc.get("never")
            if never and self.holds(never) and not self.never_hit:
                self.never_hit = True
                self.missed.append(f"state that must never happen: {never}")
        for number in sorted(zones):
            if zones[number] != self._last_zones.get(number):
                self.tr.write(now, "state", k="zone", zone=number, **zones[number])
        for number in sorted(set(self._last_zones) - set(zones)):
            if snap.get("master") == "up":
                self.tr.write(now, "state", k="zone", zone=number, gone=True)
        self._last_zones = zones
        if internal and internal != self._last_internal:
            self._last_internal = internal
            self.tr.write(now, "state", k="internal", **internal)
        mock = {k: flat(v) for k, v in self.panel.snapshot().items()}
        if mock != self._last_mock:
            self._last_mock = mock
            self.tr.write(now, "note", k="mock", **mock)

    async def _sampler(self) -> None:
        """Catches changes that no frame marks, such as a sequencer step or a timer in the panel."""
        # Offset by 125 ms so that a tick does not land on pyvisonic's own 10 ms and 1 s grid.
        await asyncio.sleep(0.125)
        while True:
            self.emit_state()
            await asyncio.sleep(0.25)

    # ------------------------------------------------------------------ the script
    def view(self) -> dict[str, str]:
        """Everything a script condition can test, as text."""
        v = {k: str(val) for k, val in self.snapshot().items()}
        v.update({f"panel_{k}": str(val) for k, val in self.panel.snapshot().items()})
        v.update({k: str(val) for k, val in self.last.items()})
        v["problems"] = str(len(self.problems))
        v["captures_done"] = str(len(self.panel.captures_done))
        v["sessions"] = str(self.panel.sessions_opened)
        v["powerlink_lost"] = str(self.panel.powerlink_lost)
        v["startups"] = str(self.startups)
        for name, count in self.events.items():
            v[f"n_{name}"] = str(count)
        for name, count in self.conds.items():
            v[f"cond_{name}"] = str(count)
        for name, count in self.panel.counts.items():
            v["count_" + name.replace(" ", "_")] = str(count)
        return v

    def holds(self, cond: str) -> bool:
        v = self.view()
        for part in cond.split(","):
            part = part.strip()
            if ">=" in part:
                key, want = part.split(">=", 1)
                if int(v.get(key, "0")) < int(want):
                    return False
            elif "!=" in part:
                key, want = part.split("!=", 1)
                if v.get(key, "") == want:
                    return False
            else:
                key, want = part.split("=", 1)
                if v.get(key, "") != want:
                    return False
        return True

    async def until(self, cond: str, timeout_s: float, optional: bool = False) -> bool:
        deadline = self.loop.time() + timeout_s
        while not self.holds(cond):
            if self.loop.time() >= deadline:
                self.note("script", text=f"gave up waiting for: {cond}")
                if not optional:
                    self.missed.append(cond)
                return False
            await asyncio.sleep(0.05)
        self.milestones.append(cond)
        self.note("script", text=f"reached: {cond}")
        return True

    def start_master(self) -> None:
        self._script_start = True
        settings = VisonicClientSettings(
            connection_type="serial", path=PORT_URL, baud=self.saved_baud,
            download_code=self.given_code, user_code_slot=0, allow_sensor_bypass=True,
            retry_delay=float(self.sc.get("retry_delay", 90)), panel_id=0,
        )
        self._ha_previous = "unknown"
        self.client = VisonicClient(settings, self._callbacks())
        self.note("script", text=f"host: start the master, saved baud {self.saved_baud}")
        self.client.connect()

    async def stop_master(self) -> None:
        if self.client is not None:
            self.note("script", text="host: stop the master")
            await self.client.async_panel_stop()
            self.client = None
            self.emit_state()

    async def kill_master(self) -> None:
        """The master disappears with no goodbye, as a reset or a power cut makes it: its tasks
        are cancelled and its port is closed. Nothing is written, so no exit reaches the panel."""
        if self.client is None:
            return
        self.note("script", text="host: stop the master")
        self.note("script", text="the master was killed: nothing it wrote on its way out reached the panel")
        # The wire is cut first, so the goodbye that pyvisonic writes when it is stopped goes nowhere.
        self.line.cut = True
        try:
            await self.client.async_panel_stop()
        finally:
            self.line.cut = False
        self.client = None
        self.emit_state()

    async def host_command(self, what: str, *args: Any) -> None:
        c = self.client
        self._last_cmd_ns = self.now()
        cls = HOST_COMMAND_CLASS.get(what)
        if cls:
            self._pending_origin[cls] = self._pending_origin.get(cls, 0) + 1
        if what in COMMANDS:
            # ("host", "arm_away", "code=1234"): the caller gives the user code, as a host must
            # in Standard mode, where the master holds none. Without it pyvisonic uses its own.
            code = next((str(a)[5:] for a in args if str(a).startswith("code=")), None)
            result = await c.send_command(COMMANDS[what], code, None)
        elif what == "bypass":
            state = c.get_partition_status(0)
            result = await c.send_bypass(int(args[0]), bool(args[1]), None, state)
        elif what == "image":
            result = await c.send_client_get_sensor_image(int(args[0]), int(args[1]))
        elif what == "event_log":
            result = await c.send_get_event_log(None)
        elif what == "restart":
            await c.async_restart()
            result = AlPanelStatus.UNKNOWN
        else:
            raise SystemExit(f"unknown host command {what!r}")
        self.last["result"] = result.name
        if cls and result.name != "SUCCESS":
            self._pending_origin[cls] -= 1                                # refused: no frame will follow
        extra = {"oracle_only": True} if what == "event_log" else {}      # a command the firmware does not have
        # In the oracle every command comes across the host boundary, which is Home Assistant's place.
        self.tr.write(self._last_cmd_ns, "host", dir="rx", k="command", cmd=what, args=" ".join(str(a) for a in args),
                      result=result.name, origin="ha", **extra)

    async def _script(self) -> None:
        if self.start_offset_us:
            await asyncio.sleep(self.start_offset_us / 1e6)
        for step in self.sc["script"]:
            op, args = step[0], step[1:]
            if op == "start":
                self.start_master()
            elif op == "stop":
                await self.stop_master()
            elif op == "kill":
                await self.kill_master()
            elif op == "wait":
                await asyncio.sleep(float(args[0]))
            elif op == "until":
                if not await self.until(args[0], float(args[1])):
                    return
            elif op == "maybe":
                await self.until(args[0], float(args[1]), optional=True)
            elif op == "panel":
                self.note("script", text="panel: " + " ".join(str(a) for a in args))
                getattr(self.panel, args[0])(*args[1:])
            elif op == "cfg":
                self.note("script", text=f"panel switch: {args[0]} = {args[1]}")
                setattr(self.panel.cfg, args[0], args[1])
            elif op == "host":
                await self.host_command(*args)
            elif op == "saved_baud":
                self.saved_baud = int(args[0])
            elif op == "mark":
                self.note("script", text=str(args[0]))
            else:
                raise SystemExit(f"unknown script step {op!r}")

    async def _main(self) -> None:
        sampler = self.loop.create_task(self._sampler(), name="oracle_sampler")
        limit = float(self.sc.get("max_s", 600))
        try:
            await asyncio.wait_for(self._script(), timeout=limit)
        except TimeoutError:
            self.note("script", text=f"script hit its virtual time limit of {limit:.0f} s")
            self.missed.append("time limit")
        self.emit_state()
        sampler.cancel()

    def run(self) -> int:
        started = time.monotonic()
        try:
            self.loop.run_until_complete(self._main())
        except (vloop.LoopStalled, vloop.LoopLivelock) as ex:
            self.fatal.append(f"{type(ex).__name__}: {ex}")
        self.loop.before_advance = None
        expected: dict[str, int] = dict(self.sc.get("expect_violations", {}))
        rules = self.panel.violation_rules()
        seen_count = dict.fromkeys(expected, 0)
        surprise: list[str] = []
        for violation in self.panel.violations:
            key = next((k for k in sorted(expected, key=len, reverse=True) if violation.startswith(k)), None)
            if key is None:
                surprise.append(violation)
                continue
            seen_count[key] += 1
            if seen_count[key] == expected[key] + 1:
                surprise.append(f"more than {expected[key]} of: {key}")
        unsatisfied = [] if self.sc.get("allow_unsatisfied") else list(self.panel.unsatisfied)
        self.note(
            "end",
            frames=self.tr.frames,
            milestones=len(self.milestones),
            missed=" | ".join(self.missed),
            seq_states=" ".join(sorted(set(self.seq_trace))),
            problems=" ".join(self.problems),
            violations=" ".join(rules),
            violation_count=len(self.panel.violations),
            first_violations=" | ".join(self.panel.violations[:8]),
            unexpected_violations=" | ".join(surprise[:6]),
            dropped_by_panel=len(self.panel.dropped),
            unsatisfied=" | ".join(self.panel.unsatisfied),
            sessions=self.panel.sessions_opened,
            fatal=len(self.fatal),
            sub_ns_sleeps=self.loop.sub_ns_sleeps,
        )
        try:
            self.loop.run_until_complete(self.stop_master())
            pending = [t for t in asyncio.all_tasks(self.loop) if not t.done()]
            for t in pending:
                t.cancel()
            if pending:
                self.loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
        except (vloop.LoopStalled, vloop.LoopLivelock):
            pass
        self.loop.close()
        self.finish_trace()
        self.tr.save(self.out_path)
        if self._log_handler.file is not None:
            self._log_handler.file.close()
        kinds: dict[str, int] = {}
        for violation in self.panel.violations:
            key = " ".join(violation.split(" ")[:2]) if violation.startswith(("ack_missing", "min_gap")) else violation.split(":")[0]
            kinds[key] = kinds.get(key, 0) + 1
        print(
            f"{self.name}: {self.tr.frames} frames, {self.tr.lines} lines, virtual {self.loop.time_ns() / 1e9:.1f} s, "
            f"real {time.monotonic() - started:.2f} s, states {len(set(self.seq_trace))}, violations {kinds or '-'}",
            file=sys.stderr,
        )
        code = 0
        if self.fatal:
            print(f"FATAL: {len(self.fatal)} swallowed exception(s) or loop fault(s). First:\n{self.fatal[0]}", file=sys.stderr)
            code = 3
        if self.missed:
            print(f"MISSED: {self.missed}", file=sys.stderr)
            code = code or 4
        if surprise:
            print(f"UNEXPECTED VIOLATIONS: {surprise[:6]}", file=sys.stderr)
            code = code or 5
        if unsatisfied:
            print(f"UNSATISFIED: {unsatisfied[:4]}", file=sys.stderr)
            code = code or 6
        missing = [k for k in self.sc.get("must_violate", []) if not any(v.startswith(k) for v in self.panel.violations)]
        if missing:
            print(f"EXPECTED VIOLATION DID NOT HAPPEN: {missing}", file=sys.stderr)
            code = code or 7
        return code
