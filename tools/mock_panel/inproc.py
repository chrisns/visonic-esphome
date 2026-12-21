"""The mock panel on somebody else's event loop, with a serial line between it and a master.

`VirtualLine` is the wire. It keeps one baud rate for each end, times every byte at the
sender's rate, and hands the receiver what its UART would read. It has the methods the
oracle's `serialx` stub expects of a port, so pyvisonic's connection manager can open it,
change its rate and close it.

No asyncio import: the loop only has to offer `time_ns()` and `call_at_ns()`.
"""

from __future__ import annotations

from typing import Any, Callable

from . import wire
from .model import PanelConfig
from .panel import MockPanel, TxFrame


class LoopScheduler:
    """Adapts a loop with integer nanosecond timers to what the panel wants."""

    def __init__(self, loop: Any) -> None:
        self._loop = loop

    def now_ns(self) -> int:
        return self._loop.time_ns()

    def call_at_ns(self, when_ns: int, fn: Callable[..., None], *args: Any) -> Any:
        return self._loop.call_at_ns(when_ns, fn, *args)


class VirtualLine:
    """A full-duplex serial line with a baud rate at each end."""

    def __init__(self, loop: Any, cfg: PanelConfig | None = None, wall: Callable[[], Any] | None = None,
                 chunked: bool = False) -> None:
        self.loop = loop
        self.sched = LoopScheduler(loop)
        self.panel = MockPanel(self.sched, cfg, on_tx=self._panel_frame, wall=wall)
        self.chunked = chunked                   # deliver panel frames in pieces, to test reassembly
        self.transport: Any = None
        self.cut = False                         # a master that is killed gets no chance to say goodbye
        self.master_baud = 0
        self._master_free_ns = 0
        # Observers. Each gets flat keyword fields. The oracle harness writes them to the trace.
        self.on_master_frame: Callable[..., None] = lambda **kw: None
        self.on_panel_frame: Callable[..., None] = lambda **kw: None
        self.on_link: Callable[..., None] = lambda **kw: None
        self.classify_master: Callable[[bytes], str] = lambda data: ""
        self.origin_of: Callable[[bytes], str] = lambda data: ""     # who caused a frame of the master: ha, cloud, internal
        # Delivered panel frames that still want an acknowledgement: (tag, number, when it arrived).
        # There is no identifier on the wire, so an acknowledgement answers the oldest of them.
        # One that has waited past the panel's own deadline is no longer waiting: the panel has
        # given up on it too, and the next acknowledgement is for a later frame.
        self._ack_tags: list[tuple[str, int, int]] = []
        self.unanswered: list[int] = []          # numbers of the frames a hand-over or a close left unacknowledged for good
        self._master_seq = 0                     # frames the master has written, counted here
        self._panel_seq = 0                      # frames the panel has sent, counted here
        self._last_panel_baud = self.panel.baud

    # ------------------------------------------------------------ the master's end
    def attach(self, transport: Any, baud: int) -> None:
        self.transport = transport
        self.master_baud = baud
        self.forget_unacknowledged()
        self.panel.master_gone()
        self.on_link(ctl="open", baud=baud)

    def detach(self) -> None:
        self.transport = None
        self.panel.master_gone()
        self.on_link(ctl="close", baud=self.master_baud)

    def forget_unacknowledged(self) -> None:
        self.unanswered += [number for _tag, number, _at in self._ack_tags]
        self._ack_tags.clear()

    def _expire_unanswered(self, now: int) -> None:
        limit = round(self.panel.cfg.ack_deadline_s * 1e9)
        while self._ack_tags and now - self._ack_tags[0][2] > limit:
            self.unanswered.append(self._ack_tags.pop(0)[1])

    def master_set_baud(self, baud: int) -> None:
        self.master_baud = baud
        self.on_link(ctl="baud", baud=baud)

    def master_tx_idle_delay(self) -> float:
        return max(0, self._master_free_ns - self.sched.now_ns()) / 1e9

    def master_write(self, data: bytes) -> None:
        if self.cut:
            return               # the wire is cut: what the master writes now goes nowhere and is seen by nobody
        now = self.sched.now_ns()
        start = max(now, self._master_free_ns)
        end = start + len(data) * wire.byte_ns(self.master_baud)
        self._master_free_ns = end
        tag = self.classify_master(data)
        ack_of = 0
        self._expire_unanswered(start)
        if len(data) > 1 and data[1] == 0x02 and self._ack_tags:
            # An acknowledgement answers the oldest frame that wants one, and takes its tag.
            answered, ack_of, _at = self._ack_tags.pop(0)
            tag = tag or answered
        self._master_seq += 1
        seq = self._master_seq
        origin = self.origin_of(data)
        garbled = self.master_baud != self.panel.baud
        self.on_master_frame(t_ns=start, data=data, baud=self.master_baud, garbled=garbled, tag=tag, seq=seq, ack_of=ack_of, origin=origin)
        self.sched.call_at_ns(end, self._to_panel, data, self.master_baud, start, end, tag, seq, origin)

    def _to_panel(self, data: bytes, baud: int, start: int, end: int, tag: str, seq: int = 0, origin: str = "") -> None:
        self.panel.rx_tag, self.panel.rx_seq, self.panel.rx_origin = tag, seq, origin
        try:
            self.panel.rx_bytes(data, baud, start, end)
        finally:
            self.panel.rx_tag, self.panel.rx_seq, self.panel.rx_origin = "", 0, ""

    # ------------------------------------------------------------ the panel's end
    def _panel_frame(self, f: TxFrame) -> None:
        if f.baud != self._last_panel_baud:
            self._last_panel_baud = f.baud
        heard = self.transport is not None
        seen = wire.resample(f.data, f.baud, self.master_baud) if (heard and f.baud != self.master_baud) else f.data
        garbled = heard and f.baud != self.master_baud
        self._panel_seq += 1
        # A frame that arrives whole with a bad checksum still wants its answer (ruling R-33).
        # One that lost bytes may be answered, if the master's reader completes it from what
        # follows, and is not owed one (`may_ack`).
        wants_ack = heard and not garbled and f.wants_ack
        may_ack = heard and not garbled and f.damaged and not f.wants_ack
        if wants_ack:
            self._ack_tags.append((f.tag, self._panel_seq, f.end_ns))
        self.on_panel_frame(t_ns=f.end_ns, data=seen, sent=f.data, baud=f.baud, garbled=garbled, heard=heard, note=f.note, tag=f.tag,
                            seq=self._panel_seq, cause=f.cause, wants_ack=wants_ack, damaged=f.damaged, may_ack=may_ack)
        if not heard or not seen:
            return
        if self.chunked and len(seen) > 2:
            cut = len(seen) // 2
            self.transport.feed(seen[:cut])
            self.transport.feed(seen[cut:])
        else:
            self.transport.feed(seen)
