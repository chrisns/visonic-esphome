"""The mock panel as a TCP server on 127.0.0.1, for the ESPHome host build.

Two ports:
  UART port     one client, the firmware's serial adapter. A stream of records in each
                direction that carries the UART bytes and, in band, the baud rate.
  control port  any number of test scripts. One text command a line, one flat JSON line back.

The record framing is the one fixed in docs/design/core-contracts.md section 11, which the
host adapter (components/visonic/va_serial_host.cpp) already speaks. What a BAUD record means
to the panel, the timing rules and the control commands are specified in
docs/design/mock-panel.md section 5.

The panel runs on real time here. It lives as long as the server does: a client that goes
away and comes back finds the baud rate, the session and the arm state as it left them.
"""

from __future__ import annotations

import argparse
import asyncio
import collections
import copy
import json
import signal
import time
from typing import Any, Callable

from . import wire
from .model import PanelConfig
from .panel import MockPanel, TxFrame
from .trace import TraceWriter, dumps

LOOPBACK = "127.0.0.1"

# Record types, the same in both directions (docs/design/core-contracts.md section 11).
REC_DATA = 0x01
REC_BAUD = 0x02
# Optional, from the firmware: who caused the frame in the DATA record that follows (ASCII: ha,
# cloud, internal). An adapter that does not send it changes nothing: the origin is then "unknown".
REC_ORIGIN = 0x03
# One type of our own. A receiver skips a type it does not know, so the firmware ignores it.
REC_NOTE = 0x7E
MAX_RECORD = 1024
DEFAULT_MASTER_BAUD = 9600     # assumed until the client's first BAUD record


def record(kind: int, payload: bytes) -> bytes:
    return bytes([kind]) + len(payload).to_bytes(2, "big") + payload


class RealTimeScheduler:
    """The panel's clock on a running asyncio loop: nanoseconds since the server started."""

    def __init__(self, loop: asyncio.AbstractEventLoop) -> None:
        self._loop = loop
        self._t0 = time.monotonic_ns()

    def now_ns(self) -> int:
        return time.monotonic_ns() - self._t0

    def call_at_ns(self, when_ns: int, fn: Callable[..., None], *args: Any) -> Any:
        return self._loop.call_later(max(0, when_ns - self.now_ns()) / 1e9, fn, *args)


