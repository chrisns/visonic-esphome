# Mirrors in part the reference tree's pl31 test helpers.
"""Shared test support: the reference client import, a tiny panel, raw clients.

Run from tools/:
    python3 -B -m unittest discover -s mock_cloud/tests -t . -v
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True  # before any import from the reference tree: nothing may be written there

import asyncio  # noqa: E402
import contextlib  # noqa: E402
import dataclasses  # noqa: E402
import os  # noqa: E402
import socket  # noqa: E402
import ssl  # noqa: E402
import subprocess  # noqa: E402
import time  # noqa: E402
import unittest  # noqa: E402
from pathlib import Path  # noqa: E402

from mock_cloud import Config, MockCloud, profile, script, wire  # noqa: E402
from mock_cloud.behaviours import BEHAVIOURS, tag  # noqa: E402
from mock_cloud.net import retire_orphans  # noqa: E402

PANEL = "1A2B3C"
ORACLE_TAG = "esphome-port-oracle-1"
ORACLE_TREE = Path(os.environ.get("VISONIC_ORACLE_TREE", Path(__file__).resolve().parents[3].parent / "visonic-pr-uplink"))
REPO = Path(__file__).resolve().parents[3]
FAST = 0.05  # time scale for tests that drive the mock with a raw client

# What a test asks of a run when it is about less than a whole uplink. A verdict is ok only when
# the run showed what was demanded, so a test that drives one session by hand, or posts files
# with no session at all, says so here, and the verdict prints the lowered lines.
ONE_SESSION = {"hellos_min": 1, "scripts_min": 1, "hangups_min": 0, "redials_min": 0, "polls_min": 0, "poll_gap_max_s": None}
NO_SESSION = {"hellos_min": 0, "scripts_min": 0, "hangups_min": 0, "redials_min": 0, "polls_min": 0, "poll_gap_max_s": None}
NO_POLLS = {"polls_min": 0, "poll_gap_max_s": None}


def oracle_problem() -> str | None:
    """None when the reference tree is present, clean and at the oracle tag. Read-only git calls."""
    if not (ORACLE_TREE / "custom_components/visonic/direct/pl31/session.py").is_file():
        return f"reference tree not found at {ORACLE_TREE}"
    env = dict(os.environ, GIT_OPTIONAL_LOCKS="0")
    try:
        at = subprocess.run(["git", "-C", str(ORACLE_TREE), "tag", "--points-at", "HEAD"], capture_output=True, text=True, env=env, timeout=20)
        dirty = subprocess.run(["git", "-C", str(ORACLE_TREE), "status", "--porcelain", "--untracked-files=no"],
                               capture_output=True, text=True, env=env, timeout=20)
    except (OSError, subprocess.SubprocessError) as ex:
        return f"git failed: {ex}"
    if ORACLE_TAG not in at.stdout.split():
        return f"reference tree is not at tag {ORACLE_TAG}"
    if dirty.stdout.strip():
        return "reference tree has local changes"
    return None


_ORACLE_PROBLEM = oracle_problem()


def reference():
    """The reference client package (pl31) from the tagged tree, or SkipTest."""
    if _ORACLE_PROBLEM:
        raise unittest.SkipTest(_ORACLE_PROBLEM)
    direct = str(ORACLE_TREE / "custom_components/visonic/direct")
    if direct not in sys.path:
        sys.path.insert(0, direct)
    import logging  # noqa: PLC0415

    logging.getLogger("pl31").setLevel(logging.CRITICAL)  # the client's own warnings are not test output
    import pl31  # noqa: PLC0415
    import pl31.arbiter  # noqa: PLC0415,F401
    import pl31.film  # noqa: PLC0415,F401
    import pl31.keepalive  # noqa: PLC0415,F401
    import pl31.session  # noqa: PLC0415,F401

    return pl31


def cfg(name: str = "strict", **over) -> Config:
    over.setdefault("time_scale", FAST)
    return profile(name, **over)


async def wait_until(pred, timeout: float = 5.0, step: float = 0.01):  # noqa: ANN001
    end = time.monotonic() + timeout
    while True:
        got = pred()
        if got:
            return got
        if time.monotonic() >= end:
            raise AssertionError("condition not met in time")
        await asyncio.sleep(step)


def findings(cloud: MockCloud, rule: str | None = None) -> list[dict]:
    return [f for f in cloud.transcript.findings if rule is None or f["rule"] == rule]


def steps(cloud: MockCloud) -> dict[str, dict]:
    return {f"{s['conn']}:{s['name']}": s for s in cloud.transcript.steps}


class MockCase(unittest.IsolatedAsyncioTestCase):
    """Starts nothing by itself. start() gives a running mock that is stopped at teardown."""

    async def start(self, config: Config | None = None) -> MockCloud:
        cloud = MockCloud(config or cfg())
        await cloud.start()
        self.addAsyncCleanup(cloud.stop)
        return cloud

    def assert_finding(self, cloud: MockCloud, rule: str, want_tag: str, answer: str | None = None) -> dict:
        """The mock recorded this rule as broken, and the rule carries the provenance tag the test names."""
        self.assertIn(rule, BEHAVIOURS)
        self.assertEqual(tag(rule), want_tag, f"{rule} is tagged {tag(rule)}")
        hits = findings(cloud, rule)
        self.assertTrue(hits, f"no finding for {rule}; got {[f['rule'] for f in cloud.transcript.findings]}")
        self.assertEqual(hits[0]["tag"], want_tag)
        if answer is not None:
            self.assertIn(answer, hits[0]["answer"])
        return hits[0]

    def assert_clean(self, cloud: MockCloud) -> None:
        self.assertEqual([(f["rule"], f["detail"]) for f in cloud.transcript.findings], [])

    def unmet(self, cloud: MockCloud) -> list[str]:
        """The names of the requirement lines the last verdict did not meet."""
        return [n["name"] for n in cloud.transcript.needs if not n["met"]]


class ReferenceCase(MockCase):
    """A MockCase with the real reference client wired as the integration wires it."""

    scale = 0.1

    async def asyncSetUp(self) -> None:
        reference()
        from pl31 import session  # noqa: PLC0415

        self._session_mod = session
        self._saved = session.CLOUD_DISCONNECT_RECONNECT
        if self.scale != 1.0:
            session.CLOUD_DISCONNECT_RECONNECT = self._saved * self.scale
        self.addCleanup(setattr, session, "CLOUD_DISCONNECT_RECONNECT", self._saved)

    def cfg(self, name: str = "strict", **over):  # noqa: ANN201
        over.setdefault("time_scale", self.scale)
        return cfg(name, **over)

    async def client(self, cloud, *, allow_arm=False, allow_write=False, allow_download=True, cache=0.0, panel=None,  # noqa: ANN001
                     keepalive=True, session_kw=None, uplink_kw=None, start=True):
        """The reference client, wired as cloud_uplink.py wires it."""
        from pl31 import CloudSession, Uplink  # noqa: PLC0415
        from pl31.arbiter import DEFAULT_NEVER_FORWARD, DEFAULT_UNSOLICITED, DOWNLOAD_TYPES  # noqa: PLC0415
        from pl31.film import FilmUploader  # noqa: PLC0415
        from pl31.keepalive import UpdateKeepAlive  # noqa: PLC0415

        kw = dict(backoff_initial=0.2, backoff_max=1.0, resume_delay=0.05, tick=0.02, connect_timeout=2.0)
        if self.scale == 1.0:
            kw = {}
        kw.update(session_kw or {})
        session = CloudSession("127.0.0.1", cloud.tcp_port, PANEL, **kw)
        film = FilmUploader(f"https://127.0.0.1:{cloud.https_port}/scripts/pir_film.php", session.panel_id, retry_delay=0.2)
        panel = panel or TinyPanel()
        ukw = dict(window=0.3, max_window=2.0, ack_wait=0.2, quiet_rx=0.0, quiet_after_frame=0.05)
        ukw.update(uplink_kw or {})
        uplink = Uplink(
            session, panel, **ukw, unsolicited_types=DEFAULT_UNSOLICITED, allow_arm=allow_arm, allow_write=allow_write,
            allow_download=allow_download,
            never_forward=DEFAULT_NEVER_FORWARD - DOWNLOAD_TYPES if allow_download else DEFAULT_NEVER_FORWARD,
            auto_stealth=not allow_download, foreign_download_stealth=allow_download, forward_images=True,
            download_cache_ttl=cache if allow_download else 0.0, film_uploader=film,
        )
        ka = UpdateKeepAlive(f"https://127.0.0.1:{cloud.https_port}/scripts/update.php", session.panel_id)
        if start:
            session.start()
            if keepalive:
                ka.start()

        async def stop() -> None:
            await ka.stop()
            await session.stop()
            await film.stop()

        self.addAsyncCleanup(stop)
        return session, uplink, ka, film, panel

    def assert_passed(self, cloud, summary) -> None:  # noqa: ANN001
        self.assert_clean(cloud)
        failed = [(s["name"], s["expect"], s["outcome"], s.get("why", "")) for s in cloud.transcript.steps if not s["pass"]]
        self.assertEqual(failed, [])
        self.assertEqual([(n["name"], n["need"], n["got"]) for n in cloud.transcript.needs if not n["met"]], [])
        self.assertTrue(summary["ok"], summary)


# ---------------------------------------------------------------- raw session client

class RawSession:
    """A hand-driven client for the session channel. It sends exactly the bytes a test gives it."""

    def __init__(self, port: int, panel: str = PANEL, account: str = "000000") -> None:
        self.port, self.panel, self.account = port, panel, account
        self.split = wire.Splitter()
        self.frames: list[wire.Frame] = []
        self.reader: asyncio.StreamReader | None = None
        self.writer: asyncio.StreamWriter | None = None
        self.eof = False

    async def open(self) -> "RawSession":
        self.reader, self.writer = await dial("127.0.0.1", self.port)
        return self

    async def close(self) -> None:
        if self.writer is not None:
            self.writer.close()
            with contextlib.suppress(Exception):
                await self.writer.wait_closed()

    def frame(self, kind: str, msg_id: int, payload: bytes) -> bytes:
        return wire.build(kind, msg_id, self.account, self.panel, payload)

    async def send(self, raw: bytes) -> None:
        self.writer.write(raw)
        await self.writer.drain()

    async def bba(self, msg_id: int, payload: bytes) -> None:
        await self.send(self.frame(wire.VIS_BBA, msg_id, payload))

    async def ack(self, msg_id: int, payload: bytes = wire.ACK_PLINK) -> None:
        await self.send(self.frame(wire.VIS_ACK, msg_id, payload))

    async def _pump(self, timeout: float) -> bool:
        try:
            data = await asyncio.wait_for(self.reader.read(4096), timeout)
        except asyncio.TimeoutError:
            return False
        except (ConnectionError, OSError):
            self.eof = True
            return False
        if not data:
            self.eof = True
            return False
        for ev in self.split.feed(data):
            assert ev[0] == "frame", f"the mock sent a bad frame: {ev[1]}"
            self.frames.append(ev[1])
        return True

    async def next(self, timeout: float = 2.0) -> wire.Frame:
        """The next frame from the mock."""
        end = time.monotonic() + timeout
        while not self.frames:
            left = end - time.monotonic()
            if left <= 0 or self.eof:
                raise AssertionError("no frame from the mock" + (" (link closed)" if self.eof else ""))
            await self._pump(left)
        return self.frames.pop(0)

    async def silence(self, window: float = 0.3) -> None:
        """Assert that the mock sends no byte at all for the whole window."""
        assert not self.frames, f"unread frames: {self.frames}"
        end = time.monotonic() + window
        while time.monotonic() < end:
            if await self._pump(end - time.monotonic()):
                break
        assert not self.frames and not self.split.pending, f"the mock answered: {self.frames}"

    async def closed(self, timeout: float = 2.0) -> bool:
        end = time.monotonic() + timeout
        while not self.eof and time.monotonic() < end:
            await self._pump(end - time.monotonic())
        return self.eof

    async def hello(self, msg_id: int = 1) -> wire.Frame:
        """Send the hello, check its acknowledgement, return the service's first request."""
        await self.bba(msg_id, wire.HELLO)
        ack = await self.next()
        assert (ack.kind, ack.msg_id, ack.payload) == (wire.VIS_ACK, msg_id, wire.ACK_PLAIN), ack
        return await self.next()


