"""A test bench for the mock panel: a clock that only moves when told to, and a hand-driven master."""

from __future__ import annotations

import heapq
from typing import Any, Callable

from mock_panel import MockPanel, PanelConfig, TxFrame, wire

NS = 1_000_000_000


class _Handle:
    def __init__(self) -> None:
        self.cancelled = False

    def cancel(self) -> None:
        self.cancelled = True


class Sched:
    def __init__(self) -> None:
        self.t = 0
        self._q: list[tuple[int, int, _Handle, Callable[..., None], tuple[Any, ...]]] = []
        self._n = 0

    def now_ns(self) -> int:
        return self.t

    def call_at_ns(self, when_ns: int, fn: Callable[..., None], *args: Any) -> _Handle:
        h = _Handle()
        self._n += 1
        heapq.heappush(self._q, (max(when_ns, self.t), self._n, h, fn, args))
        return h

    def run(self, seconds: float) -> None:
        until = self.t + round(seconds * NS)
        while self._q and self._q[0][0] <= until:
            when, _n, h, fn, args = heapq.heappop(self._q)
            self.t = when
            if not h.cancelled:
                fn(*args)
        self.t = until


class Bench:
    """One panel and the frames it has sent. `send` plays the master."""

    def __init__(self, **switches: Any) -> None:
        self.sched = Sched()
        self.cfg = PanelConfig()
        for key, value in switches.items():
            assert hasattr(self.cfg, key), key
            setattr(self.cfg, key, value)
        self.out: list[TxFrame] = []
        self.panel = MockPanel(self.sched, self.cfg, on_tx=self.out.append)
        self.baud = self.cfg.baud

    # ---- time
    def run(self, seconds: float) -> None:
        self.sched.run(seconds)

    # ---- the master's side
    def send_raw(self, data: bytes, settle: float = 0.08, baud: int | None = None) -> None:
        """Put bytes on the wire now, then let `settle` seconds pass after the last byte."""
        baud = baud or self.baud
        t0 = self.sched.now_ns()
        t1 = t0 + len(data) * wire.byte_ns(baud)
        self.sched.call_at_ns(t1, self.panel.rx_bytes, data, baud, t0, t1)
        self.sched.run((t1 - t0) / NS + settle)

    def send(self, payload: str | bytes, plus_one: bool = False, settle: float = 0.08) -> None:
        body = bytes.fromhex(payload) if isinstance(payload, str) else payload
        self.send_raw(wire.frame(body, plus_one), settle)

    def ack(self) -> None:
        self.send_raw(wire.frame(b"\x02\x43"), settle=0.0)

    # ---- what came back
    def take(self) -> list[TxFrame]:
        got, self.out[:] = list(self.out), []
        return got

    def kinds(self) -> list[str]:
        """Type bytes of the frames received since the last take, as text."""
        return [f"{f.data[1]:02x}" for f in self.take()]

    def notes(self) -> list[str]:
        return [f.note for f in self.take()]

    # ---- frames a master sends
    def login(self, code: str | None = None) -> None:
        self.send("24 00 00 " + (code or self.cfg.download_code) + " 00 00 00 00 00 00")

    def bare_login(self) -> None:
        self.send("09")

    def exit(self) -> None:
        self.send("0f")

    def read(self, addr: int, count: int, settle: float = 0.3) -> None:
        self.send(bytes([0x3E, addr & 0xFF, addr >> 8, count, 0x00, 0xB0, 0, 0, 0, 0, 0]), settle=settle)

    def write(self, addr: int, data: bytes) -> None:
        self.send(bytes([0x3D, addr & 0xFF, addr >> 8, len(data)]) + data)

    def arm(self, mode: int, pin: str = "1234") -> None:
        self.send(bytes([0xA1, 0, 0, mode]) + bytes.fromhex(pin) + bytes([0x07, 0, 0, 0, 0, 0x43]))

    def mute(self, pin: str = "1234") -> None:
        """The mute form of the arm frame, as pyvisonic sends it (py_types_sending.py:62)."""
        self.send(bytes([0xA1, 0, 0, 0x0B]) + bytes.fromhex(pin) + bytes([0, 0, 0, 0, 0, 0x43]))

    def siren(self, pin: str = "1234") -> None:
        """The siren trigger (py_types_sending.py:95)."""
        self.send(bytes.fromhex("b0 00 3e 0a" + pin + "05 ff 08 02 03 00 00 01 43"), settle=0.2)

    def siren_mode(self, event: int, pin: str = "1234") -> None:
        """Siren mode: 0c panic, 20 fire, 23 emergency (py_types_sending.py:94, py_visonic.py:83-85)."""
        self.send(bytes.fromhex("b0 00 47 09" + pin + "00 ff 08 0c 02") + bytes([event, 0x07, 0x43]), settle=0.2)

    def enrol(self, code: str | None = None) -> None:
        self.send(bytes.fromhex("ab 0a 00 00" + (code or self.cfg.download_code) + "00 00 00 00 00 43"), plus_one=True)

    def keepalive(self) -> None:
        self.send("ab 03 00 00 00 00 00 00 00 00 00 43", plus_one=True)

    def status_request(self, mask: int = 0x08) -> None:
        self.send(bytes([0xA2, 0, 0, mask, 0, 0, 0, 0, 0, 0, 0, 0x43]))

    def b0_request(self, *tags: int, settle: float = 0.5) -> None:
        self.send(bytes([0xB0, 0x01, 0x17, len(tags) + 5, 0x01, 0xFF, 0x08, 0xFF, len(tags), *tags, 0x43]), settle=settle)

    def set_baud(self, baud: int, pin: str = "1234") -> None:
        self.send(bytes.fromhex("b0 00 41 0d" + pin + "01 ff 28 0c 05 01 00") + bytes([baud >> 8, baud & 0xFF, 0x00, 0x05, 0x43]), settle=0.2)

    def bypass(self, zone: int, on: bool, code: str | None = None) -> None:
        mask = (1 << (zone - 1)).to_bytes(8, "little")
        self.send(bytes([0xB0, 0x00 if on else 0x04, 0x19, 0x0F]) + bytes.fromhex(code or self.cfg.download_code)
                  + bytes.fromhex("00 ff 01 03 08") + mask + b"\x43")

    def image_request(self, zone: int, count: int) -> None:
        self.send(bytes([0xAD, 0x0B, zone, count, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0x43]))

    def image_ack(self, zone: int, uid: int, image: int, status: int = 0, settle: float = 0.15) -> None:
        self.send_raw(wire.f4_frame(bytes([0xF4, 0x07, 0x00, 0x01, 0x04, wire.bcd(zone), uid, image, status])), settle)

    def image_next(self, zone: int, uid: int, image: int, settle: float = 0.15) -> None:
        self.send_raw(wire.f4_frame(bytes([0xF4, 0x10, 0x00, 0x01, 0x04, 0x00, wire.bcd(zone), uid, image])), settle)

    # ---- common starting points
    def enrolled(self) -> "Bench":
        self.enrol()
        self.run(0.2)
        self.take()
        return self
