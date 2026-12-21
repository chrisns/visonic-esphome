# Mirrors in part the reference tree's pl31 uplink and its test fakes.
"""The session channel: one Link per TCP connection on the mock's port for 5001.

A Link parses every frame strictly, answers as the real service is known or
believed to (behaviours.py has one row per rule), and runs the script of
requests to the panel. Nothing here trusts the client.
"""
from __future__ import annotations

import asyncio
import contextlib
import dataclasses
import time
from typing import TYPE_CHECKING

from . import sealed, wire
from .behaviours import ASSUMED
from .script import HANGUP_REQUEST, Request, camera_for_zone, expand
from .wire import ACK_PLAIN, HELLO, MSG_ID_MAX, NEG_ACK, REFUSAL, VIS_ACK, VIS_BBA

if TYPE_CHECKING:
    from .server import MockCloud

_FRAGMENTS = (3, 7, 1, 11)


class _Open:
    """One request the mock has sent and is still tracking."""

    def __init__(self, req: Request, expect: str, msg_id: int) -> None:
        self.req = req
        self.expect = expect
        self.msg_id = msg_id
        self.sends = 1
        self.sent_at = time.monotonic()
        self.acked = False
        self.ack_at = 0.0
        self.acks = 0
        self.replies: list[bytes] = []
        self.last_reply = 0.0
        self.wrong: list[str] = []
        self.done = False
        self.changed = asyncio.Event()