# ---------------------------------------------------------------- raw HTTPS client

def client_context(**over) -> ssl.SSLContext:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    for k, v in over.items():
        if k == "ciphers":
            ctx.set_ciphers(v)
        elif k == "ecdh":
            ctx.set_ecdh_curve(v)  # the one curve this client offers
        else:
            setattr(ctx, k, v)
    return ctx


@dataclasses.dataclass
class HttpReply:
    status: int
    headers: dict[str, str]
    body: bytes


async def read_reply(reader: asyncio.StreamReader, timeout: float = 5.0) -> HttpReply:
    head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout)
    lines = head.decode("latin-1").split("\r\n")
    status = int(lines[0].split(" ")[1])
    headers = {k.strip().lower(): v.strip() for k, _, v in (ln.partition(":") for ln in lines[1:] if ":" in ln)}
    if "content-length" in headers:
        body = await asyncio.wait_for(reader.readexactly(int(headers["content-length"])), timeout)
    else:
        body = await asyncio.wait_for(reader.read(), timeout)
    return HttpReply(status, headers, body)


async def dial(*args, **kwargs) -> tuple[asyncio.StreamReader, asyncio.StreamWriter]:
    """asyncio.open_connection, and on failure forget the transport asyncio left behind.

    A dial that meets a reset before asyncio has wrapped the socket can leave a transport
    registered on a descriptor that Python 3.15 has already closed. The next dial that gets
    that number would then fail in the loop, not in the mock. See net.retire_orphans.
    """
    try:
        return await asyncio.open_connection(*args, **kwargs)
    except BaseException:
        retire_orphans(asyncio.get_running_loop())
        raise


