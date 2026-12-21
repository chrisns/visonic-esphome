# Reply formats follow pyvisonic 4.1.6's parser; the session and settings paths follow the reference tree's test fake.
"""The strict mock PowerMaster-30.

One class, no asyncio, no sockets and no clock of its own. The caller gives it a scheduler
(virtual or real) and a function that takes the frames it transmits. Input is raw bytes
tagged with the baud rate they were sent at.

What each behaviour rests on (seen live, taken from pyvisonic's parser, or guessed) is in
registry.py and in the table of docs/design/mock-panel.md. A rule the master breaks is
recorded in `violations` and has the consequence that table gives.

Citations are file:line in third_party/pyvisonic-4.1.6/src/pyvisonic.
"""

from __future__ import annotations

import datetime as _dt
from collections import deque
from dataclasses import dataclass
from typing import Any, Callable, Protocol

from . import images, wire
from .model import (
    A_ZONE_NAME, A_ZONE_RECORDS, A_ZONE_TYPE, DEV_CONTACT, INDEX_DOWNLOAD_CODE, INDEX_IDENTITY, INDEX_SCALARS,
    INDEX_TABLES, PANEL_MODEL, PANEL_TYPE_PM30, RECORD_SIZE, SENSITIVE_INDEXES, ZT_DELAY_1, ZT_DELAY_2,
    ZT_EMERGENCY, ZT_FIRE, ZT_INTERIOR, ZT_INTERIOR_FOLLOW, ZT_PERIMETER, ZT_PERIMETER_FOLLOW,
    PanelConfig, Zone, build_memory, load_settings_map, zone_record,
)
from .wire import TERMINAL, MasterFrame

NS = 1_000_000_000
MS = 1_000_000

# Status bytes (py_partition_state.py:127-153).
ST_DISARMED = 0x00
ST_EXIT_HOME = 0x01
ST_EXIT_AWAY = 0x02
ST_ENTRY = 0x03
ST_ARMED_HOME = 0x04
ST_ARMED_AWAY = 0x05
ST_DOWNLOADING = 0x07
ST_INSTALLER = 0x08

# Event codes (py_enum.py:155-239).
EV_ALARM_INTERIOR = 0x01
EV_ALARM_PERIMETER = 0x02
EV_ALARM_DELAY = 0x03
EV_ALARM_AUDIBLE = 0x05   # "audible 24 hour alarm": the mock's guess for a siren the master triggered
EV_TAMPER_SENSOR = 0x06
EV_PANIC_PANEL = 0x0C
EV_TAMPER_SENSOR_RESTORE = 0x16
EV_ALARM_CANCEL = 0x1C
EV_FIRE = 0x20
EV_EMERGENCY = 0x23
EV_ARMED_HOME = 0x51
EV_ARMED_AWAY = 0x52
EV_DISARM = 0x55
EV_INSTALLER = 0x61

USER_DEVICE_BASE = 97     # user 1 in an event frame (py_visonic_message_handling.py:93)

# Frame types that belong to a download session. An acknowledgement never ends one.
DOWNLOAD_CLASS = frozenset({0x02, 0x09, 0x0A, 0x0B, 0x0F, 0x24, 0x3D, 0x3E, 0x46})
# Panel frame types the master has to acknowledge (py_types_receiving.py:49-87).
NEEDS_ACK = frozenset({0x06, 0x07, 0x08, 0x0F, 0x25, 0x3C, 0x3F, 0xA0, 0xA5, 0xA7, 0xAB, 0xAD, 0xB0})
PLUS_ONE_CLASSES = frozenset({0x07, 0xA7, 0xAB, 0xB0})

EPOCH = _dt.datetime(2026, 3, 14, 9, 26, 53)

# Rules whose breach is one frame of the master's: that frame is the thing a correct master
# does not send. The oracle tags such a frame, and what the panel answers to it, in its traces.
FRAME_RULES = frozenset({
    "login_while_armed", "login_during_image", "login_repeat_denied", "login_budget", "start_login_max", "session_gap",
    "foreign_frame_in_session", "command_in_installer", "write_while_armed", "forbidden_command", "malformed_frame",
    "ack_unsolicited", "ack_form", "acked_damaged_image", "image_ack_early", "image_ack_order",
    "image_ack_wrong", "image_ack_late", "min_gap", "glue", "bad_checksum", "unknown_frame", "b0_during_image", "a2_during_image",
})
# The safety invariant behind each rule that has one (docs/design/safety-gates.md section 0).
RULE_INVARIANT = {
    "login_while_armed": "S3", "login_during_image": "S3", "write_while_armed": "S3", "session_gap": "S5",
    "foreign_frame_in_session": "S4", "command_in_installer": "S5", "login_repeat_denied": "S9", "login_budget": "S9", "start_login_max": "S9",
    "forbidden_command": "S7", "b0_during_image": "S4", "a2_during_image": "S4",
}
# Names a test may put in `forbid_commands`.
COMMAND_NAMES = frozenset({"arm", "disarm", "mute", "siren", "panic", "fire", "emergency", "bypass", "image", "login",
                           "enrol", "setbaud", "write", "settime", "device"})

RF_CLASS_BY_PREFIX = {"104": 0x2D, "101": 0x2A, "120": 0x01, "140": 0x04, "170": 0x35}
DEVTYPE_ZONE = 0x03


class Scheduler(Protocol):
    def now_ns(self) -> int: ...

    def call_at_ns(self, when_ns: int, fn: Callable[..., None], *args: Any) -> Any: ...


@dataclass
class TxFrame:
    data: bytes
    note: str
    baud: int = 0
    start_ns: int = 0
    end_ns: int = 0
    tag: str = ""          # copied from the master frame that caused this one, if any
    cause: int = 0         # the caller's number of the master frame this one answers. 0: the panel sent it unasked
    wants_ack: bool = False    # a good frame of a type the master has to acknowledge
    damaged: bool = False      # a fault switch damaged it on the way out


@dataclass
class _Tx:
    data: bytes
    note: str
    not_before: int
    needs_ack: bool
    token: object | None = None
    on_sent: Callable[[], None] | None = None
    resends: int = 0
    tag: str = ""
    cause: int = 0
    damaged: bool = False


@dataclass
class _Capture:
    zone: int
    uid: int
    files: list[tuple[int, bytes]]      # (image id, bytes). The audio clip is last, with id 0
    requested: bool
    index: int = 0
    sends: int = 0
    first_header_sent: bool = False
    stage: str = "idle"                 # idle, sending, want_ack, want_next
    ack_done_ns: int = 0                # when the panel's answer to the image acknowledgement had left
    timer: Any = None
    token: object | None = None
    acked: bool = False                 # the current image got both acknowledgements
    all_acked: bool = True
    damaged: bool = False               # this send of the current image went out damaged
    sent_done_ns: int = 0               # when the last byte of this send left
    transmissions: int = 0              # times the current image has gone out, asked for or not
    asked_again: int = 0                # times the master has asked for the current image again (F4 07, status 1)