class MockPanelServer:
    def __init__(self, cfg: PanelConfig | None = None, uart_port: int = 0, control_port: int = 0,
                 pace: str = "byte", chunk_ms: float = 2.0, record_path: str | None = None, profile: str = "oracle") -> None:
        if pace not in ("byte", "frame"):
            raise ValueError("pace must be byte or frame")
        if profile not in PROFILES:
            raise ValueError(f"profile must be one of: {', '.join(PROFILES)}")
        self.profile = profile
        self.cfg = cfg or PanelConfig()
        self._base_cfg = copy.deepcopy(self.cfg)
        self.uart_port = uart_port
        self.control_port = control_port
        self.pace = pace
        self.chunk_ns = round(chunk_ms * 1e6)
        self.record_path = record_path
        self.sched: RealTimeScheduler | None = None
        self.panel: MockPanel | None = None
        self.trace: TraceWriter | None = None
        self._uart: asyncio.Server | None = None
        self._control: asyncio.Server | None = None
        self._writer: asyncio.StreamWriter | None = None
        self.master_baud = 0
        self._master_free_ns = 0
        self._stop = asyncio.Event()
        self.clients_served = 0
        self.skipped_records = 0
        # A BAUD record waits for the master's bytes that are still on the wire (core-contracts.md
        # section 7: a rate change never overtakes bytes handed over before it). (when, rate).
        self._pending_baud: tuple[int, int] | None = None
        self.counts: dict[str, int] = {}
        self._origin = ""              # from an ORIGIN record, for the DATA record that follows it
        self.timer_worst_late_ns = 0   # how late this process was ever woken from a 5 ms sleep
        # Byte pacing: the pieces still to go, (due, bytes), in the order of the wire. One
        # timer drains it from the front. A timer per piece would leave the order to asyncio's
        # timer heap, which does not keep two pieces in order when the loop is late and their
        # due times cross or tie (tests/test_late_loop.py).
        self._paced: collections.deque[tuple[int, bytes]] = collections.deque()
        self._pump_at: int | None = None
        self._timer_task: asyncio.Task | None = None

    # ------------------------------------------------------------------ life cycle
    async def start(self) -> None:
        loop = asyncio.get_running_loop()
        self.sched = RealTimeScheduler(loop)
        self._new_panel()
        if self.record_path:
            self.trace = TraceWriter(self.record_path, "recording", name="tcp", description="Recorded by the mock panel's TCP server on real time.",
                                     panel_baud=self.cfg.baud, pace=self.pace, profile=self.profile)
        # Loopback only, in code: this server must never be reachable from another machine.
        self._uart = await asyncio.start_server(self._uart_client, LOOPBACK, self.uart_port)
        self._control = await asyncio.start_server(self._control_client, LOOPBACK, self.control_port)
        self.uart_port = self._uart.sockets[0].getsockname()[1]
        self.control_port = self._control.sockets[0].getsockname()[1]
        self._timer_task = loop.create_task(self._noise_timer())

    async def _noise_timer(self) -> None:
        """A timer that only sleeps 5 ms at a time and notes how late it was ever woken. It is
        this process's own measure of how busy the machine is. A runner that wants to know
        whether a late acknowledgement was the master's doing or the machine's asks for it:
        it does not depend on anything the master reports about itself."""
        while True:
            before = time.monotonic_ns()
            await asyncio.sleep(0.005)
            late = time.monotonic_ns() - before - 5_000_000
            if late > self.timer_worst_late_ns:
                self.timer_worst_late_ns = late

    def _new_panel(self) -> None:
        assert self.sched is not None
        self.cfg = copy.deepcopy(self._base_cfg)      # zones included: a reset forgets open and bypassed zones
        self.panel = MockPanel(self.sched, self.cfg, on_tx=self._frame_done, on_tx_start=self._frame_started)

    async def serve_until_stopped(self) -> None:
        await self._stop.wait()
        await self.close()

    def stop(self) -> None:
        self._stop.set()

    async def close(self) -> None:
        if self._timer_task is not None:
            self._timer_task.cancel()
        for server in (self._uart, self._control):
            if server is not None:
                server.close()
        if self._writer is not None:
            self._writer.close()
        for server in (self._uart, self._control):
            if server is not None:
                try:
                    await asyncio.wait_for(server.wait_closed(), 2)
                except asyncio.TimeoutError:      # the same class as TimeoutError from Python 3.11
                    pass
        if self.trace is not None:
            self.trace.close()
            self.trace = None

    def _note(self, **fields: Any) -> None:
        if self.trace is not None and self.sched is not None:
            self.trace.write(self.sched.now_ns(), "note", **fields)

    # ------------------------------------------------------------------ UART port
    async def _uart_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        if self._writer is not None:
            # A UART has one far end.
            writer.write(record(REC_NOTE, b"busy: another client holds the UART"))
            await writer.drain()
            writer.close()
            return
        self._writer = writer
        self.clients_served += 1
        self._set_master_baud(DEFAULT_MASTER_BAUD, "open")
        try:
            while True:
                head = await reader.readexactly(3)
                kind, length = head[0], int.from_bytes(head[1:], "big")
                if length > MAX_RECORD:
                    raise ValueError(f"record of {length} bytes")
                payload = await reader.readexactly(length) if length else b""
                self._uart_record(kind, payload)
        except (asyncio.IncompleteReadError, ConnectionError):
            pass
        except ValueError as ex:
            # A protocol error: say why, then close the link.
            try:
                writer.write(record(REC_NOTE, str(ex).encode("ascii", "replace")))
                await writer.drain()
            except ConnectionError:
                pass
        finally:
            self._writer = None
            self._paced.clear()            # what was on its way to this client goes nowhere
            self.master_baud = 0
            self._pending_baud = None
            self._origin = ""
            if self.panel is not None:
                self.panel.master_gone()       # a session it had open is now one nobody owns
            if self.trace is not None and self.sched is not None:
                self.trace.write(self.sched.now_ns(), "panel", dir="tx", k="link", ctl="close", baud=0)
            writer.close()

    def _uart_record(self, kind: int, payload: bytes) -> None:
        assert self.sched is not None and self.panel is not None
        now = self.sched.now_ns()
        if kind == REC_BAUD:
            if len(payload) != 4:
                raise ValueError("a BAUD record must be 4 bytes")
            baud = int.from_bytes(payload, "big")
            if baud not in wire.BAUDS:
                raise ValueError(f"baud {baud} is not 9600 or 38400")
            if now < self._master_free_ns:
                # The firmware's own set_baud refuses this (kBusy): its transmit has not drained.
                # The rate changes when the last byte has left, never under it.
                self.counts["baud record while the transmit was busy"] = self.counts.get("baud record while the transmit was busy", 0) + 1
                self._note(k="baud_while_busy", text=f"BAUD {baud} came {(self._master_free_ns - now) / 1e6:.1f} ms before the transmit drained")
                self._pending_baud = (self._master_free_ns, baud)
                self.sched.call_at_ns(self._master_free_ns, self._apply_pending_baud, self._pending_baud)
            else:
                self._pending_baud = None
                self._set_master_baud(baud, "baud")
        elif kind == REC_DATA:
            if not payload:
                return
            start = max(now, self._master_free_ns)
            baud = self._pending_baud[1] if self._pending_baud is not None and start >= self._pending_baud[0] else self.master_baud
            end = start + len(payload) * wire.byte_ns(baud)
            self._master_free_ns = end
            origin, self._origin = self._origin, ""
            if self.trace is not None:
                extra = {"origin": origin} if origin else {}
                self.trace.frame(start, "tx", payload, baud=baud, raw=True, **extra)
            self.sched.call_at_ns(end, self._rx, payload, baud, start, end, origin)
        elif kind == REC_ORIGIN:
            self._origin = payload.decode("ascii", "replace")[:16]
        else:
            self.skipped_records += 1          # a type we do not know is skipped by its length

    def _rx(self, payload: bytes, baud: int, start: int, end: int, origin: str) -> None:
        assert self.panel is not None
        self.panel.rx_origin = origin
        before = len(self.panel.violations)
        try:
            self.panel.rx_bytes(payload, baud, start, end)
        finally:
            self.panel.rx_origin = ""
        # A broken rule goes into the recording where it happened, so a run can be read afterwards.
        for line in self.panel.violations[before:]:
            self._note(k="violation", text=line[:400])

    def _apply_pending_baud(self, pending: tuple[int, int]) -> None:
        if self._pending_baud == pending and self._writer is not None:
            self._pending_baud = None
            self._set_master_baud(pending[1], "baud")

    def _set_master_baud(self, baud: int, ctl: str) -> None:
        if baud not in wire.BAUDS:
            raise ValueError(f"baud {baud} is not 9600 or 38400")
        self.master_baud = baud
        if self.trace is not None and self.sched is not None:
            self.trace.write(self.sched.now_ns(), "panel", dir="tx", k="link", ctl=ctl, baud=baud)

    def _seen_by_master(self, f: TxFrame) -> bytes:
        if self.master_baud == 0:
            return b""
        return f.data if f.baud == self.master_baud else wire.resample(f.data, f.baud, self.master_baud)

    def _frame_started(self, f: TxFrame) -> None:
        """Byte pacing: hand the frame over in pieces, each when its last byte would have arrived."""
        if self.pace != "byte" or self._writer is None or self.sched is None:
            return
        seen = self._seen_by_master(f)
        if not seen:
            return
        if seen is not f.data:
            # Noise has no byte timing worth modelling: deliver it when the frame ends.
            self._pace(f.end_ns, seen)
            return
        bn = wire.byte_ns(f.baud)
        per_chunk = max(1, self.chunk_ns // bn)
        for offset in range(0, len(seen), per_chunk):
            piece = seen[offset:offset + per_chunk]
            self._pace(f.start_ns + (offset + len(piece)) * bn, piece)

    def _pace(self, due_ns: int, piece: bytes) -> None:
        """Queue a piece behind every piece queued before it. It leaves at its due time or,
        when an earlier piece is late, right after that one: never before it."""
        self._paced.append((due_ns, piece))
        self._arm_pump()

    def _arm_pump(self) -> None:
        assert self.sched is not None
        if self._paced and self._pump_at is None:
            self._pump_at = self._paced[0][0]
            self.sched.call_at_ns(self._pump_at, self._pump)

    def _pump(self) -> None:
        assert self.sched is not None
        self._pump_at = None
        now = self.sched.now_ns()
        while self._paced and self._paced[0][0] <= now:
            self._write(self._paced.popleft()[1])
        self._arm_pump()

    def _frame_done(self, f: TxFrame) -> None:
        seen = self._seen_by_master(f)
        if self.trace is not None:
            extra: dict[str, Any] = {"baud": f.baud, "note": f.note}
            if self.master_baud == 0:
                extra["heard"] = False
            elif f.baud != self.master_baud:
                extra["garbled"] = True
                extra["sent_hex"] = f.data.hex()
            self.trace.frame(f.end_ns, "rx", seen or f.data, **extra)
        if self.pace == "frame" and seen:
            self._write(seen)

    def _write(self, data: bytes) -> None:
        if self._writer is not None and not self._writer.is_closing():
            self._writer.write(record(REC_DATA, data))

    # ------------------------------------------------------------------ control port
    async def _control_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            while line := await reader.readline():
                text = line.decode("ascii", "replace").strip()
                if not text:
                    continue
                try:
                    reply = self.command(text)
                except Exception as ex:  # noqa: BLE001  a bad command must not stop the panel
                    reply = {"ok": False, "error": f"{type(ex).__name__}: {ex}"}
                writer.write((dumps(reply) + "\n").encode("ascii"))
                await writer.drain()
                if text == "quit":
                    break
        except ConnectionError:
            pass
        finally:
            writer.close()

    def command(self, text: str) -> dict[str, Any]:
        """One control command. Returns a flat dict."""
        assert self.panel is not None
        p = self.panel
        words = text.split()
        cmd, args = words[0], words[1:]
        self._note(k="control", text=text)
        if cmd == "state":
            out = {k: (v if isinstance(v, (bool, int, str)) else str(v)) for k, v in p.snapshot().items()}
            out.update(ok=True, master_baud=self.master_baud, client=self._writer is not None, enrolled=p.enrolled,
                       unsatisfied=len(p.unsatisfied), dropped=len(p.dropped), sessions=p.sessions_opened,
                       captures_done=len(p.captures_done), powerlink_lost=p.powerlink_lost, profile=self.profile)
            return out
        if cmd == "judge":
            # What the panel itself measured about its master, and how busy this process found the machine.
            return {"ok": True, **p.judge(), "timer_worst_late_ms": round(self.timer_worst_late_ns / 1e6),
                    "violations": len(p.violations), "dropped": len(p.dropped), "unsatisfied": len(p.unsatisfied), "profile": self.profile}
        if cmd == "unsatisfied":
            return {"ok": True, "count": len(p.unsatisfied), "items": " | ".join(p.unsatisfied[-20:])}
        if cmd == "commands":
            return {"ok": True, "count": len(p.commands),
                    "items": " | ".join(f"{c['what']} from {c['origin']}: {c['outcome']}" for c in p.commands[-20:])}
        if cmd == "violations":
            return {"ok": True, "count": len(p.violations), "rules": " ".join(p.violation_rules()), "first": " | ".join(p.violations[:10]),
                    "invariants": " ".join(sorted({v["invariant"] for v in p.violation_log if v["invariant"]}))}
        if cmd == "dropped":
            return {"ok": True, "count": len(p.dropped), "items": " | ".join(p.dropped[-20:])}
        if cmd == "counts":
            return {"ok": True, **{k.replace(" ", "_"): v for k, v in sorted(p.counts.items())}}
        if cmd == "zone":
            number, what = int(args[0]), args[1]
            if what in ("open", "close"):
                p.zone_event(number, what == "open")
            elif what == "motion":
                p.zone_motion(number)
            elif what in ("tamper_on", "tamper_off"):
                p.zone_tamper(number, what == "tamper_on")
            elif what == "add":
                p.add_zone(number)
            elif what == "remove":
                p.remove_zone(number)
            else:
                raise ValueError("zone N open|close|motion|tamper_on|tamper_off|add|remove")
        elif cmd == "keypad":
            if args[0] == "disarm":
                p.keypad_disarm()
            elif args[0] == "mute":
                if not p.mute_siren():
                    return {"ok": False, "error": "no siren is sounding"}
            elif args[0] in ("arm_away", "arm_home"):
                if not p.keypad_arm(args[0][4:], instant="instant" in args):
                    return {"ok": False, "error": "the panel would not arm"}
            else:
                raise ValueError("keypad arm_away|arm_home|disarm|mute [instant]")
        elif cmd == "alarm":
            p.trigger_alarm(args[0])
        elif cmd == "capture":
            p.start_capture(int(args[0]), int(args[1]), requested=False)
        elif cmd == "flood":
            p.flood(float(args[0]), float(args[1]))
        elif cmd == "session":
            p.open_session(args[1] if len(args) > 1 else "09")
        elif cmd == "enrol_request":
            p.ask_to_enrol()
        elif cmd == "trouble":
            p.set_trouble(**{args[0]: args[1] == "on"})
        elif cmd == "set":
            self._set(args[0], " ".join(args[1:]))
        elif cmd == "reset":
            self._new_panel()
        elif cmd == "quit":
            self.stop()
        else:
            raise ValueError(f"unknown command {cmd!r}")
        return {"ok": True}

    def _set(self, name: str, text: str) -> None:
        cfg = self.cfg
        if not hasattr(cfg, name):
            raise ValueError(f"no switch called {name}")
        current = getattr(cfg, name)
        value: Any
        if isinstance(current, bool):
            value = text.lower() in ("1", "true", "on", "yes")
        elif isinstance(current, int):
            value = int(text, 0)
        elif isinstance(current, float) or current is None:
            value = float(text)
        elif name == "forbid_commands":
            from .panel import COMMAND_NAMES  # noqa: PLC0415

            value = frozenset(text.replace(",", " ").split())
            if not value <= COMMAND_NAMES:
                raise ValueError(f"forbid_commands takes these names: {' '.join(sorted(COMMAND_NAMES))}")
        elif name == "image_bad_crc":
            # Pairs of image id and which send, as 1:1 2:3
            value = frozenset((int(a), int(b)) for a, b in (pair.split(":") for pair in text.replace(",", " ").split()))
        elif isinstance(current, frozenset):
            value = frozenset(int(x, 16) for x in text.replace(",", " ").split())
        elif isinstance(current, tuple):
            value = tuple(int(x) for x in text.replace(",", " ").split())
        elif isinstance(current, str):
            value = text
        else:
            raise ValueError(f"{name} cannot be set from the control port")
        setattr(cfg, name, value)


PROFILES = ("oracle", "firmware")


def config_from_args(pairs: list[str], profile: str = "oracle") -> PanelConfig:
    """The switches of a profile, then the ones given by name. A named switch wins, and it is
    in the command line for anybody to see."""
    if profile not in PROFILES:
        raise ValueError(f"profile must be one of: {', '.join(PROFILES)}")
    cfg = PanelConfig().firmware() if profile == "firmware" else PanelConfig()
    helper = MockPanelServer(cfg)
    for pair in pairs:
        name, _eq, value = pair.partition("=")
        helper._set(name, value)  # noqa: SLF001
    return helper.cfg


async def _amain(args: argparse.Namespace) -> None:
    server = MockPanelServer(config_from_args(args.set, args.profile), args.uart_port, args.control_port, args.pace, args.chunk_ms,
                             args.record, args.profile)
    await server.start()
    # SIGTERM ends the server as `quit` does, so that the recording is closed and written.
    # Python's default would end the process with the recording still in its file buffer
    # (tests/test_sigterm.py).
    asyncio.get_running_loop().add_signal_handler(signal.SIGTERM, server.stop)
    print(json.dumps({"uart_port": server.uart_port, "control_port": server.control_port, "host": LOOPBACK, "profile": args.profile}), flush=True)
    await server.serve_until_stopped()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="python3 -m mock_panel serve", description=__doc__)
    ap.add_argument("--uart-port", type=int, default=47001)
    ap.add_argument("--control-port", type=int, default=47002)
    ap.add_argument("--pace", choices=("byte", "frame"), default="byte")
    ap.add_argument("--chunk-ms", type=float, default=2.0)
    ap.add_argument("--record", default=None, help="write a trace of both directions to this file")
    ap.add_argument("--set", action="append", default=[], metavar="SWITCH=VALUE", help="a PanelConfig switch, may be repeated")
    ap.add_argument("--profile", choices=PROFILES, default="oracle",
                    help="oracle: the strict defaults pyvisonic was recorded against. firmware: those, with every behaviour "
                         "that was confirmed live at its confirmed value (docs/design/mock-panel.md section 3c)")
    args = ap.parse_args(argv)
    try:
        asyncio.run(_amain(args))
    except KeyboardInterrupt:
        pass
    return 0