def live_on_closed(loop: asyncio.AbstractEventLoop) -> list:
    """Transports the loop still counts as live although their socket is closed.

    Each one keeps a descriptor number reserved in the loop. The next socket that gets the
    number fails with "File descriptor N is used by transport".
    """
    out = []
    for transport in list(getattr(loop, "_transports", {}).values()):
        sock = getattr(transport, "_sock", None)
        if not transport.is_closing() and (sock is None or sock.fileno() == -1):
            out.append(transport)
    return out


async def mute_tls_exchange(port: int, raw: bytes, timeout: float = 5.0) -> tuple[socket.socket, bytes]:
    """TLS by hand on a loopback socket: send one request, read up to the end of the reply head,
    then go quiet. The peer never reads again and never answers the service's close_notify.
    Returns the open socket, which the caller closes, and what was read.
    """
    loop = asyncio.get_running_loop()
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setblocking(False)
    try:
        await asyncio.wait_for(loop.sock_connect(sock, ("127.0.0.1", port)), timeout)
        incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
        tls = client_context().wrap_bio(incoming, outgoing)

        async def pump() -> None:
            data = outgoing.read()
            if data:
                await loop.sock_sendall(sock, data)

        async def fill() -> None:
            data = await asyncio.wait_for(loop.sock_recv(sock, 65536), timeout)
            if not data:
                raise ConnectionError("the service closed during the exchange")
            incoming.write(data)

        while True:
            try:
                tls.do_handshake()
                break
            except ssl.SSLWantReadError:
                await pump()
                await fill()
        await pump()
        tls.write(raw)
        await pump()
        got = b""
        while b"\r\n\r\n" not in got:
            try:
                got += tls.read(65536)
            except ssl.SSLWantReadError:
                await fill()
        return sock, got
    except BaseException:
        sock.close()
        raise