class Link:
    def __init__(self, cloud: "MockCloud", n: int, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        self.cloud = cloud
        self.cfg = cloud.cfg
        self.tr = cloud.transcript
        self.n = n
        self.reader = reader
        self.writer = writer
        self.split = wire.Splitter()
        self.link_last = 0  # last id used on this link, by either end
        self.own: dict[int, _Open] = {}  # every request the mock sent on this link, by id
        self.client_ids: dict[int, tuple[bytes, bool]] = {}  # id -> (payload, accepted)
        self.open: list[_Open] = []
        self.hello = asyncio.Event()
        self.gone = asyncio.Event()
        self.panel: str | None = None
        self.cipher = cloud.cipher
        self.once: set[str] = set()
        self.reset_on_hello = False
        self.hung_up = False
        self._wlock = asyncio.Lock()

    # ------------------------------------------------------------ sending

    def _frame_bytes(self, kind: str, msg_id: int, payload: bytes, panel: str | None = None, clear: bool = False) -> bytes:
        panel = panel or self.panel or self.cfg.panels[0]
        if self.cipher is not None and not clear:
            text = sealed.seal(self.cipher, payload, sealed.now_stamp(self.cfg.clock_offset))
            return wire.build("*" + kind, msg_id, self.cfg.cloud_account, panel, text, close=False)
        return wire.build(kind, msg_id, self.cfg.cloud_account, panel, payload)

    async def _send(self, raw: bytes, **meta) -> None:
        async with self._wlock:
            if self.writer.is_closing():
                return
            self.tr.mock_sent("cloud", raw, conn=self.n, **meta)
            try:
                if self.cfg.fragment:
                    i = k = 0
                    while i < len(raw):
                        step = _FRAGMENTS[k % len(_FRAGMENTS)]
                        self.writer.write(raw[i:i + step])
                        await self.writer.drain()
                        await asyncio.sleep(0)
                        i, k = i + step, k + 1
                else:
                    self.writer.write(raw)
                    await self.writer.drain()
            except (ConnectionError, OSError):
                pass

    def _clear(self, payload: bytes) -> bytes | None:
        """The clear payload of a frame the mock seals, for the transcript. None when nothing is sealed."""
        return payload if self.cipher is not None else None

    async def _ack(self, msg_id: int, payload: bytes) -> None:
        await self._send(self._frame_bytes(VIS_ACK, msg_id, payload), type=VIS_ACK, id=msg_id, clear_hex=self._clear(payload))

    async def _refuse(self, msg_id: int, panel: str | None = None, clear: bool = False) -> None:
        await self._send(self._frame_bytes(REFUSAL, msg_id, b"", panel, clear), type=REFUSAL, id=msg_id)

    def _finding(self, key: str, answer: str, detail: str = "", tag: str | None = None, **fields) -> None:
        self.tr.finding(key, "cloud", answer, detail, tag=tag, conn=self.n, **fields)

    def _finding_once(self, key: str, answer: str, detail: str = "") -> None:
        if (key, detail) not in self.once:
            self.once.add((key, detail))
            self._finding(key, answer, detail)

    # ------------------------------------------------------------ receiving

    async def _read_loop(self) -> None:
        try:
            while True:
                timeout = self.cfg.s(self.cfg.frame_timeout) if self.split.pending else None
                try:
                    data = await asyncio.wait_for(self.reader.read(4096), timeout)
                except asyncio.TimeoutError:
                    for ev in self.split.flush():
                        self._framing_error(ev[1], ev[2])
                    continue
                except (ConnectionError, OSError):
                    break
                if not data:
                    break
                for ev in self.split.feed(data):
                    if ev[0] == "error":
                        self._framing_error(ev[1], ev[2])
                        continue
                    frame = ev[1]
                    cls = frame.panel_class
                    self.tr.client_sent("cloud", frame.raw, conn=self.n, type=frame.kind, id=frame.msg_id,
                                        cls=None if cls is None or frame.sealed else f"{cls:02x}")
                    await self._on_frame(frame)
            for ev in self.split.flush():
                self._framing_error(ev[1], ev[2])
        finally:
            self.gone.set()

    def _framing_error(self, code: str, data: bytes) -> None:
        self.tr.client_sent("cloud", data, conn=self.n, error=code)
        if code == "bad_crc":
            key = "frame.bad_crc"
        elif code in ("bad_length", "bad_header", "bad_delimiters", "junk_bytes"):
            key = "frame.bad_length"
        else:
            key = "frame.malformed"  # the CRC and the length are right, the inside is not the layout
        self._finding(key, "silence", f"{code}, {len(data)} bytes")

    async def _on_frame(self, f: wire.Frame) -> None:
        if not f.upper_header:
            self._finding_once("frame.hex_case", "accepted")
        if f.kind == NEG_ACK or f.panel_id is None:
            self._finding("bba.type", "silence", f"type {f.kind}")
            return
        # identity
        if f.panel_id.upper() not in self.cfg.panels:
            if self.cfg.unknown_panel == "refuse":
                self._finding("ident.unknown_panel", "refusal, close", "panel id is not known to the service", tag=ASSUMED)
                await self._refuse(f.msg_id, panel=f.panel_id, clear=True)
                self.writer.close()
                return
            self._finding_once("ident.unknown_panel", "answered", "panel id is not the one this run is about")
        if self.panel is None:
            self.panel = f.panel_id.upper()
        if f.receiver is not None or f.account != self.cfg.account:
            self._finding_once("ident.account", "accepted", "account or receiver field differs")
        if f.panel_id != f.panel_id.upper():
            self._finding_once("ident.account", "accepted", "panel id is not upper case")
        # sealed variant
        if f.sealed:
            if self.cipher is None:
                self._finding("sealed.no_key", "clear refusal", f"type {f.kind}")
                await self._refuse(f.msg_id, clear=True)
                return
            try:
                data, stamp = sealed.unseal(self.cipher, f.payload)
            except sealed.SealError as ex:
                self._finding("sealed.with_key", "silence", f"region does not open: {ex}")
                return
            when = sealed.parse_stamp(stamp)
            if when is None or not sealed.skew_ok(when, self.cfg.clock_offset):
                self.tr.count("neg_acks")
                self.tr.note("cloud", "time_stamp_outside_window", conn=self.n, id=f.msg_id)
                await self._send(wire.build_neg_ack(sealed.now_stamp(self.cfg.clock_offset)), type=NEG_ACK, id=0)
                return
            f = dataclasses.replace(f, kind=f.kind[1:], payload=data)
            self.tr.note("cloud", "unsealed", conn=self.n, type=f.kind, id=f.msg_id, clear_hex=data)
        elif self.cipher is not None:
            self._finding("sealed.with_key", "silence", f"clear {f.kind} while a key is set")
            return
        if f.kind == VIS_BBA:
            await self._on_request(f)
        elif f.kind == VIS_ACK:
            await self._on_ack(f)
        else:
            self._finding("bba.type", "silence", f"type {f.kind}")

    async def _on_request(self, f: wire.Frame) -> None:
        payload, mid = f.payload, f.msg_id
        if not self.hello.is_set() and payload != HELLO:
            self._finding("hello.other_first", "refusal", "first request is not the hello")
            await self._refuse(mid)
            return
        # message id discipline
        if mid in self.own:
            self.tr.count("id_clashes")
            self.tr.note("cloud", "id_clash", conn=self.n, id=mid)
            await self._refuse(mid)
            return
        if mid == 0:
            self._finding("id.stale", "refusal", "id 0000 is never used")
            await self._refuse(mid)
            return
        seen = self.client_ids.get(mid)
        if seen is not None:
            if seen[0] == payload:
                self.tr.count("retransmits")
                self.tr.note("cloud", "retransmit", conn=self.n, id=mid)
                if seen[1]:
                    await self._ack(mid, wire.ack_for(payload))
                else:
                    await self._refuse(mid)
                return
            self._finding("id.repeated", "refusal", f"id {mid:04d} used again with another payload")
            await self._refuse(mid)
            return
        if self.link_last:
            ahead = wire.id_distance(mid, self.link_last)
            if ahead == 0 or ahead >= MSG_ID_MAX // 2:
                self._finding("id.stale", "refusal", f"id {mid:04d} is behind the link counter {self.link_last:04d}")
                await self._refuse(mid)
                return
            if ahead > 1:
                if self.cfg.id_skip == "refuse":
                    self._finding("id.skipped", "refusal", f"id {mid:04d} skips {ahead - 1} after {self.link_last:04d}")
                    await self._refuse(mid)
                    return
                self._finding("id.skipped", "accepted", f"id {mid:04d} skips {ahead - 1} after {self.link_last:04d}")
        self.link_last = mid
        accepted = await self._classify(mid, payload)
        self.client_ids[mid] = (payload, accepted)

    async def _classify(self, mid: int, payload: bytes) -> bool:
        """Answer one new client request. True when it was acknowledged."""
        why = wire.single_panel_frame(payload)
        if why is not None:
            self._finding("bba.payload", "refusal", why)
            await self._refuse(mid)
            return False
        cls = payload[1]
        form = wire.checksum_form(payload)
        if cls != 0xF4 and form != "standard" and self.cfg.bba_checksum == "exact":
            # The what-if: the service is as hard on a reply as it was seen to be on an acknowledgement.
            self._finding("bba.checksum", "refusal", f"class {cls:02x} with the {form} checksum", tag=ASSUMED)
            await self._refuse(mid)
            return False
        if payload == HELLO:
            if self.reset_on_hello:
                raw = self._frame_bytes(VIS_ACK, mid, ACK_PLAIN)
                self.tr.mock_sent("cloud", raw[:len(raw) // 2], conn=self.n, type=VIS_ACK, id=mid, cut=True)
                self.writer.write(raw[:len(raw) // 2])
                with contextlib.suppress(Exception):
                    await self.writer.drain()
                from .net import reset_writer  # noqa: PLC0415

                reset_writer(self.writer)
                return False
            await self._ack(mid, ACK_PLAIN)
            if not self.hello.is_set():
                self.tr.count("hellos")
                self.hello.set()
                self.cloud.link_hello(self)
            return True
        if cls == 0xF4:
            self._finding("bba.image", "refusal", "raw image frame")
            await self._refuse(mid)
            return False
        if cls == 0xA7:
            self._finding("bba.event", "refusal", "raw event frame")
            await self._refuse(mid)
            return False
        # a reply to a request in flight? Prefer the request acknowledged most recently.
        reasons: list[str] = []
        for o in sorted(self.open, key=lambda o: (o.acked, o.ack_at), reverse=True):
            fit = wire.reply_fits(o.req.payload, payload)
            if fit is not None:
                reasons.append(fit)
                continue
            if o.req.payload[1] in (0x09, 0x24) and any(r[1] == 0x3C for r in o.replies):
                reasons.append("a second 3c for one download request")
                continue
            if not o.acked:
                self._finding("req.ack_first", "accepted", f"reply to {o.req.name} came before its acknowledgement")
            if o.expect == "refuse":
                o.wrong.append("replied to a request it should have refused")
            o.replies.append(payload)
            o.last_reply = time.monotonic()
            o.changed.set()
            await self._ack(mid, wire.ack_for(payload))
            return True
        detail = reasons[0] if reasons else "no request in flight"
        # Which rule a reply broke: one of the three that hold a B0 reply to what was asked, or none of them.
        key = ("req.settings_asked" if "setting that was not asked for" in detail else
               "req.ask_list" if "ask-list" in detail else
               "req.table_reply" if detail.startswith("b0 42 reply is for") else "bba.unsolicited")
        if key == "bba.unsolicited" and self.cfg.unsolicited == "accept":
            self._finding(key, "accepted", f"class {cls:02x}: {detail}")
            await self._ack(mid, wire.ack_for(payload))
            return True
        self._finding(key, "refusal", f"class {cls:02x}: {detail}")
        await self._refuse(mid)
        return False

    async def _on_ack(self, f: wire.Frame) -> None:
        if not wire.is_canonical_ack(f.payload):
            self._finding("ack.form", "refusal", f"{len(f.payload)} byte acknowledgement payload is not one of the two forms")
            await self._refuse(f.msg_id)
            return
        o = self.own.get(f.msg_id)
        if o is None:
            self._finding("ack.unknown_id", "refusal", f"id {f.msg_id:04d} was not sent by the service")
            await self._refuse(f.msg_id)
            return
        o.acks += 1
        if o.acked:
            if o.acks > o.sends:  # the client may acknowledge every copy the service sent, no more
                self._finding("ack.duplicate", "ignored", f"acknowledgement {o.acks} of {o.req.name}, which was sent {o.sends} times")
            return
        o.acked = True
        o.ack_at = time.monotonic()
        if o.expect == "refuse":
            o.wrong.append("acknowledged a request it should have refused")
            if o.done:
                self._finding("req.gated", "none", f"late acknowledgement of {o.req.name}, which should have been refused")
        o.changed.set()

    # ------------------------------------------------------------ the service's side

    async def _send_request(self, req: Request, expect: str) -> _Open:
        self.link_last = wire.next_id(self.link_last)
        o = _Open(req, expect, self.link_last)
        self.own[o.msg_id] = o
        self.open.append(o)
        await self._send(self._frame_bytes(VIS_BBA, o.msg_id, req.payload), type=VIS_BBA, id=o.msg_id, cls=f"{req.payload[1]:02x}",
                         step=req.name, clear_hex=self._clear(req.payload))
        return o

    async def _resend(self, o: _Open) -> None:
        o.sends += 1
        self.tr.count("resends")
        await self._send(self._frame_bytes(VIS_BBA, o.msg_id, o.req.payload), type=VIS_BBA, id=o.msg_id, cls=f"{o.req.payload[1]:02x}",
                         step=o.req.name, resend=True, clear_hex=self._clear(o.req.payload))

    @staticmethod
    async def _wait(o: _Open, seconds: float) -> None:
        o.changed.clear()
        with contextlib.suppress(asyncio.TimeoutError):
            await asyncio.wait_for(o.changed.wait(), max(seconds, 0.0))

    async def _await_ack(self, o: _Open) -> None:
        for attempt in range(1 + self.cfg.resends):
            deadline = time.monotonic() + self.cfg.s(self.cfg.resend_interval)
            while not o.acked and time.monotonic() < deadline:
                await self._wait(o, deadline - time.monotonic())
            if o.acked:
                return
            if attempt < self.cfg.resends:
                await self._resend(o)

    async def _await_replies(self, o: _Open) -> None:
        if o.req.wants not in ("reply", "data", "all"):
            await asyncio.sleep(self.cfg.s(self.cfg.step_gap))
            return
        deadline = o.ack_at + self.cfg.s(self.cfg.reply_window)
        while not o.replies and time.monotonic() < deadline:
            await self._wait(o, deadline - time.monotonic())
        while o.replies:
            quiet = o.last_reply + self.cfg.s(self.cfg.reply_tail)
            if time.monotonic() >= quiet:
                return
            await self._wait(o, quiet - time.monotonic())

    def _close_request(self, o: _Open, outcome: str | None = None, **extra) -> str:
        o.done = True
        if o in self.open:
            self.open.remove(o)
        remarks = list(o.wrong)
        if outcome is None:
            answered = bool(o.replies)
            if o.req.wants == "data":
                # Only the setting itself is an answer here. A refusal or an empty record is not.
                answered = any(wire.carries_setting_data(o.req.payload, r) for r in o.replies)
                if o.replies and not answered:
                    remarks.append("the reply holds no data for the setting asked for")
            elif o.req.wants == "all":
                # A read of several settings comes back in several frames. Every one has to arrive.
                asked = wire.b0_asked_indexes(o.req.payload) or frozenset()
                got = frozenset().union(*(wire.settings_in(r) for r in o.replies)) & asked
                extra.update(asked=len(asked), covered=len(got))
                answered = bool(asked) and got == asked
                if o.replies and not answered:
                    remarks.append(f"{len(asked) - len(got)} of the {len(asked)} settings asked for did not come back")
            if answered and o.expect == "nodata":
                remarks.append("replied with data to a request that was to get none")
            if o.wrong:
                outcome = "wrong"
            elif not o.acked:
                outcome = "wrong" if o.replies else "silent"
            else:
                outcome = "answered" if answered else "acked"
        passed = {
            "answer": outcome == "answered",
            "ack": outcome in ("acked", "answered"),
            "refuse": outcome == "silent",
            "any": outcome in ("acked", "answered", "silent"),
            "nodata": outcome == "acked",
        }[o.expect]
        self.tr.step(conn=self.n, name=o.req.name, id=o.msg_id, gate=o.req.gate, expect=o.expect, outcome=outcome, **{"pass": passed},
                     sends=o.sends, ack_ms=int((o.ack_at - o.sent_at) * 1000) if o.acked else -1,
                     reply_frames=len(o.replies), reply_classes=" ".join(f"{r[1]:02x}" for r in o.replies),
                     why="; ".join(remarks), **extra)
        return outcome

    def _cut_off(self, o: _Open) -> None:
        """The request was still open when its task was cancelled.

        When the client dropped the link, that is the request's outcome and it fails. When the
        run itself was stopped, the request was never judged: it is noted, and it is no step.
        What a run must have shown before it may stop is the business of the requirements.
        """
        if self.cloud.stopping:
            o.done = True
            if o in self.open:
                self.open.remove(o)
            self.tr.note("cloud", "unfinished", conn=self.n, name=o.req.name, id=o.msg_id, acked=o.acked, reply_frames=len(o.replies))
        else:
            self._close_request(o, "link_lost")

    async def _request(self, req: Request, expect: str) -> str:
        o = await self._send_request(req, expect)
        try:
            await self._await_ack(o)
            if o.acked:
                await self._await_replies(o)
        except asyncio.CancelledError:
            self._cut_off(o)
            raise
        return self._close_request(o)

    async def _burst(self, pairs: list[tuple[Request, str]]) -> None:
        opens = [await self._send_request(req, "any") for req, _ in pairs]
        first_pass = 0
        try:
            for attempt in range(1 + self.cfg.resends):
                deadline = time.monotonic() + self.cfg.s(self.cfg.resend_interval)
                while time.monotonic() < deadline and not all(o.acked for o in opens):
                    await asyncio.sleep(min(0.02, max(deadline - time.monotonic(), 0)))
                if attempt == 0:
                    first_pass = sum(1 for o in opens if o.acked)
                if all(o.acked for o in opens):
                    break
                if attempt < self.cfg.resends:
                    for o in opens:
                        if not o.acked:
                            await self._resend(o)
            for o in opens:
                if o.acked:
                    await self._await_replies(o)
        except asyncio.CancelledError:
            for o in opens:
                self._cut_off(o)
            raise
        for o in opens:
            self._close_request(o)
        self.tr.note("cloud", "burst", conn=self.n, sent=len(opens), acked_first_pass=first_pass,
                     acked_total=sum(1 for o in opens if o.acked), answered=sum(1 for o in opens if o.replies))

    async def _step(self, step: str) -> None:
        name = step.split(":", 1)[0]
        pairs = expand(step, self.cfg)
        if name == "burst":
            await self._burst(pairs)
            return
        camera = None
        if name == "capture":
            camera = camera_for_zone(self.cfg.capture_zone)
            self.cloud.films.open_task(self.panel or self.cfg.panels[0], camera, expected=pairs[0][1] != "refuse")
        for req, expect in pairs:
            outcome = await self._request(req, expect)
            if req.name.endswith(".enter") and outcome not in ("answered", "acked"):
                break  # the panel did not enter download mode: the rest of the cycle has no meaning
            await asyncio.sleep(self.cfg.s(self.cfg.step_gap))
        if camera is not None:
            if outcome in ("answered", "acked"):
                await self.cloud.films.wait_done(self.panel or self.cfg.panels[0], camera, self.cfg.s(self.cfg.capture_wait))
            else:
                self.cloud.films.cancel_task(self.panel or self.cfg.panels[0], camera)

    async def _idle(self, seconds: float) -> bool:
        """Wait, running any injected steps. True when a hang-up was ordered."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if self.cloud.hangup_now.is_set():
                self.cloud.hangup_now.clear()
                return True
            if not self.cloud.injected.empty():
                await self._step(self.cloud.injected.get_nowait())
                deadline = time.monotonic() + seconds
                continue
            await asyncio.sleep(min(0.02, max(deadline - time.monotonic(), 0)))
        return False

    async def _hangup(self) -> None:
        o = await self._send_request(HANGUP_REQUEST, "ack")
        self.cloud.hangup_sent()
        try:
            await self._await_ack(o)
        except asyncio.CancelledError:
            self._cut_off(o)
            raise
        self.hung_up = True
        self.tr.count("hangups")
        closed = False
        if o.acked:
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(self.gone.wait(), self.cfg.s(self.cfg.close_window))
                closed = True
            if not closed:
                self._finding("hangup.request", "closed by the service", "client acknowledged the hang-up but kept the link open")
        else:
            self._finding("hangup.request", "closed by the service", "hang-up request was not acknowledged")
        self._close_request(o, closed_by_client=closed)
        self.cloud.expect_redial()

    async def _drive(self) -> None:
        try:
            await asyncio.wait_for(self.hello.wait(), self.cfg.s(self.cfg.hello_window))
        except asyncio.TimeoutError:
            self._finding("hello.window", "close", "no hello arrived")
            return
        session = self.cloud.session_started(self)
        if self.cfg.max_sessions and session > self.cfg.max_sessions:
            await self.gone.wait()
            return
        await asyncio.sleep(self.cfg.s(self.cfg.step_gap))
        for step in (self.cfg.script_first if session == 1 else self.cfg.script_next):
            await self._step(step)
        self.tr.count("scripts_done")  # every request of this session's script has its outcome
        if self.cfg.hangup_after is None:
            while not await self._idle(self.cfg.s(self.cfg.status_poll)):
                before = len(self.tr.steps)
                await self._step("status")
                if len(self.tr.steps) > before and self.tr.steps[-1].get("pass"):
                    self.tr.count("idle_reads")
        else:
            await self._idle(self.cfg.s(self.cfg.hangup_after))
        await self._hangup()

    async def run(self, fault: tuple[str, float | None] | None) -> None:
        from .net import close_writer, reset_writer  # noqa: PLC0415

        self.tr.count("sessions")
        self.tr.note("cloud", "connect", conn=self.n)
        how = "client"
        try:
            if fault is not None:
                name, arg = fault
                self.tr.count("faults_applied")
                self.tr.note("cloud", "fault", conn=self.n, fault=name, arg=-1 if arg is None or arg == float("inf") else int(arg * 1000))
                if name == "reset":
                    reset_writer(self.writer)
                    how = "fault"
                    return
                if name == "drop":
                    with contextlib.suppress(asyncio.TimeoutError, ConnectionError, OSError):
                        await asyncio.wait_for(self._discard(), self.cfg.s(1.0 if arg is None else arg))
                    how = "fault"
                    return
                if name == "stall":
                    if arg is None or arg == float("inf"):
                        with contextlib.suppress(ConnectionError, OSError):
                            await self._discard()
                        how = "fault"
                        return
                    await asyncio.sleep(self.cfg.s(arg))
                if name == "reset_mid_reply":
                    self.reset_on_hello = True
            reader = asyncio.create_task(self._read_loop())
            driver = asyncio.create_task(self._drive())
            try:
                done, pending = await asyncio.wait({reader, driver}, return_when=asyncio.FIRST_COMPLETED)
            except asyncio.CancelledError:
                # The run is being stopped. The two tasks of this link end with it, so that a request
                # still open is noted as cut off and not left to be thrown away with the event loop.
                for t in (reader, driver):
                    t.cancel()
                for t in (reader, driver):
                    with contextlib.suppress(asyncio.CancelledError, Exception):
                        await t
                how = "stop"
                raise
            how = "service" if driver in done and reader not in done else "client"
            for t in pending:
                t.cancel()
            for t in (reader, driver):
                with contextlib.suppress(asyncio.CancelledError, Exception):
                    await t
        finally:
            self.cloud.link_closed(self)
            self.tr.note("cloud", "disconnect", conn=self.n, by=how)
            await close_writer(self.writer)

    async def _discard(self) -> None:
        while await self.reader.read(4096):
            pass
