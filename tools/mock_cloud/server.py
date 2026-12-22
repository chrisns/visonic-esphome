"""MockCloud: both channels on 127.0.0.1, the online timer, and the verdict."""
from __future__ import annotations

import asyncio
import contextlib
import math
import shutil
import tempfile
import time
from typing import Any

from . import sealed
from .config import ALWAYS, PROFILES, REQUIREMENTS, Config, profile_needs, require_loopback
from .https import FilmStore, HttpsChannel, describe_offer, drop_private_keys, make_certificates
from .net import make_listener, open_stream, reset_socket
from .tcp import Link
from .transcript import Transcript


class MockCloud:
    """Start with 'await start()', stop with 'await stop()', which returns the verdict summary."""

    def __init__(self, cfg: Config | None = None) -> None:
        self.cfg = cfg or Config()
        self.cfg.check()
        require_loopback(self.cfg.bind)  # checked again here: nothing below may run for another address
        self.cipher = None
        if self.cfg.aes_key is not None:
            if not sealed.available():
                raise RuntimeError("the sealed variant is unimplemented on this interpreter: it has no 'cryptography' package")
            self.cipher = sealed.Cipher(self.cfg.aes_key)
        self.transcript = Transcript(None)
        self.films = FilmStore(self)
        self.https = HttpsChannel(self)
        self.injected: asyncio.Queue[str] = asyncio.Queue()
        self.hangup_now = asyncio.Event()
        self.tcp_port = 0
        self.https_port = 0
        self.certs: dict[str, str] = {}
        self.online = False
        self.connected = 0
        self.links: list[Link] = []
        self._tmp: str | None = None
        self._socks: list = []
        self._tasks: set[asyncio.Task] = set()
        self._accepters: list[asyncio.Task] = []
        self._tcp_n = 0
        self._https_n = 0
        self._sessions = 0
        self._last_poll = 0.0
        self._offline_timer: asyncio.TimerHandle | None = None
        self._redial_timer: asyncio.TimerHandle | None = None
        self._redial_from = 0.0
        self._redial_due = False  # a hang-up has been sent and the client has not dialled again yet
        self._https_busy = 0  # HTTPS connections being served right now
        self._stopping = False
        self._started = False

    # ------------------------------------------------------------ life cycle

    @property
    def stopping(self) -> bool:
        return self._stopping

    def _discard_tmp(self) -> None:
        if self._tmp:
            shutil.rmtree(self._tmp, ignore_errors=True)
            self._tmp = None

    async def start(self) -> "MockCloud":
        try:
            return await self._start()
        except BaseException:
            # A start that fails half way must leave nothing behind: no key, no certificate, no socket.
            for s in self._socks:
                with contextlib.suppress(OSError):
                    s.close()
            self._socks = []
            self.transcript.close()
            self._discard_tmp()
            raise

    async def _start(self) -> "MockCloud":
        cfg = self.cfg
        self.transcript = Transcript(cfg.transcript, profile=cfg.profile, panel_id=cfg.panels[0],
                                     time_scale_ppm=int(cfg.time_scale * 1_000_000), sealed=self.cipher is not None,
                                     requirements_as_profile=cfg.profile in PROFILES and cfg.require == profile_needs(cfg.profile))
        self.films.cloud = self
        self.https.tr = self.transcript
        self._tmp = tempfile.mkdtemp(prefix="mock-cloud-")
        try:
            self.certs = await asyncio.get_running_loop().run_in_executor(None, make_certificates, self._tmp, cfg.tls_cert, cfg.cert_names)
            self.https.prepare(self.certs)
        finally:
            # The listener holds its keys in memory from here on. No private key stays on disk, so
            # a run that is killed leaves certificates behind and nothing else.
            drop_private_keys(self._tmp)
        tcp, self.tcp_port = make_listener(cfg.bind, cfg.tcp_port, cfg.listen_tcp)
        self._socks = [s for s in (tcp,) if s is not None]
        web, self.https_port = make_listener(cfg.bind, cfg.https_port, cfg.listen_https)
        self._socks = [s for s in (tcp, web) if s is not None]
        if cfg.listen_tcp:
            self._accepters.append(asyncio.create_task(self._accept(tcp, self._tcp_conn)))
        if cfg.listen_https:
            self._accepters.append(asyncio.create_task(self._accept(web, self._https_conn)))
        self._accepters.append(asyncio.create_task(self._sweeper()))
        self.transcript.note("mock", "ready", tcp_port=self.tcp_port, https_port=self.https_port,
                             tcp_listening=cfg.listen_tcp, https_listening=cfg.listen_https)
        for camera in cfg.film_tasks:
            self.films.open_task(cfg.panels[0], camera, expected=False)
        self._started = True
        return self

    def ready_line(self) -> dict[str, Any]:
        """The one machine-readable line the command line prints once both ports are bound."""
        offer = describe_offer(self.cfg.tls_versions, self.cfg.tls_kx, self.cfg.tls_cert, self.cfg.tls_curves, self.cfg.tls_order)
        return {"mock_cloud": 1, "profile": self.cfg.profile, "host": self.cfg.bind, "tcp_port": self.tcp_port,
                "https_port": self.https_port, "cert_pem": self.certs.get("cert", ""), "cert_sha256": self.certs.get("cert_sha256", ""),
                "second_cert_sha256": self.certs.get("second_sha256", ""), "tls_min": offer["min_version"], "tls_max": offer["max_version"],
                "sealed": self.cipher is not None,
                # What a client that verifies is to trust, and the names the certificate carries.
                # With a chain it is the first root, whichever chain a fault then serves.
                "root_pem": self.certs.get("root", ""), "root_sha256": self.certs.get("root_sha256", ""),
                "cert_names": ",".join(self.cfg.cert_names), "tls_cert": self.cfg.tls_cert, "tls_curves": self.cfg.tls_curves,
                "tls_order": self.cfg.tls_order}

    # ------------------------------------------------------------ what the run must show

    def requirement_lines(self) -> list[dict[str, Any]]:
        """One line per thing demanded of this run: the name, what is needed, what was seen, and whether it is met."""
        tr, c = self.transcript, self.transcript.counters
        gap = -1
        if self._last_poll:
            gap = math.ceil(max(c.get("max_poll_gap_ms", 0) / 1000.0, time.monotonic() - self._last_poll))
        seen = {
            "hellos_min": c.get("hellos", 0), "scripts_min": c.get("scripts_done", 0), "idle_reads_min": c.get("idle_reads", 0),
            "hangups_min": c.get("hangups", 0), "redials_min": c.get("redials", 0), "polls_min": c.get("polls_ok", 0),
            "poll_gap_max_s": gap, "films_min": tr.films_ok(), "faults_min": c.get("faults_applied", 0),
            "film_gap_min_s": max((f.get("longest_gap_s", 0) for f in tr.films), default=0),
            "sessions_min": c.get("sessions", 0), "https_connections_min": c.get("https_connections", 0),
            "tls_failures_min": c.get("tls_failures", 0), "tls_failures_max": c.get("tls_failures", 0),
            "https_requests_max": c.get("https_requests", 0),
            "connections_max": c.get("sessions", 0) + c.get("https_connections", 0),
            "findings_max": len(tr.findings), "steps_failed_max": tr.steps_failed(), "films_failed_max": tr.films_failed(),
            "redial_pending_max": 1 if self._redial_due else 0,
        }
        out = []
        for name, need in [*self.cfg.require.items(), *((k, 0) for k in ALWAYS)]:
            got = seen[name]
            if name == "poll_gap_max_s":
                if need == 0:
                    continue  # no limit asked for
                met = 0 <= got <= need
            elif name.endswith("_min") or name == "film_gap_min_s":
                met = got >= need
            else:
                met = got <= need
            out.append({"kind": "requirement", "name": name, "need": need, "got": got, "met": met,
                        "what": REQUIREMENTS.get(name) or ALWAYS[name]})
        return out

    def met(self) -> bool:
        """True when every requirement is met as things stand. A run may be stopped then."""
        return all(line["met"] for line in self.requirement_lines())

    def idle(self) -> bool:
        """True when nothing is in flight: no HTTPS request being served and no request to the panel open."""
        return self._https_busy == 0 and not any(link.open for link in self.links if not link.gone.is_set())

    async def await_redial(self, seconds: float) -> None:
        """Until the client has dialled again after the last hang-up, for at most `seconds`. At once when none is owed."""
        end = time.monotonic() + seconds
        while self._redial_due and time.monotonic() < end:
            await asyncio.sleep(0.02)

    async def stop(self) -> dict[str, Any]:
        if not self._started:
            self.transcript.needs = self.requirement_lines()
            return self.transcript.summary()
        self._stopping = True
        self._started = False
        for timer in (self._offline_timer, self._redial_timer):
            if timer is not None:
                timer.cancel()
        for t in self._accepters:
            t.cancel()
        for s in self._socks:
            with contextlib.suppress(OSError):
                s.close()
        for t in list(self._tasks):
            t.cancel()
        for t in [*self._accepters, *self._tasks]:
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await t
        self.films.sweep(final=True)
        self.transcript.needs = self.requirement_lines()
        summary = self.transcript.summary()
        for line in self.transcript.needs:
            if not line["met"]:
                self.transcript.note("mock", "unmet", name=line["name"], need=line["need"], got=line["got"])
        self.transcript.note("mock", "verdict", **{k: summary[k] for k in ("ok", "requirements", "requirements_unmet", "findings",
                                                                             "steps_failed", "films_failed")})
        if self.cfg.verdict:
            self.transcript.write_verdict(self.cfg.verdict)
        self.transcript.close()
        self._discard_tmp()
        return summary

    async def __aenter__(self) -> "MockCloud":
        return await self.start()

    async def __aexit__(self, *exc) -> None:
        await self.stop()

    # ------------------------------------------------------------ accepting

    async def _accept(self, lsock, handler) -> None:  # noqa: ANN001
        loop = asyncio.get_running_loop()
        while True:
            try:
                conn, addr = await loop.sock_accept(lsock)
            except OSError:
                return
            if addr[0] != self.cfg.bind:  # cannot happen on a loopback listener; refuse all the same
                reset_socket(conn)
                continue
            conn.setblocking(False)
            task = asyncio.create_task(handler(conn))
            self._tasks.add(task)
            task.add_done_callback(self._tasks.discard)

    async def _tcp_conn(self, conn) -> None:  # noqa: ANN001
        self._tcp_n += 1
        n = self._tcp_n
        fault = self.fault_for("tcp", n)
        try:
            reader, writer = await open_stream(conn)
            link = Link(self, n, reader, writer)
            self.links.append(link)
            await link.run(fault)
        finally:
            with contextlib.suppress(OSError):
                conn.close()  # a no-op once the stream has closed it; needed when the task is cancelled early

    async def _https_conn(self, conn) -> None:  # noqa: ANN001
        self._https_n += 1
        self._https_busy += 1
        try:
            await self.https.handle(conn, self._https_n)
        finally:
            self._https_busy -= 1
            with contextlib.suppress(OSError):
                conn.close()

    async def _sweeper(self) -> None:
        while True:
            await asyncio.sleep(max(0.02, self.cfg.s(0.5)))
            self.films.sweep()

    # ------------------------------------------------------------ faults

    def fault_for(self, channel: str, n: int) -> tuple[str, float | None] | None:
        for f in self.cfg.faults:
            if f.channel == channel and f.path is None and f.when.hit(n):
                return f.name, f.arg
        return None

    def fault_for_request(self, path: str, n: int) -> tuple[str, float | None] | None:
        for f in self.cfg.faults:
            if f.channel == "https" and f.path == path and f.when.hit(n):
                return f.name, f.arg
        return None

    # ------------------------------------------------------------ session bookkeeping

    def _state(self) -> None:
        self.transcript.state(online=self.online, connected=self.connected > 0)

    def link_hello(self, link: Link) -> None:
        self.connected += 1
        if self._redial_due:
            self._redial_due = False
            if self._redial_timer is not None:
                self._redial_timer.cancel()
                self._redial_timer = None
            self.transcript.count("redials")
            self.transcript.note("cloud", "redial", conn=link.n, after_ms=int((time.monotonic() - self._redial_from) * 1000))
        self._state()

    def session_started(self, link: Link) -> int:
        self._sessions += 1
        return self._sessions

    def link_closed(self, link: Link) -> None:
        if link.hello.is_set():
            self.connected -= 1
            self._state()

    def hangup_sent(self) -> None:
        """A hang-up is on its way. From now until the client's next hello, a redial is awaited."""
        self._redial_due = True
        self._redial_from = time.monotonic()

    def expect_redial(self) -> None:
        if self._stopping or not self._redial_due:
            return  # the run is ending, or the client has dialled again already
        if self._redial_timer is not None:
            self._redial_timer.cancel()
        self._redial_from = time.monotonic()
        self._redial_timer = asyncio.get_running_loop().call_later(self.cfg.s(self.cfg.redial_window), self._redial_missed)

    def _redial_missed(self) -> None:
        self._redial_timer = None
        if not self._stopping:
            self._redial_due = False  # judged: it is a finding now, and no longer something the run is waiting for
            self.transcript.finding("hangup.redial", "cloud", "none", f"no redial within {self.cfg.redial_window:g} s of the hang-up")

    # ------------------------------------------------------------ online state

    def note_poll(self, panel: str) -> None:
        now = time.monotonic()
        if self._last_poll:
            gap = int((now - self._last_poll) * 1000)
            if gap > self.transcript.counters.get("max_poll_gap_ms", 0):
                self.transcript.counters["max_poll_gap_ms"] = gap
        self._last_poll = now
        self.transcript.count("polls_ok")
        if self._offline_timer is not None:
            self._offline_timer.cancel()
        self._offline_timer = asyncio.get_running_loop().call_later(self.cfg.s(self.cfg.offline_after), self._went_offline)
        if not self.online:
            self.online = True
            self._state()

    def _went_offline(self) -> None:
        self._offline_timer = None
        if self._stopping:
            return
        self.online = False
        self.transcript.count("offline_events")
        self.transcript.finding("online.timer", "https", "panel marked offline", f"no valid poll for {self.cfg.offline_after:g} s")
        self._state()

    # ------------------------------------------------------------ run-time orders

    def inject(self, step: str) -> None:
        """Queue one more script step for the live session (it runs when the session is idle)."""
        self.injected.put_nowait(step)

    def hang_up(self) -> None:
        """Hang up the live session at its next idle moment."""
        self.hangup_now.set()