async def https_raw(port: int, raw: bytes, ctx: ssl.SSLContext | None = None, timeout: float = 5.0, sni: str | None = None) -> HttpReply:
    """One request on its own TLS connection, bytes exactly as given."""
    reader, writer = await asyncio.wait_for(
        dial("127.0.0.1", port, ssl=ctx or client_context(), server_hostname=sni), timeout)
    try:
        writer.write(raw)
        await writer.drain()
        return await read_reply(reader, timeout)
    finally:
        writer.close()
        with contextlib.suppress(Exception):
            await asyncio.wait_for(writer.wait_closed(), 1.0)


def update_request(port: int, body: bytes, *, headers: list[tuple[str, str]] | None = None, method: str = "POST",
                   path: str = "/scripts/update.php") -> bytes:
    """An update.php request in the reference client's exact shape (keepalive.py:175-182), unless overridden."""
    if headers is None:
        headers = [("Host", f"127.0.0.1:{port}"), ("Accept", "*/*"), ("Content-Type", "application/x-www-form-urlencoded"),
                   ("Content-Length", str(len(body))), ("Connection", "close")]
    return (f"{method} {path} HTTP/1.1\r\n" + "".join(f"{k}: {v}\r\n" for k, v in headers) + "\r\n").encode("latin-1") + body


def film_fields(index: int, count: int, data: bytes, *, serial: str = PANEL, camera: int = 3, file_type: str = "image", **over) -> bytes:
    """A pir_film.php body in the reference client's exact shape (film.py:136-143), unless overridden."""
    values = {"version": "0", "serial": serial, "camera": str(camera), "cameraTrigger": "0", "film": "0", "file": "0",
              "index": str(index), "frameNum": "0", "frameRate": "0", "fileType": file_type, "filmType": "live",
              "filesCount": str(count), "data": str(len(data))}
    values.update({k: str(v) for k, v in over.items()})
    return "".join(f"{k}: {v}\r\n" for k, v in values.items()).encode("ascii") + data + b"\r\n"