class MockPanel:
    def __init__(
        self,
        sched: Scheduler,
        cfg: PanelConfig | None = None,
        on_tx: Callable[[TxFrame], None] | None = None,
        on_tx_start: Callable[[TxFrame], None] | None = None,
        wall: Callable[[], _dt.datetime] | None = None,
    ) -> None:
        self.sched = sched
        self.cfg = cfg or PanelConfig()
        self.on_tx = on_tx or (lambda f: None)
        self.on_tx_start = on_tx_start or (lambda f: None)
        self._wall = wall
        # Index number to memory address, for settings read and written without a session.
        self.index_scalars: dict[int, int] = dict(INDEX_SCALARS)
        self.index_tables: dict[int, list[int]] = {i: [base + n for n in range(64)] for i, base in INDEX_TABLES.items()}
        self.map_settings = 0
        image = None
        if self.cfg.settings_map_dir:
            image = bytearray(0x10000)
            self.map_settings, scalars, tables = load_settings_map(self.cfg.settings_map_dir, image)
            self.index_scalars.update(scalars)
            self.index_tables.update(tables)
        self.memory = build_memory(self.cfg, image)      # the model is written last, so it wins
        self.zones: dict[int, Zone] = {z.number: z for z in self.cfg.zones}

        # link
        self.baud = self.cfg.baud
        self._reader = wire.MasterFrameReader()
        self._txq: deque[_Tx] = deque()
        self._tx_busy = False
        self._tx_free_ns = 0
        self._last_rx_end_ns: int | None = None      # last byte of the previous master frame
        self._last_chunk_ns = 0
        self.rx_tag = ""               # set by the caller around rx_bytes; replies carry it
        self.rx_seq = 0                # the caller's number of the master frame in hand; replies carry it as `cause`
        self.rx_origin = ""            # who caused the master frame in hand: ha, cloud, internal. Empty: not known
        self._await_ack: deque[tuple[_Tx, Any, int]] = deque()
        self._damaged_ns: deque[int] = deque()       # when each damaged frame that would have wanted an acknowledgement left
        self._quiet = False
        self._killed_session_now = False             # the frame in hand has just ended a session

        # alarm cycle
        self.arm = "disarmed"          # disarmed, exit_home, exit_away, armed_home, armed_away, entry
        self.armed_mode = ""           # home or away while not disarmed
        self.instant = False
        self.alarm: str | None = None  # intruder, fire, panic, emergency
        self.alarm_memory = False
        self.trouble_battery = False
        self.trouble_tamper = False
        self.trouble_comms = False
        self._arm_gen = 0
        self._bell_gen = 0
        self._entry_zone = 0

        # sessions
        self.session: dict[str, Any] | None = None
        self.session_ended_ns: int | None = None
        self.session_ended_owner = ""  # who had opened the session that ended last: master, other
        self._denied_logins = 0        # logins answered with access denied since the last one that was let in
        self._denied_code = ""
        self._denied_last_ns = 0       # when the last of them was refused
        self._login_times: deque[int] = deque()
        self._start_logins = 0  # logins let in since the master's port opened or it last enrolled
        self._not_ready = False
        self._last_3c_end_ns: int | None = None
        self._session_timer: Any = None
        self.sessions_opened = 0

        # PowerLink
        self.enrolled = False
        self._last_master_ns = 0
        self._alive_timer: Any = None
        self._keepalive_gen = 0
        self.powerlink_lost = 0

        # images
        self.capture: _Capture | None = None
        self._capture_queue: deque[_Capture] = deque()
        self._next_uid = 0x0E
        self.captures_done: list[dict[str, Any]] = []

        # flood
        self._flood_gen = 0

        # records
        self.b0_counter = 0x40
        self.event_log: list[tuple[int, int, int]] = []     # (panel seconds, device, event)
        self.violations: list[str] = []
        self.violation_log: list[dict[str, Any]] = []       # the same, with the time, the frame and who caused it
        self.on_not_copied: Callable[[int, str], None] = lambda seq, rule: None
        self.commands: list[dict[str, Any]] = []            # every command frame of the master: when, what, from whom, the outcome
        self.ack_latency = {"count": 0, "max_ns": 0, "sum_ns": 0}
        self.image_ack_latency = {"count": 0, "max_ns": 0, "min_ns": 0}
        self.image_next_latency = {"count": 0, "max_ns": 0}
        self.unsatisfied: list[str] = []
        self.counts: dict[str, int] = {}
        self.dropped: list[str] = []       # what the panel chose not to act on, in order
        self._rx_in_hand = False

    # ================================================================== helpers
    def now(self) -> int:
        return self.sched.now_ns()

    def _later(self, seconds: float, fn: Callable[..., None], *args: Any) -> Any:
        return self.sched.call_at_ns(self.now() + round(seconds * NS), fn, *args)

    def _count(self, what: str) -> None:
        self.counts[what] = self.counts.get(what, 0) + 1

    def _violation(self, rule: str, detail: str = "") -> None:
        self.violations.append(f"{rule}: {detail}" if detail else rule)
        self._count(f"violation {rule}")
        seq = self.rx_seq if rule in FRAME_RULES else 0
        self.violation_log.append({"t_ns": self.now(), "rule": rule, "detail": detail, "frame": seq,
                                   "origin": self.rx_origin, "invariant": RULE_INVARIANT.get(rule, "")})
        if rule in FRAME_RULES and self._rx_in_hand:
            self._not_copied(rule)

    def _not_copied(self, rule: str) -> None:
        """The master frame in hand is one a correct master does not send. What the panel
        answers to it carries the mark too, so a trace can leave both out."""
        if not self.rx_tag:
            self.rx_tag = f"nc:{rule}"
        if self.rx_seq:
            self.on_not_copied(self.rx_seq, rule)

    def master_gone(self) -> None:
        """The master's end of the line was closed or opened. A session it had open is now
        one that nobody owns, and whatever it had been refused is forgotten."""
        if self.session is not None:
            self.session["owner"] = "other"
        self._denied_logins = 0
        self._denied_code = ""
        self._damaged_ns.clear()
        self._start_logins = 0

    def _command(self, what: str) -> dict[str, Any]:
        """Note a command frame of the master and who caused it. A test can declare a command
        gated off: then the frame itself is the breach, whatever the panel goes on to do."""
        rec = {"t_ns": self.now(), "what": what, "origin": self.rx_origin or "unknown", "outcome": "obeyed", "frame": self.rx_seq}
        self.commands.append(rec)
        del self.commands[:-500]
        if what in self.cfg.forbid_commands:
            self._violation("forbidden_command", f"{what} from {rec['origin']}: the test said no such frame may reach the panel")
        return rec

    def violation_rules(self) -> list[str]:
        return sorted({v.split(":", 1)[0] for v in self.violations})

    def panel_time(self) -> _dt.datetime:
        base = self._wall() if self._wall is not None else EPOCH + _dt.timedelta(microseconds=self.now() // 1000)
        return base + _dt.timedelta(seconds=self.cfg.clock_offset_s)

    def _zone_bits(self, pred: Callable[[Zone], bool]) -> bytes:
        v = 0
        for z in self.zones.values():
            if pred(z):
                v |= 1 << (z.number - 1)
        return v.to_bytes(8, "little")

    def _per_zone(self, value: Callable[[Zone], int], default: int) -> bytes:
        out = bytearray([default] * 64)
        for z in self.zones.values():
            out[z.number - 1] = value(z)
        return bytes(out)

    def ready(self) -> bool:
        return not any(z.is_open and not z.bypass for z in self.zones.values())

    def in_installer(self) -> bool:
        """True for a few seconds after a session: the panel reads as installer programming."""
        if self.session_ended_ns is None or self.cfg.installer_linger_s <= 0:
            return False
        since = (self.now() - self.session_ended_ns) / NS
        return self.cfg.installer_late_s <= since < self.cfg.installer_late_s + self.cfg.installer_linger_s

    def installer_busy(self) -> bool:
        """The panel IS in installer programming, whether or not it reports it yet. With
        `installer_late_s` set, it reads disarmed for that long first and is busy all the same."""
        if self.session_ended_ns is None or self.cfg.installer_linger_s <= 0:
            return False
        since = (self.now() - self.session_ended_ns) / NS
        return since < self.cfg.installer_late_s + self.cfg.installer_linger_s

    def status_byte(self) -> int:
        if self.session is not None:
            return ST_DOWNLOADING
        if self.in_installer():
            return ST_INSTALLER
        return {
            "disarmed": ST_DISARMED, "exit_home": ST_EXIT_HOME, "exit_away": ST_EXIT_AWAY, "entry": ST_ENTRY,
            "armed_home": ST_ARMED_HOME, "armed_away": ST_ARMED_AWAY,
        }[self.arm]

    def _flags(self) -> int:
        f = 0x01 if self.ready() else 0x00
        if self.alarm_memory:
            f |= 0x02
        if self.trouble_battery or self.trouble_tamper or self.trouble_comms:
            f |= 0x04
        if any(z.bypass for z in self.zones.values()):
            f |= 0x08
        return f

    def snapshot(self) -> dict[str, Any]:
        """The panel's own truth, flat, for traces and tests."""
        return {
            "arm": self.arm, "alarm": self.alarm or "none", "status": self.status_byte(), "baud": self.baud,
            "session": self.session["kind"] if self.session else "none", "installer": self.in_installer(),
            "enrolled": self.enrolled, "ready": self.ready(),
            "open": self._zone_bits(lambda z: z.is_open).hex(), "bypass": self._zone_bits(lambda z: z.bypass).hex(),
            "capture": (self.capture.stage if self.capture else "none"),
            "violations": len(self.violations),
        }

    def judge(self) -> dict[str, Any]:
        """What the panel measured about its master, flat, for a runner to judge on."""
        ms = lambda ns: round(ns / MS)  # noqa: E731
        ack, first, second = self.ack_latency, self.image_ack_latency, self.image_next_latency
        return {
            "acks": ack["count"], "ack_latency_max_ms": ms(ack["max_ns"]),
            "ack_latency_mean_ms": ms(ack["sum_ns"] / ack["count"]) if ack["count"] else 0,
            "image_acks": first["count"], "image_ack_latency_max_ms": ms(first["max_ns"]), "image_ack_latency_min_ms": ms(first["min_ns"]),
            "image_nexts": second["count"], "image_next_latency_max_ms": ms(second["max_ns"]),
            "awaiting_ack": len(self._await_ack), "commands": len(self.commands),
        }

    # ================================================================== transmit
    def _plus_one(self, payload: bytes) -> bool:
        mode = self.cfg.tx_checksum
        has_terminal = len(payload) > 1 and payload[-1] == TERMINAL
        if mode == "plus_one":
            return has_terminal
        if mode == "genuine":
            return has_terminal and payload[0] in PLUS_ONE_CLASSES
        return False

    def _emit(self, payload: bytes, note: str, *, reply: bool = True, token: object | None = None,
              on_sent: Callable[[], None] | None = None, raw: bytes | None = None, needs_ack: bool | None = None) -> None:
        """Queue one frame. Frames leave in the order they were queued."""
        if self.cfg.silent:
            return
        kind = payload[0]
        if kind in self.cfg.mute_classes:
            self._count(f"muted {kind:02x}")
            return
        data = raw if raw is not None else wire.frame(payload, self._plus_one(payload))
        fault = ""
        if kind not in (0x02, 0xF4):
            data, fault = self._apply_faults(data)
        if needs_ack is None:
            needs_ack = kind in NEEDS_ACK
        # Ruling R-33 (parity.md D19). The panel cannot know that its frame was damaged on the
        # wire. One that arrives whole with a bad checksum still wants its acknowledgement: the
        # master's reader frames it at its length and answers it, as pyvisonic does. One that
        # lost bytes may or may not be completed by that reader from what follows, so it is not
        # owed an answer, and an answer to it is counted (`_master_ack`), not judged.
        damaged = bool(fault) and needs_ack
        needs_ack = needs_ack and fault in ("", "checksum")
        delay = self.cfg.turnaround_ms * MS if reply else 0
        if reply and kind != 0x02 and self._late() > 0:
            delay += round(self._late() * NS)
            if self.cfg.late_reply_count > 0:
                self.cfg.late_reply_count -= 1
                if self.cfg.late_reply_count == 0:
                    self.cfg.late_reply_s = 0.0
        self._txq.append(_Tx(data, note, self.now() + round(delay), needs_ack, token, on_sent, 0, self.rx_tag,
                             self.rx_seq if self._rx_in_hand else 0, damaged))
        self._pump()

    def _late(self) -> float:
        return self.cfg.late_reply_s if self.cfg.late_reply_s > 0 else 0.0

    def _apply_faults(self, data: bytes) -> tuple[bytes, str]:
        """The frame as it leaves, and the fault that damaged it: checksum, truncated, dropped or ""."""
        cfg = self.cfg
        if cfg.bad_checksum_next > 0:
            cfg.bad_checksum_next -= 1
            self._count("fault bad checksum")
            return data[:-2] + bytes([(data[-2] + 0x10) & 0xFF]) + data[-1:], "checksum"
        if cfg.truncate_next > 0:
            cfg.truncate_next -= 1
            self._count("fault truncated")
            return data[: max(3, len(data) // 2)], "truncated"
        if cfg.drop_byte_next > 0:
            cfg.drop_byte_next -= 1
            self._count("fault dropped byte")
            mid = len(data) // 2
            return data[:mid] + data[mid + 1:], "dropped"
        return data, ""

    def _pump(self) -> None:
        if self._tx_busy or not self._txq:
            return
        item = self._txq.popleft()
        self._tx_busy = True
        start = max(item.not_before, self._tx_free_ns, self.now())
        self.sched.call_at_ns(start, self._tx_start, item)

    def _tx_start(self, item: _Tx) -> None:
        start = self.now()
        end = start + len(item.data) * wire.byte_ns(self.baud)
        out = TxFrame(item.data, item.note, self.baud, start, end, item.tag, item.cause, item.needs_ack, item.damaged)
        self.on_tx_start(out)
        self.sched.call_at_ns(end, self._tx_done, item, out)

    def _tx_done(self, item: _Tx, out: TxFrame) -> None:
        self._tx_free_ns = out.end_ns + round(self.cfg.gap_ms * MS)
        self._tx_busy = False
        self._count(f"tx {item.data[1]:02x}")
        self.on_tx(out)
        if item.needs_ack and self.cfg.ack_policy != "off":
            timer = self._later(self.cfg.ack_deadline_s, self._ack_overdue, item)
            self._await_ack.append((item, timer, out.end_ns))
        if item.damaged and not item.needs_ack:
            self._damaged_ns.append(out.end_ns)  # it lost bytes: an answer to it is not owed
        if item.on_sent is not None:
            item.on_sent()
        self._pump()

    def _drop_queued(self, token: object) -> int:
        kept = deque(i for i in self._txq if i.token is not token)
        n = len(self._txq) - len(kept)
        self._txq = kept
        return n

    def _ack(self, f: MasterFrame | None, short: bool, note: str = "") -> None:
        """Acknowledge a master frame. `short` is the 4 byte form used for session traffic."""
        if short:
            self._emit(b"\x02", note or "ack 02")
            return
        mode = self.cfg.ack_checksum
        plus = mode == "plus_one" or (mode == "mirror" and f is not None and f.cs == wire.CS_PLUS_ONE)
        payload = b"\x02\x43"
        self._emit(payload, note or "ack 02 43", raw=wire.frame(payload, plus))

    def _denied(self, why: str) -> None:
        self._count("access denied")
        self._emit(b"\x08", f"access denied: {why}")

    def _command_allowed(self, f: MasterFrame, what: str) -> bool:
        """Gate for a command that changes the alarm: arm, disarm, mute, siren, panic, bypass.

        The switch says what a master that has not enrolled gets. Nothing recorded says which a
        real panel does, so every value is a guess. True means carry on.
        """
        mode = self.cfg.command_when_not_enrolled
        if self.enrolled or mode == "accept":
            return True
        self._count("command from a master that is not enrolled")
        self.dropped.append(f"{what}: the master is not enrolled")
        if mode == "deny":
            self._denied(f"{what} from a master that is not enrolled")
        else:
            self._ack(f, short=False, note=f"ack 02 43 ({what} ignored: the master is not enrolled)")
        return False

    # -- the master's acknowledgements
    def _ack_overdue(self, item: _Tx) -> None:
        for entry in list(self._await_ack):
            if entry[0] is item:
                self._await_ack.remove(entry)
                break
        else:
            return
        self._violation("ack_missing", f"{item.data[1]:02x} {item.note}")
        policy = self.cfg.ack_policy
        if policy == "resend":
            if item.resends < self.cfg.ack_resend_max:
                note = item.note if item.resends else item.note + " (resent, not acknowledged)"
                again = _Tx(item.data, note, self.now(), True, item.token, None, item.resends + 1, item.tag, item.cause)
                self._count("resent unacknowledged")
                self._txq.append(again)
                self._pump()
        elif policy == "quiet":
            self._quiet = True
            self._count("went quiet")

    def _master_ack(self, t_start: int, payload: bytes = b"\x02\x43") -> None:
        """One acknowledgement from the master. The count rule: acknowledgements never
        outnumber the good frames that wanted one. There is no identifier on the wire, so the
        oldest such frame is taken as the one answered."""
        if self._await_ack:
            item, timer, sent_ns = self._await_ack.popleft()
            _cancel(timer)
            if self.cfg.judge_ack_form and self.enrolled and payload == b"\x02" and item.data[1:3] == b"\xab\x03":
                self._violation("ack_form", "the panel's keep-alive answered in the four-byte session form")
            waited = max(0, t_start - sent_ns)
            self.ack_latency["count"] += 1
            self.ack_latency["sum_ns"] += waited
            self.ack_latency["max_ns"] = max(self.ack_latency["max_ns"], waited)
            return
        self._count("ack with nothing outstanding")
        horizon = self.now() - round(self.cfg.ack_deadline_s * NS)
        while self._damaged_ns and self._damaged_ns[0] < horizon:
            self._damaged_ns.popleft()
        if self._damaged_ns:
            # Nothing whole was waiting, and a frame that lost bytes went out a moment ago. The
            # master's reader may have completed it from the bytes that followed: no breach.
            self._damaged_ns.popleft()
            self._count("ack of a frame that lost bytes")
        elif self.cfg.unsolicited_ack == "violation":
            self._violation("ack_unsolicited", "an acknowledgement with no frame to answer")

    # ================================================================== receive
    def rx_bytes(self, data: bytes, baud: int, t_first_ns: int, t_last_ns: int) -> None:
        """Bytes from the master. Call this when the last of them has arrived."""
        if self.cfg.silent:
            return
        if baud != self.baud:
            # The panel's UART reads noise. Nothing in it is a frame, so nothing is answered.
            seen = wire.resample(data, baud, self.baud)
            self._count("rx wrong baud bytes")
            self.counts["rx garbage"] = self.counts.get("rx garbage", 0) + len(seen)
            return
        if self._reader.pending() and (t_first_ns - self._last_chunk_ns) > self.cfg.rx_partial_timeout_s * NS:
            self._reader.reset()
            self._violation("partial_frame", "a part frame from the master was never finished")
        self._last_chunk_ns = t_last_ns
        bn = wire.byte_ns(baud)
        garbage_before, unknown_before = self._reader.garbage, self._reader.unknown
        self._rx_in_hand = True
        try:
            for f in self._reader.feed(data):
                self._on_frame(f, t_first_ns + max(f.start, 0) * bn, t_first_ns + f.end * bn)
        finally:
            self._rx_in_hand = False
        if self._reader.unknown != unknown_before:
            self._violation("unknown_frame", "a frame type the panel does not know")
        elif self._reader.garbage != garbage_before:
            self._count("rx garbage")

    def _checksum_ok(self, f: MasterFrame) -> bool:
        mode = self.cfg.rx_checksum
        if mode == "any" or f.cs in (wire.CS_STANDARD, wire.CS_CRC16):
            return True
        if f.cs == wire.CS_PLUS_ONE:
            return mode == "both" or (mode == "terminal_plus_one" and f.has_terminal)
        return False

    def _on_frame(self, f: MasterFrame, t_start: int, t_end: int) -> None:
        kind = f.kind
        prev_end, self._last_rx_end_ns = self._last_rx_end_ns, t_end
        self._count(f"rx {kind:02x}")
        if not self._checksum_ok(f):
            self._violation("bad_checksum", wire.hx(f.data[:3]))
            self.dropped.append(f"{kind:02x} bad checksum")
            return
        if kind != 0x02 or self.cfg.alive_counts_acks:
            self._last_master_ns = t_end
        self._quiet = False
        self._killed_session_now = False
        if kind == 0x02:
            self._master_ack(t_start, f.payload)
            return
        if self.cfg.min_gap_ms > 0 and prev_end is not None and (t_start - prev_end) < self.cfg.min_gap_ms * MS:
            self._violation("min_gap", f"{kind:02x} came {(t_start - prev_end) / MS:.1f} ms after the previous frame")
            self.dropped.append(f"{kind:02x} too soon after the previous frame")
            return
        p = f.payload
        if self.session is not None and self.session.get("tainted"):
            # Everything sent into a session that should never have been opened follows from that login.
            self._not_copied(self.session["tainted"])
        if self.session is not None and not self._is_session_frame(p):
            if self.cfg.judge_session and self.session.get("owner") == "master":
                self._violation("foreign_frame_in_session", f"{kind:02x} sent into the master's own download session")
            if self.cfg.session_dies_on_other_class:
                self._count("session killed by another frame class")
                self._killed_session_now = True
                self._end_session(quiet=True, why=f"frame {kind:02x} sent into the session")
        elif self.session is not None:
            self._touch_session()
        if self.cfg.judge_frame_shape:
            wrong = wire.shape_fault(p)
            if wrong:
                self._violation("malformed_frame", f"{kind:02x}: {wrong}")
        handler = getattr(self, f"_rx_{kind:02x}", None)
        if handler is None:
            self.unsatisfied.append(f"no handler for type {kind:02x}")
            self._violation("unknown_frame", f"type {kind:02x}")
            return
        handler(f, p, t_start)

    @staticmethod
    def _is_session_frame(p: bytes) -> bool:
        if p[0] in DOWNLOAD_CLASS:
            return True
        # Settings reads and writes, and device enrol and delete, are served inside a session too.
        return p[0] == 0xB0 and len(p) > 2 and p[2] in (0x25, 0x35, 0x42)

    # ================================================================== sessions
    def _touch_session(self) -> None:
        _cancel(self._session_timer)
        self._session_timer = None
        if self.session is not None and self.cfg.session_timeout_s > 0:
            self._session_timer = self._later(self.cfg.session_timeout_s, self._session_timeout)

    def _session_timeout(self) -> None:
        if self.session is None:
            return
        self._count("session timed out")
        # 06 is what the master's parser calls a time out (py_visonic_message_handling.py:224-227).
        self._emit(b"\x06", "06 session timed out", reply=False)
        self._end_session(quiet=True, why="timeout")

    def _end_session(self, quiet: bool, why: str) -> None:
        if self.session is None:
            return
        _cancel(self._session_timer)
        self._session_timer = None
        self.session_ended_owner = self.session.get("owner", "other")
        self.session = None
        self.session_ended_ns = self.now()
        self._count(f"session ended ({why.split(' ')[0]})")
        if not quiet:
            self._emit(b"\x0f", "0f panel closed the session", reply=False)

    def _judge_login(self, kind: str, code: str) -> str:
        """Safety invariants S3 and S9, as the panel can see them. Returns the rule broken, or ""."""
        cfg = self.cfg
        self._command("login")
        now = self.now()
        self._login_times.append(now)
        while self._login_times and self._login_times[0] <= now - 3600 * NS:
            self._login_times.popleft()
        broken = ""
        if cfg.judge_login and (self.arm != "disarmed" or self.alarm is not None):
            broken = "login_while_armed"
            self._violation(broken, f"login {kind} while the panel is {self.arm}{' and in alarm' if self.alarm else ''}")
        elif cfg.judge_login and self.capture is not None:
            broken = "login_during_image"
            self._violation(broken, f"login {kind} while a capture is on its way")
        if (cfg.denied_login_limit > 0 and self._denied_logins > 0 and cfg.denied_login_reset_s > 0
                and now - self._denied_last_ns >= cfg.denied_login_reset_s * NS):
            # A quiet day since the last refusal: a new start of the master, a new count. The code
            # it was refused with is still remembered (G-N07: never another code).
            self._denied_logins = 0
            self._count("denied logins forgotten after a quiet day")
        if cfg.denied_login_limit > 0 and (self._denied_logins > 0 or self._denied_code):
            if code and self._denied_code and code != self._denied_code:
                broken = broken or "login_repeat_denied"
                self._violation("login_repeat_denied", "a refused login was tried again with another code")
            elif self._denied_logins >= cfg.denied_login_limit:
                broken = broken or "login_repeat_denied"
                self._violation("login_repeat_denied", f"a login after {self._denied_logins} refusals in a row")
        if cfg.login_budget_per_hour > 0 and len(self._login_times) > cfg.login_budget_per_hour:
            broken = broken or "login_budget"
            self._violation("login_budget", f"{len(self._login_times)} logins inside an hour")
        return broken

    def _login_denied(self, why: str, code: str) -> None:
        self._denied_logins += 1
        self._denied_code = code
        self._denied_last_ns = self.now()
        self.commands[-1]["outcome"] = "denied"
        self._denied(why)

    def _login(self, f: MasterFrame, kind: str, broken: str = "") -> None:
        cfg = self.cfg
        self._count(f"login {kind}")
        if cfg.ignore_login_next > 0:
            cfg.ignore_login_next -= 1
            self._count("fault login ignored")
            return
        if cfg.download_retry_next > 0:
            # 25: not ready to enter download mode. The third byte after the type is a delay in
            # seconds (py_visonic_message_handling.py:256-261).
            cfg.download_retry_next -= 1
            self._count("fault download retry")
            self._emit(bytes([0x25, 0x00, 0x00, cfg.download_retry_delay_s & 0xFF]) + bytes(7), "25 download retry")
            return
        if cfg.refuse_login_when_armed and self.arm != "disarmed":
            # Refused for the state of the panel, not for the code: `login_while_armed` has
            # named it already, and it does not count towards the refusals of a wrong code.
            self.commands[-1]["outcome"] = "denied"
            self._denied("armed")
            return
        self._denied_logins = 0
        self._denied_code = ""
        # S9, T-N21: a start of the master makes at most kStartLoginMax logins. Upstream makes
        # up to ten, one after each stall, often inside the session it already has (MO-24).
        # Counted here: every login the panel takes with its code, from the master's port
        # opening to its enrol. After the enrol the start is over: later logins (the config
        # engine's, the cloud's) are judged by the budget alone.
        if not self.enrolled:
            self._start_logins += 1
        if not self.enrolled and cfg.start_login_max > 0 and cfg.judge_login and self._start_logins > cfg.start_login_max:
            self._violation("start_login_max", f"login {self._start_logins} of one start, more than {cfg.start_login_max}")
            broken = broken or "start_login_max"
            if self.session is not None and not self.session.get("tainted"):
                self.session["tainted"] = broken  # what it sends in that session follows from this login
        if self.session is not None:
            # A second login inside an open session. It is answered like the first.
            self._ack(f, short=True)
            self._send_info(ready=True)
            return
        if cfg.session_gap_s > 0 and self.session_ended_ns is not None and (self.now() - self.session_ended_ns) < cfg.session_gap_s * NS:
            self._violation("session_gap", f"login {(self.now() - self.session_ended_ns) / NS:.1f} s after the last session")
            self._not_ready = True
            self._ack(f, short=True)
            self._send_info(ready=False)
            return
        self._not_ready = False
        self.session = {"kind": kind, "opened_ns": self.now(), "commands": 0, "owner": "master", "tainted": broken}
        self.sessions_opened += 1
        self._touch_session()
        self._ack(f, short=True)
        self._send_info(ready=True)
        self._log_event(0, EV_INSTALLER)
        if cfg.installer_event_on_login:
            self._a7([(0, EV_INSTALLER)], "A7 installer programming")

    def _send_info(self, ready: bool) -> None:
        # 3C: byte 4 after the type is the model, byte 5 the panel type
        # (py_visonic_message_handling.py:280-284). The byte after the two is 07 when the
        # panel will not serve the session.
        payload = bytes.fromhex("3c fd 0a 00 00") + bytes([PANEL_MODEL, PANEL_TYPE_PM30, 0x01, 0x00 if ready else 0x07, 0x00, 0x00])

        def sent() -> None:
            self._last_3c_end_ns = self.now()

        self._emit(payload, "3C panel info" if ready else "3C panel info, not ready (07)", on_sent=sent)

    def _session_command(self, what: str, t_start: int) -> bool:
        """Gate for a command that only works inside a session. True means carry on."""
        if self._not_ready:
            self.dropped.append(f"{what}: login was not accepted")
            self._count("ignored, not ready")
            self._not_copied("session_gap")        # it follows from the login that came too soon
            return False
        if self.session is None:
            return False
        if self.cfg.glue_ms > 0 and self._last_3c_end_ns is not None and (t_start - self._last_3c_end_ns) < self.cfg.glue_ms * MS:
            self._violation("glue", f"{what} came {(t_start - self._last_3c_end_ns) / MS:.1f} ms after the 3C")
            self.dropped.append(f"{what}: glued to the 3C")
            return False
        return True

    def _one_command_done(self) -> None:
        if self.session is None:
            return
        self.session["commands"] += 1
        if self.session["kind"] == "09" and self.cfg.one_command_per_bare_login:
            self._end_session(quiet=False, why="one command done")

    def _rx_09(self, f: MasterFrame, p: bytes, t: int) -> None:
        self._login(f, "09", self._judge_login("09", ""))

    def _rx_24(self, f: MasterFrame, p: bytes, t: int) -> None:
        code = p[3:5].hex()
        broken = self._judge_login("24", code)
        if self.cfg.check_download_code and code != self.cfg.download_code.lower():
            self._login_denied("wrong download code", code)
            return
        self._login(f, "24", broken)

    def _rx_0f(self, f: MasterFrame, p: bytes, t: int) -> None:
        self._not_ready = False
        self._end_session(quiet=True, why="exit from the master")
        self._ack(f, short=True)

    def _rx_0b(self, f: MasterFrame, p: bytes, t: int) -> None:
        self._ack(f, short=True)

    def _rx_0a(self, f: MasterFrame, p: bytes, t: int) -> None:
        self._ack(f, short=True)

    def _rx_3e(self, f: MasterFrame, p: bytes, t: int) -> None:
        addr, count = p[1] | (p[2] << 8), p[3] | (p[4] << 8)
        if not self._session_command("read", t):
            if self.session is None and not self._not_ready:
                # Outside a session a read is acknowledged in the PowerLink form and ignored.
                self._ack(f, short=False)
                self.dropped.append("read outside a session")
            return
        if self.cfg.dead_eeprom:
            self._count("read ignored (dead_eeprom)")
            return
        if self._busy("read"):
            return
        self._ack(f, short=True)
        block = bytes(self.memory[addr:addr + count])
        self._emit(bytes([0x3F, p[1], p[2], count & 0xFF]) + block, f"3F block addr {addr} len {count}")
        self._count("memory block read")
        self._one_command_done()

    def _rx_3d(self, f: MasterFrame, p: bytes, t: int) -> None:
        addr, data = p[1] | (p[2] << 8), bytes(p[4:4 + p[3]])
        self._command("write")
        if self.cfg.judge_login and self.arm != "disarmed":
            self._violation("write_while_armed", "a memory write while the panel is not disarmed")
        if not self._session_command("write", t):
            if self.session is None and not self._not_ready:
                self._ack(f, short=False)
                self.dropped.append("write outside a session")
            return
        if self._busy("write"):
            return
        self._store(addr, data)
        self._count("memory write")
        self._ack(f, short=True)
        self._one_command_done()

    def _rx_46(self, f: MasterFrame, p: bytes, t: int) -> None:
        """Set the clock: seconds, minutes, hours, day, month, year from byte 3
        (py_types_sending.py:57, py_visonic_message_base.py:129-132). Inside a session only."""
        self._command("settime")
        if not self._session_command("set time", t):
            if self.session is None and not self._not_ready:
                self._ack(f, short=False)
                self.dropped.append("set time outside a session")
            return
        try:
            wanted = _dt.datetime(2000 + p[8], p[7], p[6], p[5], p[4], p[3])
        except ValueError:
            self.dropped.append("set time with an impossible date")
            return
        self.cfg.clock_offset_s = 0
        self.cfg.clock_offset_s = round((wanted - self.panel_time()).total_seconds())
        self._count("clock set")
        self._ack(f, short=True)
        self._one_command_done()

    def _store(self, addr: int, data: bytes) -> None:
        self.memory[addr:addr + len(data)] = data
        # Keep the zone model in step with the image, so status replies agree with it.
        for z in self.zones.values():
            z.zone_type = self.memory[A_ZONE_TYPE + z.number - 1]
            z.name_ref = self.memory[A_ZONE_NAME + z.number - 1]

    def _busy(self, what: str, sub: int = 0x00) -> bool:
        """Answer "retry later": invalid-command code 0d and the sub type it refers to
        (py_visonic_message_handling.py:907-916)."""
        if self.cfg.busy_next > 0:
            self.cfg.busy_next -= 1
            self._count("busy answer")
            self._emit(bytes([0xB0, 0x03, 0x06, 0x02, 0x0D, sub, TERMINAL]), f"B0 03 06 busy ({what})")
            return True
        return False

    # ================================================================== status frames
    def _a5(self, kind: int, d: bytes, note: str, reply: bool = True) -> None:
        self._emit(bytes([0xA5, 0x00, kind]) + d + bytes([TERMINAL]), note, reply=reply)

    def _a5_status(self, event_zone: int = 0, event_type: int = 0, changed: bool = False, note: str = "A5 04 status", reply: bool = True) -> None:
        flags = self._flags() | (0x20 if event_type else 0) | (0x40 if changed else 0) | (0x80 if self.alarm else 0)
        status = self.status_byte() | (0x10 if self.instant and self.status_byte() in (ST_ARMED_HOME, ST_ARMED_AWAY) else 0)
        self._a5(4, bytes([status, flags, event_zone, event_type, 0, 0, 0, 0]), note, reply)

    def _a5_set(self, mask: int) -> None:
        lo = lambda b: b[:4]  # noqa: E731  the A5 forms carry zones 1 to 32 only
        if mask & 0x01:
            self._a5(1, lo(self._zone_bits(lambda z: z.tripped)) + lo(self._zone_bits(lambda z: z.tamper)), "A5 01 zones tripped, tamper")
        if mask & 0x02:
            self._a5(2, lo(self._zone_bits(lambda z: z.is_open)) + lo(self._zone_bits(lambda z: z.low_battery)), "A5 02 zones open, low battery")
        if mask & 0x04:
            self._a5(3, bytes(4) + lo(self._zone_bits(lambda z: z.tamper)), "A5 03 zones inactive, tamper")
        if mask & 0x08:
            self._a5_status()
        if mask & 0x10:
            self._a5(5, bytes(8), "A5 05")
        if mask & 0x20:
            self._a5(6, lo(self._zone_bits(lambda z: True)) + lo(self._zone_bits(lambda z: z.bypass)), "A5 06 zones enrolled, bypassed")

    def _a7(self, events: list[tuple[int, int]], note: str, reply: bool = False) -> None:
        # count, one byte of unknown meaning, then (device, event) pairs
        # (py_visonic_message_handling.py:688-702).
        for i in range(0, len(events), 4):
            group = events[i:i + 4]
            body = bytearray([len(group), 0x00])
            for device, event in group:
                body += bytes([device, event])
            body += bytes(10 - len(body))
            self._emit(bytes([0xA7]) + bytes(body) + bytes([TERMINAL]), note, reply=reply)

    def _b0(self, sub: int, body: bytes, note: str, msg_type: int = 0x03, reply: bool = True, counter: bool = True) -> None:
        """b0, type, sub type, length, body, counter, 43. The length counts body and counter
        (py_visonic_message_handling.py:869)."""
        tail = b""
        if counter:
            self.b0_counter = (self.b0_counter + 1) & 0xFF
            tail = bytes([self.b0_counter])
        self._emit(bytes([0xB0, msg_type, sub, len(body) + len(tail)]) + body + tail + bytes([TERMINAL]), note, reply=reply)

    @staticmethod
    def _chunk(datasize: int, index: int, data: bytes) -> bytes:
        """ff, data size in bits, index kind, length, data (py_visonic_message_handling.py:813-835)."""
        return bytes([0xFF, datasize, index, len(data)]) + data

    def _b0_panel_state(self, reply: bool = True, note: str = "B0 03 24 panel state") -> None:
        # A late reply carries the time at which it leaves, not the time it was asked for.
        t = self.panel_time() + _dt.timedelta(seconds=self._late() if reply else 0.0)
        control = (0x02 if self.trouble_battery else 0) | (0x40 if self.trouble_tamper else 0) | (0x20 if self.trouble_comms else 0)
        status = self.status_byte()
        instant = 1 if (self.instant and status in (ST_ARMED_HOME, ST_ARMED_AWAY)) else 0
        data = (
            bytes([0, 0, 0, 0, control, 0, 0, 0])
            + bytes([t.second, t.minute, t.hour, t.day, t.month, t.year - 2000])
            + bytes([0x00, 0x00])
            + bytes([0x01])                                   # one partition, which gives the 21 byte form
            + bytes([status, 0x80 | self._flags(), instant, 0x00])
        )
        self._b0(0x24, self._chunk(0x08, 0xFF, data), note, reply=reply)

    def _b0_reply_for_tag(self, tag: int) -> None:
        ZONE, MIXED, BITS, BYTE = 0x03, 0xFF, 0x01, 0x08
        bits = self._zone_bits
        if tag == 0x24:
            self._b0_panel_state()
        elif tag == 0x1D:
            self._b0(tag, self._chunk(BITS, ZONE, bits(lambda z: True)), "B0 03 1d zones enrolled")
        elif tag == 0x21:
            self._b0(tag, self._chunk(BYTE, ZONE, self._per_zone(lambda z: z.name_ref, 0x1F)), "B0 03 21 zone names")
        elif tag == 0x2D:
            self._b0(tag, self._chunk(BYTE, ZONE, self._per_zone(lambda z: z.zone_type, 0)), "B0 03 2d zone types")
        elif tag == 0x1F:
            self._b0(tag, self._chunk(BYTE, ZONE, self._per_zone(lambda z: z.device_type, 0)), "B0 03 1f device types")
        elif tag == 0x18:
            self._b0(tag, self._chunk(BITS, ZONE, bits(lambda z: z.is_open)), "B0 03 18 zones open")
        elif tag == 0x19:
            self._b0(tag, self._chunk(BITS, ZONE, bits(lambda z: z.bypass)), "B0 03 19 zones bypassed")
        elif tag == 0x13:
            self._b0(tag, self._chunk(BITS, ZONE, bits(lambda z: z.tripped)), "B0 03 13 zones triggered")
        elif tag in (0x0B, 0x0A):
            self._b0(tag, self._chunk(BITS, ZONE, bits(lambda z: z.tamper)), f"B0 03 {tag:02x} zone tamper bits")
        elif tag in (0x0E, 0x08, 0x09):
            self._b0(tag, self._chunk(BITS, ZONE, bytes(8)), f"B0 03 {tag:02x} zone bits, none set")
        elif tag == 0x3D:
            self._b0(tag, self._chunk(BYTE, ZONE, bytes([0xFF]) * 64), "B0 03 3d temperatures, none")
        elif tag == 0x20:
            self._b0(tag, self._chunk(BYTE, ZONE, bytes([1]) * 64), "B0 03 20 zone partitions")
        else:
            # The master does not decode these, so only the frame grammar is modelled.
            self._b0(tag, self._chunk(BYTE, MIXED, bytes(1)), f"B0 03 {tag:02x} placeholder chunk")
            self._count(f"placeholder B0 {tag:02x}")

    def _ask_me(self, tags: list[int], note: str) -> None:
        # A list of sub types that have fresh data (py_visonic_message_b0_chunk.py:844-850).
        self._b0(0x39, self._chunk(0x08, 0xFF, bytes(tags)), note, reply=False)

    def _announce(self, events: list[tuple[int, int]], note: str, status: bool = True) -> None:
        """Tell the master about a change: a status frame, the event frame, then an ask-me.

        Which of the first two leaves first decides whether pyvisonic shows `triggered`
        (report D2 section 3.5), so the order is a switch.
        """
        if self._quiet:
            return

        def st() -> None:
            if status:
                self._a5_status(changed=True, note=f"A5 04 status ({note})", reply=False)

        def ev() -> None:
            if events:
                self._a7(events, f"A7 {note}")

        if self.cfg.announce_order == "event_first":
            ev()
            st()
        else:
            st()
            ev()
        self._ask_me([0x24], f"B0 03 39 ask-me ({note})")

    def _log_event(self, device: int, event: int) -> None:
        stamp = int((self.panel_time() - _dt.datetime(1970, 1, 1)).total_seconds())
        self.event_log.append((stamp, device, event))
        del self.event_log[:-250]

    # ================================================================== requests from the master
    def _rx_a2(self, f: MasterFrame, p: bytes, t: int) -> None:
        if self.cfg.image_breaks_on == "b0_and_a2" and self.capture is not None and self.capture.stage == "sending":
            self._break_image("a2")
        self._ack(f, short=False)
        self._a5_set(p[3])

    def _rx_a0(self, f: MasterFrame, p: bytes, t: int) -> None:
        """Event log. The first frame carries only the count (py_visonic_message_handling.py:356-397)."""
        if self.cfg.arm_needs_user_code and p[4:6].hex() not in self.cfg.user_codes:
            self._denied("wrong user code")
            return
        self._ack(f, short=False)
        entries = list(reversed(self.event_log))[:20]
        total = len(entries) + 1
        self._emit(bytes([0xA0, total, 0x01]) + bytes(8) + bytes([TERMINAL]), "A0 event log, count")
        for n, (stamp, device, event) in enumerate(entries, start=2):
            self._emit(bytes([0xA0, total, n, 0x01]) + stamp.to_bytes(4, "little") + bytes([0x00, device, event, TERMINAL]),
                       f"A0 event log entry {n - 1}")

    def _rx_e1(self, f: MasterFrame, p: bytes, t: int) -> None:
        self._count("E1 ignored")

    def _rx_ab(self, f: MasterFrame, p: bytes, t: int) -> None:
        sub = p[1]
        if sub == 0x0A and p[3] == 0x00:
            rec = self._command("enrol")
            if self.cfg.ignore_enrol:
                self._count("enrol ignored")
                rec["outcome"] = "dropped"
                return
            if self.cfg.enrol_needs_code and p[4:6].hex() != self.cfg.download_code.lower():
                rec["outcome"] = "denied"
                self._denied("wrong code in enrol")
                return
            self._ack(f, short=False)
            self._enrol()
        elif sub in (0x0A, 0x03):
            self._ack(f, short=False)
        elif sub == 0x06:
            self._ack(f, short=False)
            self._a5_set(0x02 | 0x08 | 0x20)
        else:
            self._ack(f, short=False)
            self.unsatisfied.append(f"AB {sub:02x} acknowledged, no behaviour modelled")

    def _enrol(self) -> None:
        self.enrolled = True
        self._start_logins = 0  # the start is over: the download is done and the master has enrolled
        self.trouble_comms = False
        self._count("enrolled")
        self._last_master_ns = self.now()
        self._arm_alive_check()
        self._keepalive_gen += 1
        if not self.cfg.no_keepalive:
            self._later(self.cfg.first_keepalive_s, self._keepalive, self._keepalive_gen)

    def _keepalive(self, gen: int) -> None:
        if gen != self._keepalive_gen or not self.enrolled or self.cfg.silent or self.cfg.no_keepalive:
            return
        if not self._quiet:
            # The bytes are the example in a comment at py_visonic_message_handling.py:725.
            self._emit(bytes.fromhex("ab 03 00 1e 00 31 2e 31 35 00 00 43"), "AB 03 panel keep-alive", reply=False)
            self._count("keepalive sent")
        self._later(self.cfg.keepalive_period_s, self._keepalive, gen)

    def _arm_alive_check(self) -> None:
        _cancel(self._alive_timer)
        self._alive_timer = None
        if self.enrolled and self.cfg.alive_timeout_s > 0:
            due = self._last_master_ns + round(self.cfg.alive_timeout_s * NS)
            self._alive_timer = self.sched.call_at_ns(max(due, self.now()), self._alive_check)

    def _alive_check(self) -> None:
        self._alive_timer = None
        if not self.enrolled or self.cfg.alive_timeout_s <= 0:
            return
        if self.now() - self._last_master_ns >= self.cfg.alive_timeout_s * NS:
            self.enrolled = False
            self.powerlink_lost += 1
            self.trouble_comms = True
            self._keepalive_gen += 1
            self._violation("alive", f"no frame from the master for {self.cfg.alive_timeout_s:.0f} s")
            if self.cfg.enrol_request_after_loss:
                self.ask_to_enrol()
            return
        self._arm_alive_check()

    def _rx_ad(self, f: MasterFrame, p: bytes, t: int) -> None:
        if p[1] != 0x0B:
            self._ack(f, short=False)
            self.unsatisfied.append(f"AD {p[1]:02x} acknowledged, no behaviour modelled")
            return
        zone, count = p[2], p[3]
        rec = self._command("image")
        self._ack(f, short=False)
        z = self.zones.get(zone)
        if z is None or not z.is_camera:
            rec["outcome"] = "denied"
            self._emit(bytes.fromhex("ad 0d 0b 01 00 00 00 00 00 00 00 43"), "AD 0D image request refused")
            return
        self._emit(bytes.fromhex("ad 0d 0b 00 00 00 00 00 00 00 00 43"), "AD 0D image request accepted")
        self.start_capture(zone, max(1, min(count, 10)), requested=True)

    def _rx_a1(self, f: MasterFrame, p: bytes, t: int) -> None:
        mode, pin = p[3], p[4:6].hex()
        what = "mute" if mode == 0x0B else "disarm" if mode == 0x00 else "arm"
        rec = self._command(what)
        if self.session is not None or (self.cfg.drop_arm_in_installer and self.installer_busy()):
            self._count("arm dropped in installer")
            self.dropped.append(f"arm command mode {mode:02x}: panel in installer programming")
            rec["outcome"] = "dropped"
            # After a session of its own the master knows the panel is busy (S5). After somebody
            # else's it cannot know, and the frame that ended the session is already named.
            if self.cfg.judge_session and self.session_ended_owner == "master" and not self._killed_session_now:
                self._violation("command_in_installer", f"{what} sent into the installer period that the master's own session caused")
            return
        if not self._command_allowed(f, what):
            rec["outcome"] = "refused"
            return
        if self.cfg.arm_needs_user_code and pin not in self.cfg.user_codes:
            rec["outcome"] = "denied"
            self._denied("wrong user code")
            return
        user = self.cfg.user_codes.index(pin) if pin in self.cfg.user_codes else 0
        self._ack(f, short=False)
        if mode == 0x00:
            self.disarm(user)
        elif mode in (0x04, 0x05, 0x14, 0x15):
            self.arm_request("away" if mode & 0x01 else "home", instant=bool(mode & 0x10), user=user)
        elif mode == 0x0B:
            # The mute form of the same frame (py_types_sending.py:62, py_visonic.py:262-264).
            self.mute_siren()
        else:
            self.unsatisfied.append(f"A1 mode {mode:02x} not modelled")

    def _rx_b0(self, f: MasterFrame, p: bytes, t: int) -> None:
        msg_type, sub = p[1], p[2]
        if msg_type == 0x01 and self.cfg.image_breaks_on in ("b0", "b0_and_a2") and self.capture is not None and self.capture.stage == "sending":
            self._break_image("b0")
        if sub == 0x17 and msg_type == 0x01:
            n = p[8]
            tags = sorted(set(p[9:9 + n]))      # answered in ascending order, whatever order was asked
            self._ack(f, short=False)
            if tags and self._busy("data request", tags[0]):
                return
            for tag in tags:
                self._b0_reply_for_tag(tag)
        elif sub in (0x35, 0x42) and msg_type in (0x00, 0x01):
            self._settings(f, p, t)
        elif sub == 0x25 and msg_type in (0x00, 0x04):
            self._device(f, p, t)
        elif sub == 0x19 and msg_type in (0x00, 0x04):
            self._bypass(f, p)
        elif sub == 0x41 and msg_type == 0x00:
            self._set_baud(f, p)
        elif sub == 0x47 and msg_type == 0x00:
            # Siren mode: the user code, then the event code of a fire, an emergency or a panic
            # (py_types_sending.py:94, py_visonic.py:83-85 and 271-278).
            kind = {EV_FIRE: "fire", EV_EMERGENCY: "emergency", EV_PANIC_PANEL: "panic"}.get(p[11])
            rec = self._command(kind or "panic")
            if not self._command_allowed(f, kind or "siren mode"):
                rec["outcome"] = "refused"
                return
            if self.cfg.arm_needs_user_code and p[4:6].hex() not in self.cfg.user_codes:
                rec["outcome"] = "denied"
                self._denied("wrong user code")
                return
            self._ack(f, short=False)
            if kind:
                self.trigger_alarm(kind)
            else:
                self.unsatisfied.append(f"B0 00 47 siren type {p[11]:02x} not modelled")
        elif sub == 0x3E and msg_type == 0x00:
            # Siren trigger: the user code and fixed bytes (py_types_sending.py:95, py_visonic.py:267-270).
            rec = self._command("siren")
            if not self._command_allowed(f, "siren"):
                rec["outcome"] = "refused"
                return
            if self.cfg.arm_needs_user_code and p[4:6].hex() not in self.cfg.user_codes:
                rec["outcome"] = "denied"
                self._denied("wrong user code")
                return
            self._ack(f, short=False)
            self.trigger_alarm("siren")
        else:
            self._ack(f, short=False)
            self.unsatisfied.append(f"B0 {msg_type:02x} {sub:02x} acknowledged, no behaviour modelled")

    # -- settings by index, with or without a session
    def _settings(self, f: MasterFrame, p: bytes, t: int) -> None:
        msg_type, sub = p[1], p[2]
        in_session = self.session is not None
        if in_session and not self._session_command(f"b0 {sub:02x}", t):
            return
        if self._not_ready:
            self.dropped.append(f"b0 {sub:02x}: login was not accepted")
            self._not_copied("session_gap")
            return
        if not in_session and self.installer_busy():
            self._count("busy answer (installer)")
            self._emit(bytes([0xB0, 0x03, 0x06, 0x02, 0x0D, sub, TERMINAL]), f"B0 03 06 busy, installer programming ({sub:02x})")
            return
        if self._busy(f"b0 {sub:02x}", sub):
            return
        body = p[4:-1]                      # after the length byte, before the 43
        if msg_type == 0x01:
            self._ack(f, short=in_session)
            if sub == 0x35:
                # One record lists two bytes per setting. Each one asked for is answered.
                for at in range(5, 5 + max(2, body[4] - body[4] % 2), 2):
                    self._index_read(body[at] | (body[at + 1] << 8))
            elif body[0] == 0x06:
                # The record that starts 06 lists whole tables, two bytes each.
                for at in range(5, 5 + max(2, body[4] - body[4] % 2), 2):
                    self._table_read(body[at] | (body[at + 1] << 8), 0, 0xFFFF)
            else:
                self._table_read(body[5] | (body[6] << 8), body[7] | (body[8] << 8), body[9] | (body[10] << 8))
        else:
            rec = self._command("write")
            if self.cfg.judge_login and self.arm != "disarmed":
                # S3: the write should never have been sent. The panel refuses it as it did before.
                self._violation("write_while_armed", f"a settings write (b0 {sub:02x}) while the panel is {self.arm}")
            if self.cfg.bypass_needs_download_code and body[:2].hex() != self.cfg.download_code.lower():
                rec["outcome"] = "denied"
                self._denied("wrong download code in a settings write")
                return
            if self.arm != "disarmed":
                rec["outcome"] = "denied"
                self._denied("settings write while armed")
                return
            w = body[2:]
            if sub == 0x35:
                idx, value = w[5] | (w[6] << 8), bytes(w[7:5 + w[4]])
                if idx in self.index_scalars and idx not in SENSITIVE_INDEXES:
                    self._store(self.index_scalars[idx], value[:1])
                    self._count("index write")
            else:
                table, element, value = w[5] | (w[6] << 8), w[7] | (w[8] << 8), bytes(w[9:5 + w[4]])
                if table in self.index_tables and element < len(self.index_tables[table]):
                    self._store(self.index_tables[table][element], value[:1])
                    self._count("table write")
            self._ack(f, short=in_session)
        if in_session:
            self._one_command_done()

    def _index_reply(self, idx: int, values: bytes, note: str) -> None:
        payload = bytes([idx & 0xFF, idx >> 8, 0x04]) + values
        self._b0(0x35, self._chunk(0x08, 0xFF, payload), note)

    def _index_read(self, idx: int) -> None:
        if idx == INDEX_IDENTITY:
            self._index_reply(idx, bytes([PANEL_MODEL, PANEL_TYPE_PM30]), "B0 03 35 index 24 identity")
        elif idx == INDEX_DOWNLOAD_CODE and self.cfg.answer_code_index:
            self._index_reply(idx, bytes.fromhex(self.cfg.download_code), "B0 03 35 index 0f (download code)")
        elif idx in self.index_scalars:
            self._index_reply(idx, bytes([self.memory[self.index_scalars[idx]]]), f"B0 03 35 index {idx:02x}")
        elif idx in self.index_tables:
            self._index_reply(idx, bytes(self.memory[a] for a in self.index_tables[idx]), f"B0 03 35 index {idx:02x} (whole table)")
        elif self.cfg.synthetic_settings and idx not in SENSITIVE_INDEXES:
            self._count("synthetic setting")
            self._index_reply(idx, bytes(1), f"B0 03 35 index {idx:04x} (synthetic)")
        else:
            self.unsatisfied.append(f"B0 35 read of index {idx:04x}: no reply modelled")

    def _table_read(self, table: int, first: int, last: int) -> None:
        """Layout: py_visonic_message_b0_chunk.py:214-253."""
        if table == INDEX_DOWNLOAD_CODE:
            if not self.cfg.answer_code_index:
                self.unsatisfied.append("B0 42 read of the download code: not answered")
                return
            data = (table.to_bytes(2, "little") + (1).to_bytes(2, "little") + (16).to_bytes(2, "little") + bytes(2)
                    + bytes([0x01, 0x01]) + (0).to_bytes(2, "little") + (1).to_bytes(2, "little")
                    + bytes.fromhex(self.cfg.download_code))
            self._b0(0x42, self._chunk(0x08, 0xFF, data), "B0 03 42 setting 000f (download code)")
            return
        if table not in self.index_tables and self.cfg.synthetic_settings and table not in SENSITIVE_INDEXES:
            # A table of the map that the image does not model: sixteen elements of zero.
            self._count("synthetic table")
            values = bytes(16)
            last = min(last, len(values) - 1)
            data = (table.to_bytes(2, "little") + len(values).to_bytes(2, "little") + (8).to_bytes(2, "little") + bytes([0x00, 0x00, 0x04, 0x1E])
                    + first.to_bytes(2, "little") + (last - first + 1).to_bytes(2, "little") + values[first:last + 1])
            self._b0(0x42, self._chunk(0x08, 0xFF, data), f"B0 03 42 table {table:02x} (synthetic)")
            return
        if table not in self.index_tables:
            self.unsatisfied.append(f"B0 42 read of table {table:04x}: no reply modelled")
            return
        addrs = self.index_tables[table]
        last = min(last, len(addrs) - 1)
        if first > last:
            return
        values = bytes(self.memory[a] for a in addrs[first:last + 1])
        data = (table.to_bytes(2, "little") + len(addrs).to_bytes(2, "little") + (8).to_bytes(2, "little") + bytes([0x00, 0x00, 0x04, 0x1E])
                + first.to_bytes(2, "little") + len(values).to_bytes(2, "little") + values)
        self._b0(0x42, self._chunk(0x08, 0xFF, data), f"B0 03 42 table {table:02x} {first}..{last}")

    # -- enrol and delete a device: inside a session only
    def _device(self, f: MasterFrame, p: bytes, t: int) -> None:
        what = "enrol" if p[1] == 0x00 else "delete"
        self._command("device")
        if self.cfg.judge_login and self.arm != "disarmed":
            self._violation("write_while_armed", f"a device {what} while the panel is {self.arm}")
        if not self._session_command(what, t):
            if self.session is None and not self._not_ready:
                self._ack(f, short=False)
                self.dropped.append(f"{what} outside a session")
            return
        body = p[4:-1]
        if body[:2].hex() != self.cfg.download_code.lower():
            self._denied(f"wrong download code in {what}")
            return
        if what == "delete":
            number = (body[7] | (body[8] << 8)) + 1
            if body[5] == DEVTYPE_ZONE and 1 <= number <= 64:
                self.memory[A_ZONE_RECORDS + RECORD_SIZE * (number - 1):A_ZONE_RECORDS + RECORD_SIZE * number] = bytes(RECORD_SIZE)
                self.zones.pop(number, None)
                self._count("zone deleted")
        else:
            prefix, ident = bytes(body[7:10]).decode("ascii", "replace"), bytes(body[10:14]).decode("ascii", "replace")
            number = (body[14] | (body[15] << 8)) + 1
            rf_class = RF_CLASS_BY_PREFIX.get(prefix)
            if rf_class is not None and ident.isdigit() and 1 <= number <= 64:
                zone = Zone(number, name_ref=4, zone_type=ZT_PERIMETER, device_type=rf_class)
                self.zones[number] = zone
                record = bytearray(zone_record(zone))
                low13 = int(ident) & 0x1FFF
                record[0], record[1], record[9] = low13 & 0xFF, low13 >> 8, 0x02     # waiting for the device to join
                self.memory[A_ZONE_RECORDS + RECORD_SIZE * (number - 1):A_ZONE_RECORDS + RECORD_SIZE * number] = record
                self.memory[A_ZONE_TYPE + number - 1] = zone.zone_type      # an enrol resets both
                self.memory[A_ZONE_NAME + number - 1] = zone.name_ref
                self._count("zone enrolled")
        self._ack(f, short=False)
        self._one_command_done()

    def _bypass(self, f: MasterFrame, p: bytes) -> None:
        body = p[4:-1]
        rec = self._command("bypass")
        if not self._command_allowed(f, "bypass"):
            rec["outcome"] = "refused"
            return
        if self.cfg.bypass_needs_download_code and body[:2].hex() != self.cfg.download_code.lower():
            rec["outcome"] = "denied"
            self._denied("wrong download code in bypass")
            return
        if self.arm != "disarmed":
            rec["outcome"] = "denied"
            self._denied("bypass while armed")
            return
        mask = int.from_bytes(body[7:15], "little")
        self._ack(f, short=False)
        for z in self.zones.values():
            if mask & (1 << (z.number - 1)):
                z.bypass = p[1] == 0x00
        self._count("bypass changed")

    def _set_baud(self, f: MasterFrame, p: bytes) -> None:
        pin, value = p[4:6].hex(), (p[13] << 8) | p[14]
        rec = self._command("setbaud")
        if self.cfg.setbaud_needs_user_code and pin not in self.cfg.user_codes:
            rec["outcome"] = "denied"
            self._denied("wrong user code in set baud")
            return
        if value not in wire.BAUDS:
            # Refusal form the master looks for: invalid command 4 (py_visonic_message_handling.py:919-920).
            self._ack(f, short=False)
            self._emit(bytes([0xB0, 0x03, 0x06, 0x02, 0x04, 0x41, TERMINAL]), "B0 03 06 set baud refused")
            return

        def switch() -> None:
            self.sched.call_at_ns(self.now() + round(self.cfg.baud_switch_delay_ms * MS), self._apply_baud, value)

        mode = self.cfg.ack_checksum
        plus = mode == "plus_one" or (mode == "mirror" and f.cs == wire.CS_PLUS_ONE)
        self._emit(b"\x02\x43", f"ack 02 43 (set baud {value})", raw=wire.frame(b"\x02\x43", plus), on_sent=switch)

    def _apply_baud(self, value: int) -> None:
        self.baud = value
        self._count(f"baud set to {value}")

    # ================================================================== the alarm cycle
    def arm_request(self, mode: str, instant: bool = False, user: int = 0) -> bool:
        """Arm from the master or from the keypad. Starts the exit delay."""
        if self.arm != "disarmed":
            self.dropped.append("arm while not disarmed")
            return False
        if not self.ready():
            self.dropped.append("arm refused: a zone is open")
            return False
        self._arm_gen += 1
        self.armed_mode, self.instant = mode, instant
        self.arm = f"exit_{mode}"
        self.alarm_memory = False
        for z in self.zones.values():
            z.tripped = False
        self._announce([], f"exit delay, arming {mode}")
        self._later(float(self.cfg.exit_delay_s), self._exit_done, self._arm_gen, user)
        return True

    def _exit_done(self, gen: int, user: int) -> None:
        if gen != self._arm_gen:
            return
        self.arm = f"armed_{self.armed_mode}"
        event = EV_ARMED_AWAY if self.armed_mode == "away" else EV_ARMED_HOME
        self._log_event(USER_DEVICE_BASE + user, event)
        self._announce([(USER_DEVICE_BASE + user, event)], f"armed {self.armed_mode}")
        if self.cfg.exit_end_alarm_delay_event:
            # pyvisonic's own note says a delay alarm event also arrives, harmlessly, when the
            # exit delay ends (py_partition_state.py:376-378).
            zone = next((z.number for z in self.zones.values() if z.zone_type in (ZT_DELAY_1, ZT_DELAY_2)), 0)
            self._a7([(zone, EV_ALARM_DELAY)], "A7 delay alarm event at the end of the exit delay, no breach")

    def disarm(self, user: int = 0) -> None:
        self._arm_gen += 1
        self._bell_gen += 1
        events = [(USER_DEVICE_BASE + user, EV_DISARM)]
        if self.alarm is not None:
            events.append((0, EV_ALARM_CANCEL))
        self.arm, self.armed_mode, self.instant, self.alarm = "disarmed", "", False, None
        self._log_event(USER_DEVICE_BASE + user, EV_DISARM)
        self._announce(events, "disarmed")

    def _violated(self, zone: Zone) -> None:
        """A zone was opened or saw movement. Decide what, if anything, the panel does."""
        if zone.bypass:
            return
        zt = zone.zone_type
        if zt == ZT_FIRE:
            self.trigger_alarm("fire", zone.number)
            return
        if zt == ZT_EMERGENCY:
            self.trigger_alarm("emergency", zone.number)
            return
        if self.arm in ("disarmed", "exit_home", "exit_away") or self.alarm == "intruder":
            return
        interior = zt in (ZT_INTERIOR, ZT_INTERIOR_FOLLOW)
        if interior and self.armed_mode == "home":
            return
        if self.arm == "entry":
            if zt in (ZT_INTERIOR_FOLLOW, ZT_PERIMETER_FOLLOW, ZT_DELAY_1, ZT_DELAY_2):
                return
            self.arm = f"armed_{self.armed_mode}"
            self._arm_gen += 1
            self.trigger_alarm("intruder", zone.number, EV_ALARM_INTERIOR if interior else EV_ALARM_PERIMETER)
            return
        if zt in (ZT_DELAY_1, ZT_DELAY_2) and not self.instant:
            self._arm_gen += 1
            self.arm, self._entry_zone = "entry", zone.number
            self._announce([], f"entry delay, zone {zone.number}")
            self._later(float(self.cfg.entry_delay_s), self._entry_expired, self._arm_gen)
            return
        if zt in (ZT_DELAY_1, ZT_DELAY_2, ZT_PERIMETER, ZT_PERIMETER_FOLLOW):
            self.trigger_alarm("intruder", zone.number, EV_ALARM_PERIMETER)
        elif interior:
            self.trigger_alarm("intruder", zone.number, EV_ALARM_INTERIOR)

    def _entry_expired(self, gen: int) -> None:
        if gen != self._arm_gen or self.arm != "entry":
            return
        self.arm = f"armed_{self.armed_mode}"
        self.trigger_alarm("intruder", self._entry_zone, EV_ALARM_DELAY)

    def trigger_alarm(self, kind: str, zone: int = 0, event: int | None = None) -> None:
        """Start an alarm: intruder, fire, panic or emergency, or the siren alone (a master's trigger)."""
        if event is None:
            event = {"fire": EV_FIRE, "panic": EV_PANIC_PANEL, "emergency": EV_EMERGENCY, "intruder": EV_ALARM_PERIMETER,
                     "siren": EV_ALARM_AUDIBLE}[kind]
        self.alarm = kind
        self._bell_gen += 1
        gen = self._bell_gen
        z = self.zones.get(zone)
        if z is not None:
            z.tripped = True
        self._log_event(zone, event)
        report = self.cfg.alarm_report
        if report == "b0_3b" and kind in ("fire", "panic", "emergency"):
            code = {"panic": 0x06, "fire": 0x0F, "emergency": 0x10}[kind]
            self._a5_status(changed=True, note=f"A5 04 status ({kind} alarm)", reply=False)
            self._b0(0x3B, self._chunk(0x28, 0xFF, bytes([EV_PANIC_PANEL, max(zone - 1, 0), 0x00, 0x01, code, 0x00])),
                     f"B0 03 3b {kind} alarm", reply=False)
        elif report == "b0_13":
            self._a5_status(changed=True, note=f"A5 04 status ({kind} alarm)", reply=False)
            self._b0(0x13, self._chunk(0x01, 0x03, self._zone_bits(lambda zz: zz.tripped)), f"B0 03 13 zones triggered ({kind})", reply=False)
        else:
            self._announce([(zone, event)], f"{kind} alarm, zone {zone}")
        self._later(self.cfg.bell_seconds(), self._bell_done, gen)
        wanted = self.cfg.alarm_capture_zones
        if z is not None and z.is_camera and self.cfg.capture_on_alarm and (not wanted or zone in wanted):
            self.start_capture(zone, self.cfg.capture_on_alarm_images, requested=False)

    def _bell_done(self, gen: int) -> None:
        if gen != self._bell_gen or self.alarm is None:
            return
        self.alarm = None
        self.alarm_memory = True
        self._announce([], "bell time over, siren off")

    def mute_siren(self) -> bool:
        """Mute: the sounder stops, as it does when the bell time runs out. The alarm stays in
        the alert memory and the arm state does not change. With no siren sounding nothing happens."""
        if self.alarm is None:
            self._count("mute with no siren sounding")
            self.dropped.append("mute: no siren is sounding")
            return False
        self._bell_gen += 1
        self.alarm = None
        self.alarm_memory = True
        self._count("siren muted")
        self._announce([], "siren muted")
        return True

    # ================================================================== scripted panel-side events
    def zone_event(self, number: int, is_open: bool) -> None:
        """A contact opens or closes."""
        z = self.zones[number]
        z.is_open = is_open
        # Event 3 is open and 4 is closed (py_sensor_types.py:47-52).
        self._a5_status(event_zone=number, event_type=3 if is_open else 4, note=f"A5 04 zone {number} {'open' if is_open else 'closed'}", reply=False)
        if self.cfg.push_zone_bitmap:
            self._b0(0x18, self._chunk(0x01, 0x03, self._zone_bits(lambda zz: zz.is_open)), f"B0 03 18 zones open (pushed, zone {number})", reply=False)
        if is_open:
            self._violated(z)

    def zone_motion(self, number: int) -> None:
        """A motion detector, camera detector or shock sensor fires. Event 5 (py_sensor_types.py:53)."""
        z = self.zones[number]
        self._a5_status(event_zone=number, event_type=5, note=f"A5 04 zone {number} violated", reply=False)
        self._violated(z)

    def zone_tamper(self, number: int, on: bool) -> None:
        z = self.zones[number]
        z.tamper = on
        self._a5_status(event_zone=number, event_type=1 if on else 2, note=f"A5 04 zone {number} tamper {'open' if on else 'restored'}", reply=False)
        self._a7([(number, EV_TAMPER_SENSOR if on else EV_TAMPER_SENSOR_RESTORE)], f"A7 zone {number} tamper {'alarm' if on else 'restore'}")

    def set_trouble(self, battery: bool | None = None, tamper: bool | None = None, comms: bool | None = None) -> None:
        if battery is not None:
            self.trouble_battery = battery
        if tamper is not None:
            self.trouble_tamper = tamper
        if comms is not None:
            self.trouble_comms = comms
        self._announce([], "trouble flags changed")

    def add_zone(self, number: int, zone_type: int = ZT_PERIMETER, device_type: int = DEV_CONTACT, name_ref: int = 4) -> None:
        """Somebody enrols a device at the panel's own keypad. The panel says nothing about it:
        a master learns of the zone when it next asks which zones are enrolled."""
        zone = Zone(number, name_ref=name_ref, zone_type=zone_type, device_type=device_type)
        self.zones[number] = zone
        self.memory[A_ZONE_RECORDS + RECORD_SIZE * (number - 1):A_ZONE_RECORDS + RECORD_SIZE * number] = zone_record(zone)
        self.memory[A_ZONE_TYPE + number - 1] = zone.zone_type
        self.memory[A_ZONE_NAME + number - 1] = zone.name_ref
        self._count("zone added at the panel")

    def remove_zone(self, number: int) -> None:
        """Somebody deletes a device at the panel's own keypad. Again the panel says nothing."""
        self.zones.pop(number, None)
        self.memory[A_ZONE_RECORDS + RECORD_SIZE * (number - 1):A_ZONE_RECORDS + RECORD_SIZE * number] = bytes(RECORD_SIZE)
        self.memory[A_ZONE_TYPE + number - 1] = 0
        self.memory[A_ZONE_NAME + number - 1] = 0x1F
        self._count("zone removed at the panel")

    def ask_to_enrol(self) -> None:
        """The panel asks its master to enrol (AB 0A with 01), as it does after it has ended PowerLink."""
        self._emit(bytes.fromhex("ab 0a 00 01 00 00 00 00 00 00 00 43"), "AB 0A panel asks to be enrolled", reply=False)
        self._count("enrol request sent")

    def keypad_arm(self, mode: str, instant: bool = False, user: int = 0) -> bool:
        return self.arm_request(mode, instant, user)

    def keypad_disarm(self, user: int = 0) -> None:
        self.disarm(user)

    def open_session(self, kind: str = "09") -> None:
        """Put the panel in download mode as another master, or an earlier run, would have left it."""
        self.session = {"kind": kind, "opened_ns": self.now(), "commands": 0, "owner": "other", "tainted": ""}
        self.sessions_opened += 1
        self._touch_session()

    def flood(self, per_second: float, seconds: float) -> None:
        """Send status frames at a fixed rate, whatever the master does."""
        self._flood_gen += 1
        self._flood_tick(self._flood_gen, self.now() + round(seconds * NS), 1.0 / per_second)

    def _flood_tick(self, gen: int, until_ns: int, step: float) -> None:
        if gen != self._flood_gen or self.now() >= until_ns or self.cfg.silent:
            return
        self._a5_status(note="A5 04 status (flood)", reply=False)
        self._later(step, self._flood_tick, gen, until_ns, step)

    # ================================================================== images
    def start_capture(self, zone: int, count: int, requested: bool) -> None:
        """Queue a capture: `count` pictures, then the audio clip as image 0."""
        cfg = self.cfg
        self._next_uid = (self._next_uid + 1) & 0xFF
        files = []
        for i in range(1, count + 1):
            size = cfg.image_oversize_bytes if i == cfg.image_oversize else cfg.image_jpeg_bytes
            files.append((i, images.jpeg(size, zone, self._next_uid, i)))
        files.append((0, images.wav(cfg.image_oversize_bytes if cfg.image_oversize == 0 else cfg.image_audio_bytes, zone, self._next_uid)))
        cap = _Capture(zone, self._next_uid, files, requested)
        self._count("capture requested" if requested else "capture started by the panel")
        if self.capture is not None:
            self._capture_queue.append(cap)     # a second request waits its turn
            return
        self.capture = cap
        cap.timer = self._later(cfg.image_first_s, self._send_image)

    def _send_image(self) -> None:
        cap = self.capture
        if cap is None or self.cfg.silent:
            return
        image_id, data = cap.files[cap.index]
        last = cap.index == len(cap.files) - 1
        cap.sends += 1
        cap.stage = "sending"
        cap.token = object()
        lo, hi = wire.crc16(data)
        # A send the master asked for is a send like any other: the second time an image goes
        # out is its second send, whoever caused it.
        cap.transmissions += 1
        cap.damaged = (image_id, cap.transmissions) in self.cfg.image_bad_crc
        cap.sent_done_ns = 0
        if cap.damaged:
            # Damage this send only. The header still carries the CRC of the good file.
            mid = len(data) // 2
            data = data[:mid] + bytes([data[mid] ^ 0x5A]) + data[mid + 1:]
            self._count("fault image damaged")
        # The count is ff in the first header of a capture and real from the second on.
        total = 0xFF if (self.cfg.image_first_total_ff and not cap.first_header_sent) else len(cap.files)
        cap.first_header_sent = True
        seq = 0x00
        # Header fields as the master reads them (py_visonic_message_handling.py:1027-1033).
        header = bytes([
            0x00, wire.bcd(cap.zone), cap.uid, image_id, 0x00, 0x00, 0x00, 0x01 if last else 0x00,
            len(data) & 0xFF, len(data) >> 8, total, lo, hi, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        ])
        note = f"F4 03 header zone {cap.zone} capture {cap.uid:02x} image {image_id} send {cap.transmissions}"
        self._emit(bytes([0xF4]), note, reply=False, token=cap.token, needs_ack=False,
                   raw=wire.f4_frame(bytes([0xF4, 0x03, 0x00, seq, len(header)]) + header))
        chunk = self.cfg.image_chunk
        parts = [data[i:i + chunk] for i in range(0, len(data), chunk)]
        for n, part in enumerate(parts):
            seq = (seq + 0x10) & 0xFF
            done = self._image_sent if n == len(parts) - 1 else None
            self._emit(bytes([0xF4]), f"F4 05 data {n + 1} of {len(parts)}", reply=False, token=cap.token, needs_ack=False,
                       on_sent=done, raw=wire.f4_frame(bytes([0xF4, 0x05, 0x00, seq, len(part)]) + part))
        self._count("image sent")

    def _image_sent(self) -> None:
        cap = self.capture
        if cap is None:
            return
        cap.stage = "want_ack"
        cap.sent_done_ns = self.now()
        _cancel(cap.timer)
        cap.timer = self._later(self.cfg.image_resend_after_s, self._image_timer)

    def _image_timer(self) -> None:
        """The resend interval ran out with the image still not finished with."""
        cap = self.capture
        if cap is None:
            return
        # This timer has fired: no resend is pending until one is set again. A late first
        # acknowledgement can cut the resend it started short (no _image_sent), and the second
        # acknowledgement must then find no timer and set one, or the capture stands still.
        cap.timer = None
        if cap.sends < self.cfg.image_resend_count:
            self._count("image resent")
            self._send_image()
            return
        if not cap.acked:
            self._count("image given up")
            self._violation("image_unacked", f"image {cap.files[cap.index][0]} of zone {cap.zone} was never acknowledged")
        self._next_image()

    def _break_image(self, by: str) -> None:
        cap = self.capture
        if cap is None:
            return
        dropped = self._drop_queued(cap.token)
        self._violation(f"{by}_during_image", f"a request broke off an image, {dropped} frames not sent")
        cap.stage = "want_ack"
        _cancel(cap.timer)
        cap.timer = self._later(self.cfg.image_resend_after_s, self._image_timer)

    def _abort_capture(self) -> None:
        cap = self.capture
        if cap is None:
            return
        self._count("capture aborted")
        cap.index = len(cap.files) - 1
        cap.acked = False
        self._next_image()

    def _next_image(self) -> None:
        cap = self.capture
        if cap is None:
            return
        _cancel(cap.timer)
        cap.timer = None
        cap.all_acked = cap.all_acked and cap.acked
        cap.index += 1
        cap.sends = 0
        cap.transmissions = 0
        cap.asked_again = 0
        cap.acked = False
        cap.stage = "idle"
        if cap.index >= len(cap.files):
            self.captures_done.append({"zone": cap.zone, "uid": cap.uid, "requested": cap.requested, "acknowledged": cap.all_acked})
            self._count("capture finished")
            self.capture = None
            if self._capture_queue:
                self.capture = self._capture_queue.popleft()
                self.capture.timer = self._later(self.cfg.image_next_after_ack_s, self._send_image)
            return
        cap.timer = self._later(self.cfg.image_next_after_ack_s, self._send_image)

    def _rx_f4(self, f: MasterFrame, p: bytes, t_start: int) -> None:
        """The two image acknowledgements. Both are 13 bytes and neither is answered with data."""
        cfg = self.cfg
        cap = self.capture
        sub = p[1]
        if cap is None or cap.stage == "idle":
            self._count("image acknowledgement with no image waiting")
            self.dropped.append(f"f4 {sub:02x}: no image is waiting for it")
            return
        image_id = cap.files[cap.index][0]
        if sub == 0x07:
            zone, uid, img, status = p[5], p[6], p[7], p[8]
            if (zone, uid, img) != (wire.bcd(cap.zone), cap.uid, image_id):
                self._violation("image_ack_wrong", "f4 07 names another image")
                self.dropped.append("f4 07 for another image")
                return
            if cap.stage == "sending":
                # The image is on its way out again. Is an acknowledgement of the earlier send taken?
                if cap.sends < 2:
                    # The first send has not all left yet: there is nothing whole to acknowledge.
                    self._violation("image_ack_early", "f4 07 before the last frame of the image had left the panel")
                if cap.sends < 2 or status != 0x00 or cfg.image_late_ack != "accept":
                    self._count("late image acknowledgement ignored")
                    self.dropped.append("f4 07 while the image is being sent")
                    return
                self._drop_queued(cap.token)
                self._count("late image acknowledgement accepted")
            elif cap.sent_done_ns and cap.stage == "want_ack":
                waited = max(0, t_start - cap.sent_done_ns)
                first = self.image_ack_latency["count"] == 0
                self.image_ack_latency["count"] += 1
                self.image_ack_latency["max_ns"] = max(self.image_ack_latency["max_ns"], waited)
                self.image_ack_latency["min_ns"] = waited if first else min(self.image_ack_latency["min_ns"], waited)
                if cfg.image_ack_late_ms > 0 and cap.sends == 1 and waited > cfg.image_ack_late_ms * MS:
                    self._violation("image_ack_late", f"f4 07 came {waited / MS:.0f} ms after the last byte of the image (limit {cfg.image_ack_late_ms:.0f})")
            if status == 0x00 and cap.damaged and cap.stage != "sending" and cap.asked_again < cfg.image_damaged_asks:
                # The panel knows this send was damaged. A master that says it was good never checked.
                # One that has asked for the file again as often as it may is giving the file up, which it is allowed to.
                self._violation("acked_damaged_image", f"f4 07 says image {image_id} of zone {cap.zone} arrived whole, and this send was damaged")
            if status != 0x00:
                cap.asked_again += 1
                self._count("image resend asked for")
                if cfg.image_on_status_1 == "resend_now":
                    _cancel(cap.timer)
                    cap.stage = "idle"
                    cap.sends = max(cap.sends - 1, 0)     # a resend that was asked for is not one of the panel's own
                    cap.timer = self._later(1.0, self._send_image)
                elif cfg.image_on_status_1 == "ignore":
                    self.dropped.append("f4 07 with status 1")
                return

            def answered() -> None:
                cap.ack_done_ns = self.now()

            cap.stage = "want_next"
            cap.ack_done_ns = 0
            self._emit(b"\x02\x43", "ack 02 43 (image acknowledgement)", on_sent=answered)
            # What happens if the second acknowledgement never comes.
            if cfg.image_07_without_10 == "wait":
                _cancel(cap.timer)
                cap.timer = None
            elif cfg.image_07_without_10 == "abort":
                _cancel(cap.timer)
                cap.timer = self._later(cfg.image_resend_after_s, self._abort_capture)
        elif sub == 0x10:
            zone, uid, img = p[6], p[7], p[8]
            if (zone, uid, img) != (wire.bcd(cap.zone), cap.uid, image_id):
                self._violation("image_ack_wrong", "f4 10 names another image")
                self.dropped.append("f4 10 for another image")
                return
            early = cap.stage != "want_next" or cap.ack_done_ns == 0 or t_start < cap.ack_done_ns
            if early and cfg.image_ack_order:
                # The panel has not yet answered the first acknowledgement, so this one is lost.
                self._violation("image_ack_order", "f4 10 arrived before the panel had answered the f4 07")
                self.dropped.append("f4 10 too early")
                if cap.stage == "want_next":
                    cap.stage = "want_ack"
                    if cap.timer is None:
                        cap.timer = self._later(cfg.image_resend_after_s, self._image_timer)
                return
            waited = max(0, t_start - cap.ack_done_ns)
            self.image_next_latency["count"] += 1
            self.image_next_latency["max_ns"] = max(self.image_next_latency["max_ns"], waited)
            if cfg.image_next_late_ms > 0 and waited > cfg.image_next_late_ms * MS:
                self._violation("image_ack_late", f"f4 10 came {waited / MS:.0f} ms after the panel answered the f4 07 (limit {cfg.image_next_late_ms:.0f})")
            # A fixed frame the panel sends once it moves on (py_types_receiving.py:82).
            self._emit(bytes([0xF4]), "F4 01", needs_ack=False, raw=wire.f4_frame(bytes([0xF4, 0x01, 0x00, 0x00, 0x00])))
            self._count("image acknowledged")
            cap.acked = True
            if cfg.image_resend_always:
                # The regime seen live: acknowledged or not, every image is sent the full number of times.
                cap.stage = "want_ack"
                if cap.timer is None:
                    cap.timer = self._later(cfg.image_resend_after_s, self._image_timer)
                return
            self._next_image()
        else:
            self.unsatisfied.append(f"F4 {sub:02x} from the master")


def _cancel(handle: Any) -> None:
    if handle is not None:
        handle.cancel()