def film_request(port: int, body: bytes, *, connection: str = "close", headers: list[tuple[str, str]] | None = None) -> bytes:
    if headers is None:
        headers = [("Host", f"127.0.0.1:{port}"), ("User-Agent", "GPRS modem"), ("Accept", "*/*"),
                   ("Content-Type", "binary/octet-stream"), ("Content-Length", str(len(body))), ("Connection", connection)]
    return ("POST /scripts/pir_film.php HTTP/1.1\r\n" + "".join(f"{k}: {v}\r\n" for k, v in headers) + "\r\n").encode("latin-1") + body


JPEG1 = b"\xff\xd8\xff\xdb" + bytes(range(200)) + b"\xff\xd9"
JPEG2 = b"\xff\xd8\xff\xdb" + bytes(range(255, 55, -1)) * 2 + b"\xff\xd9"
WAV = b"RIFF\x24\x01\x00\x00WAVEfmt " + bytes(300)


# ---------------------------------------------------------------- a tiny panel for the reference Uplink

def _f4_crc(body: bytes) -> bytes:
    crc = 0
    for by in body:
        crc ^= by << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return bytes([crc & 0xFF, crc >> 8])


def f4_file_frames(seq: int, image_id: int, data: bytes, *, zone: int, uid: int, last: bool, total: int, chunk: int = 64) -> list[bytes]:
    """The image header and data frames of one synthetic file, as a panel sends them."""
    size = len(data)
    head = bytes([0xF4, 0x03, 0x00, seq, 0x15, 0x00, zone, uid, image_id, 0x00, 0x00, max(image_id - 1, 0), 1 if last else 0,
                  size & 0xFF, size >> 8, total]) + _f4_crc(data) + bytes.fromhex("05 07 00 00 ee 58 ff 01")
    out = [b"\x0d" + head + b"\x00\x00\x0a"]
    for i, off in enumerate(range(0, size, chunk)):
        part = data[off:off + chunk]
        out.append(b"\x0d" + bytes([0xF4, 0x05, 0x00, (seq + 0x10 * (i + 1)) & 0xFF, len(part)]) + part + b"\x00\x00\x0a")
    return out


def setting_frame(index: int, value: bytes = b"\x1e", form: str = "standard") -> bytes:
    """A B0 03 35 reply with one record: the index, one more byte, the value."""
    record = index.to_bytes(2, "little") + b"\x04" + value
    return wire.panel_frame(bytes([0xB0, 0x03, 0x35, len(record) + 5, 0xFF, 0x08, 0xFF, len(record)]) + record + b"\x01\x43", form)


def table_frame(table: int, first: int = 0, count: int = 1, form: str = "standard") -> bytes:
    """A B0 03 42 reply with one record for `count` elements of a table, from `first` on. The values are zeros."""
    record = (table.to_bytes(2, "little") + bytes.fromhex("20 00 08 00 00 00 04 00") + first.to_bytes(2, "little")
              + count.to_bytes(2, "little") + bytes(count))
    data = bytes([0xFF, 0x08, 0x0C, len(record)]) + record + b"\x11"
    return wire.panel_frame(bytes([0xB0, 0x03, 0x42, len(data)]) + data + b"\x43", form)


class TinyPanel:
    """Just enough of a panel for the reference Uplink: it answers the mock's scripted requests.

    It implements the PanelTransport protocol (arbiter.py:95-100). Every frame is synthetic.

    checksum: "standard", or "plus_one" for a panel that sends the other checksum form on every
        frame, its acknowledgement included (0d 02 43 bb 0a).
    frame_gap: seconds between the frames of a reply that has several (a read of several settings).
    reader: a frame reader of the reference client. When given, every byte the panel sends goes
        through it first, as it does in the integration, and the uplink gets what the reader cut out.
    keep: how many frames of a several-frame reply are sent. None: all of them.
    """

    connected = True
    rx_partial = False

    def __init__(self, files: list[bytes] | None = None, zone: int = 0x03, sensitive_leak: bool = False, *, checksum: str = "standard",
                 frame_gap: float = 0.0, reader=None, keep: int | None = None) -> None:  # noqa: ANN001
        self.on_panel_frame = None
        self.on_connection = None
        self.written: list[bytes] = []
        self.sent: list[bytes] = []
        self.last_rx: float | None = None
        self.files = files if files is not None else [JPEG1, JPEG2, WAV]
        self.zone = zone
        self.uid = 0x0E
        self._next_file = 0
        self.sensitive_leak = sensitive_leak
        self.in_download = False
        self.checksum = checksum
        self.frame_gap = frame_gap
        self.reader = reader
        self.keep = keep

    def write(self, data: bytes) -> bool:
        self.written.append(bytes(data))
        asyncio.get_running_loop().call_later(0.01, self._answer, bytes(data))
        return True

    def classes(self) -> list[int]:
        return [f[1] for f in self.written]

    def _emit(self, *frames: bytes) -> None:
        for frame in frames:
            self.sent.append(frame)
            for out in (self.reader.feed(frame) if self.reader is not None else [frame]):
                self.last_rx = asyncio.get_running_loop().time()
                if self.on_panel_frame is not None:
                    self.on_panel_frame(out)

    def _spaced(self, frames: list[bytes]) -> None:
        """A reply of several frames: the first now, each of the others frame_gap after the one before."""
        loop = asyncio.get_running_loop()
        for i, frame in enumerate(frames if self.keep is None else frames[:self.keep]):
            if i == 0 or not self.frame_gap:
                self._emit(frame)
            else:
                loop.call_later(i * self.frame_gap, self._emit, frame)

    def _f(self, body_hex: str) -> bytes:
        return wire.panel_frame(bytes.fromhex(body_hex), self.checksum)

    @property
    def ack(self) -> bytes:
        return wire.panel_frame(b"\x02\x43", self.checksum)  # 0d 02 43 ba 0a, or 0d 02 43 bb 0a

    def _send_file(self) -> None:
        if self._next_file >= len(self.files):
            return
        i = self._next_file
        self._next_file += 1
        data = self.files[i]
        last = i == len(self.files) - 1
        image_id = 0 if data[:4] == b"RIFF" else i + 1
        total = 0xFF if i == 0 else len(self.files)
        self._emit(*f4_file_frames(0x10, image_id, data, zone=self.zone, uid=self.uid, last=last, total=total))

    def _answer(self, f: bytes) -> None:
        cls = f[1]
        form = self.checksum
        if cls == 0xA2:
            self._emit(self.ack, self._f("a5 00 04 00 61 0a 0d 00 00 00 00 43"), self._f("a5 00 02 00 00 00 00 00 00 00 00 43"))
        elif cls == 0xA1:
            self._emit(self.ack, self._f("a5 00 04 00 61 00 00 00 00 00 00 43"))
        elif cls == 0xB0 and f[2] == 0x01:
            asked = wire.b0_asked(f)
            self._emit(self.ack)
            if f[3] == 0x35:
                indexes = [f[i] | f[i + 1] << 8 for i in range(10, 10 + f[9], 2)]  # in the order they were asked for
                if self.sensitive_leak:
                    indexes = [0x0008]
                self._spaced([setting_frame(i, form=form) for i in indexes])
            elif f[3] == 0x42 and asked is not None and asked[0] == "range":
                self._spaced([table_frame(asked[1][0], 0, 4, form=form)])
            elif f[3] == 0x42 and asked is not None:
                self._spaced([table_frame(t, form=form) for t in sorted(asked[1])])
            elif f[3] == 0x17 and asked is not None:
                self._spaced([wire.panel_frame(bytes([0xB0, 0x03, sub, 0x06, 0, 0, 0, 0, 0, 0, 0x43]), form) for sub in sorted(asked[1])])
            else:
                self._emit(wire.panel_frame(bytes([0xB0, 0x03, f[3], 0x06, 0, 0, 0, 0, 0, 0, 0x43]), form))
        elif cls == 0xB0:
            self._emit(self.ack)
        elif cls == 0x09:
            self.in_download = True
            self._emit(self._f("3c fd 0a 00 00 3f 08 01 00 00 00"))
        elif cls == 0x3E:
            self._emit(wire.panel_frame(bytes([0x3F]) + f[2:5] + b"\x02", form))
        elif cls == 0x0F:
            self.in_download = False
            self._emit(wire.panel_frame(b"\x02", form))
        elif cls == 0xAD and f[2] == 0x0B:
            self._emit(self.ack)
            self._next_file = 0
            asyncio.get_running_loop().call_later(0.05, self._send_file)
        elif cls == 0xF4 and f[2] == 0x07:
            self._emit(wire.panel_frame(b"\x02", form))
        elif cls == 0xF4 and f[2] == 0x10:
            asyncio.get_running_loop().call_later(0.02, self._send_file)
