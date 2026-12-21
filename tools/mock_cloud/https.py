# Mirrors in part the reference tree's pl31 uplink and its test fakes.
"""The HTTPS channel: a TLS listener that serves the keep-alive poll and the camera file upload.

Requests are parsed strictly against what the reference client sends
(keepalive.py and film.py at the oracle tag). Replies follow what the real
service is known or believed to send. behaviours.py has one row per rule.
"""
from __future__ import annotations

import asyncio
import base64
import binascii
import contextlib
import hashlib
import json
import os
import re
import socket
import ssl
import subprocess
import time
from dataclasses import dataclass, field
from typing import TYPE_CHECKING

from .net import close_writer, open_stream, reset_socket, reset_writer

if TYPE_CHECKING:
    from .server import MockCloud

UPDATE_PATH = "/scripts/update.php"
FILM_PATH = "/scripts/pir_film.php"
RSA_KX_CIPHERS = "AES128-GCM-SHA256:AES256-GCM-SHA384:AES128-SHA256:AES256-SHA256:AES128-SHA:AES256-SHA"
ECDHE_CIPHERS = "ECDHE+AESGCM:ECDHE+CHACHA20"
# The TLS 1.2 order of the probed profile. The probe of the real service recorded the first of these for a
# client that offered ECDHE with AES-GCM or AES-CBC and no ChaCha20 (the TLS probe of 17 Dec 2026).
# What it would pick from the rest was not seen: they follow in the library's own order.
PROBED_SUITE = "ECDHE-RSA-AES128-GCM-SHA256"
PROBED_CIPHERS = PROBED_SUITE + ":ECDHE+AESGCM:ECDHE+CHACHA20:ECDHE+AES"
LEGACY_REPLY = b"status =4&ka_time =5&request_for_connection =SCM&allow =0&"
FILM_NAMES = ("version", "serial", "camera", "cameraTrigger", "film", "file", "index", "frameNum", "frameRate",
              "fileType", "filmType", "filesCount", "data")
FILM_FIXED = {"version": "0", "cameraTrigger": "0", "film": "0", "file": "0", "frameNum": "0", "frameRate": "0", "filmType": "live"}
REPLY_OK = "0 OK"
REPLY_FORMAT = "1 Invalid format"
REPLY_STORE = "4 Couldn't store data"
REPLY_PANEL = "6 Panel not known"  # the digit is what a client acts on; the words are the mock's own
_NUM = re.compile(r"0|[1-9][0-9]*")
_HEX6 = re.compile(r"[0-9A-Fa-f]{6}")


# ---------------------------------------------------------------- certificates and TLS

_CHAIN_CONFIG = """[req]
distinguished_name = dn
prompt = no
[dn]
CN = mock-cloud.invalid
[v3_root]
basicConstraints = critical,CA:TRUE
keyUsage = critical,keyCertSign,cRLSign
subjectKeyIdentifier = hash
[v3_inter]
basicConstraints = critical,CA:TRUE,pathlen:0
keyUsage = critical,keyCertSign,cRLSign
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
[v3_leaf]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature,keyEncipherment
extendedKeyUsage = serverAuth
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
"""


def _openssl(*args: str) -> None:
    subprocess.run(["openssl", *args], check=True, capture_output=True, timeout=120)  # noqa: S603, S607


def _sha256_of_pem(path: str) -> str:
    with open(path, encoding="ascii") as fh:
        return hashlib.sha256(ssl.PEM_cert_to_DER_cert(fh.read())).hexdigest()


# The sizes, in bytes of DER, of the two certificates the real service sent when it was probed: its
# own, then the intermediate. The mock's two are padded to the same sizes, because the size of this
# message is what a small client has to find room for.
PROBED_DER = {"leaf": 2247, "inter": 1228}


def _der_len(path: str) -> int:
    with open(path, encoding="ascii") as fh:
        return len(ssl.PEM_cert_to_DER_cert(fh.read()))


def _sign_to_size(folder: str, base: str, section: str, want: int, out: str, *args: str) -> None:
    """Sign a certificate whose DER is `want` bytes long, by way of a comment extension of the right length.

    The comment is filler and says so. The first signing has none and shows how much is missing. The
    next ones close in on the size, since the length of the filler moves its own length fields.
    """
    pad = -1
    for _ in range(6):
        filler = "" if pad < 0 else "nsComment = " + ("mock-filler-" * (pad // 12 + 1))[:pad] + "\n"
        config = os.path.join(folder, f"sized-{section}.cnf")
        with open(config, "w", encoding="ascii") as fh:
            fh.write(base.replace(f"[{section}]\n", f"[{section}]\n{filler}", 1))
        _openssl("x509", "-req", *args, "-extfile", config, "-extensions", section, "-out", out)
        short = want - _der_len(out)
        if short == 0 or (pad < 0 and short < 32):
            return  # the size is met, or the certificate is as large as asked with no filler at all
        pad = max(1, short - 30) if pad < 0 else max(1, pad + short)


def make_chains(folder: str, names: tuple[str, ...]) -> dict[str, str]:
    """Two throwaway chains, each a root, an intermediate and an RSA 4096 server certificate.

    This is the shape the real service showed when it was probed (the TLS probe of 17 Dec 2026):
    the server sends two certificates, its own and the intermediate, 2,247 and 1,228 bytes of DER, and
    a client verifies them against one root. The first chain is the one served. The second has the
    same names under a root of its own, for a client that pins the first root and must refuse the other.
    The two signing keys of a chain are deleted as soon as it is signed. The server's own key is
    deleted when the listener has loaded it (drop_private_keys).
    """
    alt = ",".join(("IP:" if re.fullmatch(r"[0-9.]+", n) else "DNS:") + n for n in names)
    base = _CHAIN_CONFIG + (f"subjectAltName = {alt}\n" if alt else "")
    config = os.path.join(folder, "chain.cnf")
    with open(config, "w", encoding="ascii") as fh:
        fh.write(base)
    out: dict[str, str] = {}
    for stem, label, serial in (("cert", "a", 0x1000), ("second", "b", 0x2000)):
        f = {part: os.path.join(folder, f"{stem}-{part}.pem") for part in
             ("root", "root-key", "inter", "inter-key", "inter-csr", "leaf", "leaf-key", "leaf-csr")}
        chain = os.path.join(folder, f"{stem}.pem")
        try:
            _openssl("req", "-x509", "-config", config, "-extensions", "v3_root", "-nodes", "-newkey", "rsa:2048", "-days", "2",
                     "-subj", f"/CN=mock-cloud-root-{label}.invalid", "-keyout", f["root-key"], "-out", f["root"])
            _openssl("req", "-new", "-config", config, "-nodes", "-newkey", "rsa:2048",
                     "-subj", f"/CN=mock-cloud-intermediate-{label}.invalid", "-keyout", f["inter-key"], "-out", f["inter-csr"])
            _sign_to_size(folder, base, "v3_inter", PROBED_DER["inter"], f["inter"], "-in", f["inter-csr"], "-CA", f["root"],
                          "-CAkey", f["root-key"], "-set_serial", str(serial + 1), "-days", "2")
            _openssl("req", "-new", "-config", config, "-nodes", "-newkey", "rsa:4096",
                     "-subj", f"/CN={names[0] if names else 'mock-cloud-cert.invalid'}", "-keyout", f["leaf-key"], "-out", f["leaf-csr"])
            _sign_to_size(folder, base, "v3_leaf", PROBED_DER["leaf"], f["leaf"], "-in", f["leaf-csr"], "-CA", f["inter"],
                          "-CAkey", f["inter-key"], "-set_serial", str(serial + 2), "-days", "2")
        finally:
            for part in ("root-key", "inter-key"):  # the two signing keys have done their work
                with contextlib.suppress(OSError):
                    os.remove(f[part])
        with open(chain, "w", encoding="ascii") as fh:      # what the server sends: its own certificate, then the intermediate
            for part in ("leaf", "inter"):
                with open(f[part], encoding="ascii") as src:
                    fh.write(src.read())
        os.chmod(f["leaf-key"], 0o600)
        out[stem], out[stem + "_key"], out[stem + "_sha256"] = chain, f["leaf-key"], _sha256_of_pem(f["leaf"])
        out[stem + "_root"], out[stem + "_root_sha256"] = f["root"], _sha256_of_pem(f["root"])
        out[stem + "_der"] = f"{_der_len(f['leaf'])}+{_der_len(f['inter'])}"
    out["root"], out["root_sha256"] = out["cert_root"], out["cert_root_sha256"]
    return out


def make_certificates(folder: str, kind: str, names: tuple[str, ...]) -> dict[str, str]:
    """Two throwaway self-signed certificates made with the system openssl: the one served, and a second one.

    With kind "chain" each of the two is a chain under its own root instead (see make_chains).
    Keys stay in the run's temp folder and are deleted at stop. Nothing is written to the repo.
    """
    if kind == "chain":
        return make_chains(folder, names)
    out: dict[str, str] = {}
    for stem in ("cert", "second"):
        key, crt = os.path.join(folder, f"{stem}-key.pem"), os.path.join(folder, f"{stem}.pem")
        cmd = ["openssl", "req", "-x509", "-nodes", "-days", "2", "-subj", f"/CN=mock-cloud-{stem}.invalid", "-keyout", key, "-out", crt]
        cmd += ["-newkey", "rsa:2048"] if kind == "rsa" else ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1"]
        if names and stem == "cert":
            alt = ",".join(("IP:" if re.fullmatch(r"[0-9.]+", n) else "DNS:") + n for n in names)
            cmd += ["-addext", f"subjectAltName={alt}"]
        subprocess.run(cmd, check=True, capture_output=True, timeout=60)  # noqa: S603
        os.chmod(key, 0o600)
        with open(crt, encoding="ascii") as fh:
            der = ssl.PEM_cert_to_DER_cert(fh.read())
        out[stem], out[stem + "_key"], out[stem + "_sha256"] = crt, key, hashlib.sha256(der).hexdigest()
    # A self-signed certificate is its own root: a client that wants to verify is given the certificate itself.
    out["root"], out["root_sha256"] = out["cert"], out["cert_sha256"]
    return out


def drop_private_keys(folder: str) -> None:
    """Delete every private key in the run's temp folder. The listener has them in memory by then."""
    with contextlib.suppress(OSError):
        for name in os.listdir(folder):
            if name.endswith("-key.pem"):
                with contextlib.suppress(OSError):
                    os.remove(os.path.join(folder, name))


def make_context(cert: str, key: str, versions: str, kx: str, sni_log: dict[int, str], curves: str = "any",
                 order: str = "library") -> ssl.SSLContext:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    ctx.options |= ssl.OP_CIPHER_SERVER_PREFERENCE  # the listener's order decides, whatever order the client lists
    if order == "probed":
        ctx.set_ciphers(PROBED_CIPHERS)
    if curves == "p256":
        # The one group this listener will agree a key on, in TLS 1.2 and in TLS 1.3. A client
        # that offers only another curve gets a handshake failure, as the real service gave for P-384.
        ctx.set_ecdh_curve("prime256v1")
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    if versions == "1.2" or kx == "rsa":
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    elif versions == "1.3":
        ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    if kx == "rsa":
        ctx.set_ciphers(RSA_KX_CIPHERS)
    elif kx == "ecdhe":
        ctx.set_ciphers(ECDHE_CIPHERS)

    def on_sni(sslobj, name, _ctx):  # noqa: ANN001
        if name:
            sni_log[id(sslobj)] = name

    ctx.sni_callback = on_sni
    return ctx


CERT_TEXT = {"rsa": "rsa 2048, self-signed", "ecdsa": "ecdsa p-256, self-signed",
             "chain": "rsa 4096, sent with one intermediate, under a root of the mock's own"}


def describe_offer(versions: str, kx: str, cert_kind: str, curves: str = "any", order: str = "library") -> dict[str, str]:
    """What a context with these settings offers, read back from the TLS library."""
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    if order == "probed":
        ctx.set_ciphers(PROBED_CIPHERS)
    if kx == "rsa":
        ctx.set_ciphers(RSA_KX_CIPHERS)
    elif kx == "ecdhe":
        ctx.set_ciphers(ECDHE_CIPHERS)
    names = [c["name"] for c in ctx.get_ciphers()]
    v12 = [n for n in names if not n.startswith("TLS_")]
    v13 = [n for n in names if n.startswith("TLS_")]
    lo, hi = ("1.2", "1.2") if versions == "1.2" or kx == "rsa" else ("1.3", "1.3") if versions == "1.3" else ("1.2", "1.3")
    return {"tls_library": ssl.OPENSSL_VERSION, "min_version": lo, "max_version": hi, "certificate": cert_kind,
            "certificate_detail": CERT_TEXT[cert_kind], "curves": "P-256 only" if curves == "p256" else "library default",
            "tls12_first_choice": v12[0] if v12 and lo == "1.2" else "",
            "tls12_suites": " ".join(v12) if lo == "1.2" else "", "tls13_suites": " ".join(v13) if hi == "1.3" else ""}


# ---------------------------------------------------------------- HTTP

class HttpError(Exception):
    def __init__(self, detail: str) -> None:
        super().__init__(detail)
        self.detail = detail


@dataclass
class HttpRequest:
    method: str
    target: str
    headers: list[tuple[str, str]]
    body: bytes
    head: bytes

    def get(self, name: str) -> str | None:
        for k, v in self.headers:
            if k.lower() == name.lower():
                return v
        return None

    @property
    def path(self) -> str:
        return self.target.split("?", 1)[0]


async def read_request(reader: asyncio.StreamReader, idle: float, max_body: int) -> HttpRequest | None:
    """One HTTP/1.1 request, strictly. None when the client closed without sending one."""
    try:
        head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), idle)
    except asyncio.IncompleteReadError as ex:
        if not ex.partial:
            return None
        raise HttpError("connection closed inside the request head") from None
    except asyncio.LimitOverrunError:
        raise HttpError("request head too long") from None
    except (asyncio.TimeoutError, ConnectionError, OSError, ssl.SSLError):
        return None
    try:
        lines = head[:-4].decode("ascii").split("\r\n")
    except UnicodeDecodeError:
        raise HttpError("request head is not ASCII") from None
    m = re.fullmatch(r"([A-Z]+) (\S+) HTTP/1\.1", lines[0])
    if not m:
        raise HttpError("bad request line")
    headers: list[tuple[str, str]] = []
    for line in lines[1:]:
        hm = re.fullmatch(r"([!#-9;-~]+): (\S(?:.*\S)?)", line)
        if not hm:
            raise HttpError("bad header line (want 'Name: value')")
        if any(k.lower() == hm.group(1).lower() for k, _ in headers):
            raise HttpError(f"header {hm.group(1)} given twice")
        headers.append((hm.group(1), hm.group(2)))
    req = HttpRequest(m.group(1), m.group(2), headers, b"", head)
    if req.get("Transfer-Encoding") is not None:
        raise HttpError("request uses a transfer encoding")
    length = req.get("Content-Length")
    if length is not None:
        if not _NUM.fullmatch(length):
            raise HttpError("bad Content-Length")
        if int(length) > max_body:
            raise HttpError("request body too long")
        try:
            req.body = await asyncio.wait_for(reader.readexactly(int(length)), idle)
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionError, OSError):
            raise HttpError("body shorter than Content-Length") from None
    return req


def header_difference(got: list[tuple[str, str]], want: list[tuple[str, str]]) -> str | None:
    """None when the header list is exactly the reference client's, else the first difference."""
    if got == want:
        return None
    got_names, want_names = [k for k, _ in got], [k for k, _ in want]
    for k in want_names:
        if k not in got_names:
            lower = [g for g in got_names if g.lower() == k.lower()]
            return f"header {k} is spelled {lower[0]}" if lower else f"header {k} is missing"
    for k in got_names:
        if k not in want_names:
            return f"header {k} is not sent by the reference client"
    if got_names != want_names:
        return "headers are in another order: " + ", ".join(got_names)
    for (k, v), (_, w) in zip(got, want):
        if v != w:
            return f"header {k} has another value"
    return "headers differ"


@dataclass
class Reply:
    status: int = 200
    ctype: str = "text/html"
    body: bytes = b""
    keep: bool = False
    hold: bool = False  # never answer
    label: str = ""
    sent: object = None  # called with no arguments once the reply has reached the client whole and unchanged


# ---------------------------------------------------------------- captures (pir_film.php state)

@dataclass
class Capture:
    panel: str
    camera: int
    opened: float
    expected: bool = True
    declared: int | None = None
    files: dict[int, tuple[str, int, str]] = field(default_factory=dict)  # index -> (sha256, size, type)
    answered: set[int] = field(default_factory=set)  # indexes whose '0 OK' reached the client whole
    extra: int = 0  # files counted twice (film_repost=store_twice)
    first_post: float = 0.0
    last_post: float = 0.0
    longest_gap: float = 0.0
    posts: int = 0
    state: str = "open"
    done: asyncio.Event = field(default_factory=asyncio.Event)

    @property
    def held(self) -> int:
        """How many files the service believes it holds."""
        return len(self.files) + self.extra


# What FilmStore.post gives back: the reply text, the rules broken as (behaviour key, wire answer, detail),
# and what to call once the reply has reached the client whole (None when there is nothing to remember).
Posted = tuple[str, list[tuple[str, str, str]], "callable | None"]


class FilmStore:
    """Open captures and the count rule."""

    def __init__(self, cloud: "MockCloud") -> None:
        self.cloud = cloud
        self.cfg = cloud.cfg
        self.open: dict[tuple[str, int], Capture] = {}
        self.closed: dict[tuple[str, int], Capture] = {}  # the last finished capture of each camera

    def open_task(self, panel: str, camera: int, expected: bool = True) -> None:
        old = self.open.get((panel, camera))
        if old is not None:
            self._end(old, "a new capture was requested")
        self.closed.pop((panel, camera), None)
        self.open[(panel, camera)] = Capture(panel, camera, time.monotonic(), expected)
        self.cloud.transcript.note("https", "capture_open", panel=panel, camera=camera)

    def cancel_task(self, panel: str, camera: int) -> None:
        cap = self.open.pop((panel, camera), None)
        if cap is not None:
            cap.state = "cancelled"
            cap.done.set()
            self.cloud.transcript.note("https", "capture_cancelled", panel=panel, camera=camera)

    async def wait_done(self, panel: str, camera: int, timeout: float) -> None:
        cap = self.open.get((panel, camera))
        if cap is not None:
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(cap.done.wait(), timeout)

    def _finish(self, cap: Capture, state: str, why: str) -> None:
        self.open.pop((cap.panel, cap.camera), None)
        self.closed[(cap.panel, cap.camera)] = cap
        cap.state = state
        t0 = self.cloud.transcript._t0  # noqa: SLF001
        scale = self.cfg.time_scale or 1.0
        self.cloud.transcript.film(
            panel=cap.panel, camera=cap.camera, state=state, declared=-1 if cap.declared is None else cap.declared,
            stored=cap.held, images=sum(1 for f in cap.files.values() if f[2] == "image"),
            audio=sum(1 for f in cap.files.values() if f[2] == "audio"), posts=cap.posts,
            first_ms=int((cap.first_post - t0) * 1000) if cap.posts else -1,
            last_ms=int((cap.last_post - t0) * 1000) if cap.posts else -1,
            # The longest pause between two posts, in the service's own seconds: over film_burst_gap the upload was streamed.
            longest_gap_s=int(cap.longest_gap / scale), pace="streamed" if cap.longest_gap > self.cfg.s(self.cfg.film_burst_gap) else "burst",
            why=why)
        cap.done.set()

    def _end(self, cap: Capture, why: str) -> None:
        """A capture that will get no more files: apply the short-capture rule."""
        tr = self.cloud.transcript
        if not cap.files:
            if cap.expected:
                tr.finding("film.expected", "https", "none", f"no upload followed the capture request for camera {cap.camera}")
                self._finish(cap, "failed", why)
            else:
                self.cancel_task(cap.panel, cap.camera)
            return
        if cap.declared is not None and cap.held >= cap.declared:
            self._finish(cap, "succeeded", why)
        elif self.cfg.film_short == "accept":
            self._finish(cap, "partial", why)
        else:
            tr.finding("film.short", "https", "capture failed", f"camera {cap.camera}: {cap.held} of {cap.declared} files, then {why}")
            self._finish(cap, "failed", why)

    def _too_old(self, cap: Capture, now: float) -> tuple[str, str] | None:
        """The rule of film_task_life or film_span_max that this capture has run into, if any."""
        cfg = self.cfg
        if cfg.film_task_life and now - cap.opened > cfg.s(cfg.film_task_life):
            return "film.task_life", f"camera {cap.camera}: more than {cfg.film_task_life:g} s since the capture was asked for"
        if cfg.film_span_max and cap.files and now - cap.first_post > cfg.s(cfg.film_span_max):
            return "film.span", f"camera {cap.camera}: more than {cfg.film_span_max:g} s since its first post"
        return None

    def sweep(self, final: bool = False) -> None:
        now = time.monotonic()
        for cap in list(self.open.values()):
            old = self._too_old(cap, now)
            if final:
                self._end(cap, "the run ended")
            elif old is not None and (cap.expected or cap.files):
                # The service gave up on the capture before the client had finished it.
                self.cloud.transcript.finding(old[0], "https", "capture closed", old[1])
                self._finish(cap, "failed", "the service closed the capture")
            elif cap.files and now - cap.last_post > self.cfg.s(self.cfg.film_end_idle):
                self._end(cap, "it went quiet")
            elif not cap.files and cap.expected and now - cap.opened > self.cfg.s(self.cfg.capture_wait):
                self._end(cap, "nothing arrived")

    def _again(self, cap: Capture, camera: int, index: int, live: bool) -> Posted:
        """The same index with the same bytes a second time.

        Two cases look alike on the wire and are not alike. When the first reply never reached
        the client, this is the retry the reference client makes (film.py:269-282), and what the
        real service does with it is not known: film_repost holds the three beliefs. When the
        first reply did reach the client, no retry was due: a client that posts a file the panel
        sent it twice does this, and that is a finding whatever the service would do.
        """
        cfg, tr = self.cfg, self.cloud.transcript
        after_ok = index in cap.answered
        key = "film.repost_after_ok" if after_ok else "film.repost"
        what = (f"camera {camera}: index {index} posted again after the service had answered '0 OK' for it" if after_ok
                else f"camera {camera}: index {index} posted again")
        tr.note("https", "repost", camera=camera, index=index, after_ok=after_ok, mode=cfg.film_repost)
        if cfg.film_repost == "reject" or (cfg.film_repost == "store_twice" and not live):
            return REPLY_STORE, [(key, f"'{REPLY_STORE}'", what)], None
        found = [(key, "accepted", what)] if after_ok else []
        if cfg.film_repost == "store_twice":
            cap.extra += 1  # the service counts one more file: its count is now one ahead of the truth
            if cap.declared is not None and cap.held >= cap.declared:
                self._finish(cap, "succeeded", "declared count reached, one file counted twice")
        return REPLY_OK, found, (lambda: cap.answered.add(index))

    def post(self, panel: str, camera: int, index: int, count: int, ftype: str, data: bytes) -> Posted:
        """Store one file. See Posted for what comes back."""
        self.sweep()
        cfg, tr = self.cfg, self.cloud.transcript
        if panel not in cfg.panels:
            return REPLY_PANEL, [("film.unknown_panel", f"'{REPLY_PANEL}'", "serial is not known to the service")], None
        digest = hashlib.sha256(data).hexdigest()
        cap = self.open.get((panel, camera))
        if cap is None:
            last = self.closed.get((panel, camera))
            if last is not None and last.state == "succeeded" and last.files.get(index, ("",))[0] == digest:
                return self._again(last, camera, index, live=False)  # the last file of a capture, posted again
            return REPLY_STORE, [("film.task", f"'{REPLY_STORE}'", f"no capture is open for camera {camera}")], None
        now = time.monotonic()
        cap.posts += 1
        old = self._too_old(cap, now)
        if old is not None:
            self._finish(cap, "failed", "the service closed the capture")
            return REPLY_STORE, [(old[0], f"'{REPLY_STORE}'", old[1])], None
        pause = now - cap.last_post if cap.files else 0.0
        if cfg.film_gap_max and pause > cfg.s(cfg.film_gap_max):
            self._finish(cap, "failed", "the pause between posts was too long")
            return REPLY_STORE, [("film.gap", f"'{REPLY_STORE}'", f"camera {camera}: more than {cfg.film_gap_max:g} s since the last post")], None
        found: list[tuple[str, str, str]] = []
        cap.longest_gap = max(cap.longest_gap, pause)
        if cfg.film_pace == "burst" and pause > cfg.s(cfg.film_burst_gap):
            # The wire answer does not change: nobody knows that the real service minds. The verdict
            # does, because the one upload seen live was a burst and this one is not.
            found.append(("film.pace", "accepted", f"camera {camera}: {pause / (cfg.time_scale or 1.0):.0f} s since the last post, over "
                                                   f"{cfg.film_burst_gap:g} s: the files are being streamed"))
        if not cap.files:
            cap.first_post = now
        if count == 0:
            cap.files[index], cap.last_post, cap.declared = (digest, len(data), ftype), now, 0
            self._finish(cap, "succeeded", "declared count was zero")
            return REPLY_OK, [*found, ("film.count_zero", "accepted", f"camera {camera}: count 0 closed the capture after one file")], None
        if cap.declared is None:
            cap.declared = count
        elif count != cap.declared:
            if cfg.film_count_change == "reject":
                return REPLY_STORE, [*found, ("film.count_change", f"'{REPLY_STORE}'",
                                               f"camera {camera}: count changed from {cap.declared} to {count}")], None
            tr.note("https", "count_changed", camera=camera, was=cap.declared, now=count)
            cap.declared = count
        if index in cap.files:
            if cap.files[index][0] == digest:
                cap.last_post = now
                text, more, mark = self._again(cap, camera, index, live=True)
                return text, [*found, *more], mark
            return REPLY_STORE, [*found, ("film.count_break", f"'{REPLY_STORE}'", f"camera {camera}: index {index} sent again with other bytes")], None
        if index >= cap.declared:
            return REPLY_STORE, [*found, ("film.count_break", f"'{REPLY_STORE}'",
                                           f"camera {camera}: index {index} is outside a count of {cap.declared}")], None
        if index != len(cap.files):
            if cfg.film_index_gap == "reject":
                return REPLY_STORE, [*found, ("film.count_break", f"'{REPLY_STORE}'",
                                               f"camera {camera}: index {index} out of order, {len(cap.files)} expected")], None
            tr.note("https", "index_gap", camera=camera, index=index, expected=len(cap.files))
        if cfg.film_count_ahead == "reject" and cap.declared > cap.held + 1:
            return REPLY_STORE, [*found, ("film.count_ahead", f"'{REPLY_STORE}'",
                                           f"camera {camera}: count {cap.declared} declared with {cap.held} files held")], None
        twin = next((i for i, held in sorted(cap.files.items()) if held[0] == digest), None)
        if twin is not None:
            # The same bytes as a file already held, under a new index. A client that fills the
            # place of a lost picture with the next one does this. The retry of one index was
            # dealt with above and is not this case.
            if cfg.film_same_bytes == "reject":
                return REPLY_STORE, [*found, ("film.same_bytes", f"'{REPLY_STORE}'",
                                               f"camera {camera}: index {index} has the bytes of index {twin}")], None
            tr.note("https", "same_bytes", camera=camera, index=index, same_as=twin)
        cap.files[index], cap.last_post = (digest, len(data), ftype), now
        if cap.held >= cap.declared and cfg.film_count_ahead != "reject":
            # With count-ahead refused, a client can only send a running count, so the count is
            # reached on every post. The capture then ends when it goes quiet.
            self._finish(cap, "succeeded", "declared count reached")
        return REPLY_OK, found, (lambda: cap.answered.add(index))


def parse_film_body(body: bytes) -> tuple[dict[str, str], bytes] | str:
    """The thirteen fields and the file bytes, or a string saying why the body is malformed."""
    pos, fields = 0, {}
    for name in FILM_NAMES:
        prefix = f"{name}: ".encode("ascii")
        if body[pos:pos + len(prefix)] != prefix:
            return f"line '{name}' is missing or out of order"
        end = body.find(b"\r\n", pos)
        if end < 0:
            return f"line '{name}' has no CRLF"
        try:
            fields[name] = body[pos + len(prefix):end].decode("ascii")
        except UnicodeDecodeError:
            return f"line '{name}' is not ASCII"
        pos = end + 2
    for name in ("camera", "index", "filesCount", "data"):
        if not _NUM.fullmatch(fields[name]):
            return f"'{name}' is not a plain decimal number"
    if not re.fullmatch(r"[0-9A-F]{6}", fields["serial"]):
        return "'serial' is not six upper-case hex digits"
    if fields["fileType"] not in ("image", "audio"):
        return "'fileType' is not image or audio"
    size = int(fields["data"])
    if size == 0:
        return "no file bytes"
    if len(body) - pos != size + 2 or body[-2:] != b"\r\n":
        return "file bytes and the final CRLF do not match the 'data' length"
    return fields, body[pos:pos + size]


# ---------------------------------------------------------------- the listener

class HttpsChannel:
    def __init__(self, cloud: "MockCloud") -> None:
        self.cloud = cloud
        self.cfg = cloud.cfg
        self.tr = cloud.transcript
        self.sni: dict[int, str] = {}
        self.tokens: set[str] = set()
        self.requests = {"update": 0, "film": 0}
        self.ctx: ssl.SSLContext | None = None
        self.second_ctx: ssl.SSLContext | None = None

    def prepare(self, certs: dict[str, str]) -> None:
        self.ctx = make_context(certs["cert"], certs["cert_key"], self.cfg.tls_versions, self.cfg.tls_kx, self.sni, self.cfg.tls_curves,
                                self.cfg.tls_order)
        self.second_ctx = make_context(certs["second"], certs["second_key"], self.cfg.tls_versions, self.cfg.tls_kx, self.sni,
                                       self.cfg.tls_curves, self.cfg.tls_order)

    def _finding(self, key: str, n: int, answer: str, detail: str, tag: str | None = None) -> None:
        self.tr.finding(key, "https", answer, detail, conn=n, tag=tag)

    async def _refused_at_hello(self, sock, ctx: ssl.SSLContext) -> str:  # noqa: ANN001
        """Answer a first message that this listener can agree nothing with as a TLS server does: with an alert.

        The probe of the real service got a handshake failure alert for an offer it would not
        take. The event loop's own TLS drops the connection without sending the alert it has
        ready. So the first message is looked at before the loop gets the socket: it is tried
        against a throwaway copy of the handshake, and when that fails at once, its alert is
        sent and the connection closed in good order. In every other case the socket is handed
        on untouched, the first message still unread. Returns why it was refused, or "".
        """
        loop = asyncio.get_running_loop()
        end = loop.time() + 1.0
        first = b""
        while True:
            try:
                first = sock.recv(16384, socket.MSG_PEEK)
            except (BlockingIOError, InterruptedError):
                first = b""
            except OSError:
                return ""
            if first[:1] not in (b"", b"\x16"):
                return ""  # not a handshake message: the real handshake will say so
            if len(first) >= 5 and len(first) >= 5 + int.from_bytes(first[3:5], "big"):
                break
            if loop.time() >= end:
                return ""
            await asyncio.sleep(0.002)
        size = 5 + int.from_bytes(first[3:5], "big")
        incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
        trial = ctx.wrap_bio(incoming, outgoing, server_side=True)
        incoming.write(first[:size])
        try:
            trial.do_handshake()
        except ssl.SSLWantReadError:
            return ""  # the handshake would go on
        except ssl.SSLError as ex:
            alert = outgoing.read()
            with contextlib.suppress(OSError):
                sock.recv(size)  # take the message off the socket, so that the close is an orderly one
                if alert:
                    await loop.sock_sendall(sock, alert)
                sock.shutdown(socket.SHUT_WR)
            return str(getattr(ex, "reason", None) or type(ex).__name__)
        finally:
            self.sni.pop(id(trial), None)
        return ""

    async def handle(self, sock, n: int) -> None:  # noqa: ANN001
        cfg, tr = self.cfg, self.tr
        tr.count("https_connections")
        fault = self.cloud.fault_for("https", n)
        ctx = self.ctx
        if fault is not None:
            name, arg = fault
            tr.count("faults_applied")
            tr.note("https", "fault", conn=n, fault=name, arg=-1 if arg is None or arg == float("inf") else int(arg * 1000))
            if name == "reset":
                reset_socket(sock)
                return
            if name == "drop":
                await asyncio.sleep(cfg.s(0.05 if arg is None else arg))
                sock.close()
                return
            if name in ("stall", "slow_handshake"):
                if arg is None or arg == float("inf"):
                    loop = asyncio.get_running_loop()
                    with contextlib.suppress(OSError):
                        while await loop.sock_recv(sock, 4096):
                            pass
                    sock.close()
                    return
                await asyncio.sleep(cfg.s(arg))
            if name == "wrong_cert":
                ctx = self.second_ctx
        refused = await self._refused_at_hello(sock, ctx)
        if refused:
            tr.count("tls_failures")
            tr.note("https", "tls_failed", conn=n, why=refused, alert=True)
            with contextlib.suppress(OSError):
                sock.close()
            return
        try:
            reader, writer = await open_stream(sock, ctx, handshake_timeout=max(60.0, cfg.s(cfg.http_idle)), limit=1 << 15)
        except (ssl.SSLError, OSError, asyncio.TimeoutError) as ex:
            if self.cloud.stopping:
                # The mock's own stop cut this handshake short (the runner ended the run while the
                # client was mid hello): not the client's failure, so not counted.
                tr.note("https", "tls_cut_by_stop", conn=n, why=str(getattr(ex, "reason", None) or type(ex).__name__))
                with contextlib.suppress(OSError):
                    sock.close()
                return
            tr.count("tls_failures")
            tr.note("https", "tls_failed", conn=n, why=str(getattr(ex, "reason", None) or type(ex).__name__))
            with contextlib.suppress(OSError):
                sock.close()
            return
        sslobj = writer.get_extra_info("ssl_object")
        sni = self.sni.pop(id(sslobj), "")
        cipher = sslobj.cipher() or ("", "", 0)
        group = sslobj.group() if hasattr(sslobj, "group") else None  # the key exchange group, where the interpreter can say
        tr.note("https", "tls", conn=n, version=sslobj.version() or "", cipher=cipher[0], sni=sni, group=group,
                certificate="second" if ctx is self.second_ctx else "served")
        served = 0
        try:
            while True:
                idle = cfg.s(cfg.http_idle if served == 0 else cfg.film_reuse_idle)
                try:
                    req = await read_request(reader, idle, cfg.max_body)
                except HttpError as ex:
                    self._finding("http.syntax", n, "400", ex.detail)
                    await self._write(writer, n, Reply(400, body=b"bad request", label="400"), None)
                    break
                if req is None:
                    break
                served += 1
                tr.count("https_requests")
                if not await self._serve(req, reader, writer, n, sni):
                    break
        finally:
            await close_writer(writer)
            tr.note("https", "closed", conn=n, requests=served)

    async def _serve(self, req: HttpRequest, reader, writer, n: int, sni: str) -> bool:  # noqa: ANN001
        cfg, tr = self.cfg, self.tr
        # The Host header names the address and port the client dialled. In a host build that is a
        # forwarder in front of this listener, so its port is taken too when the run names it.
        hosts = [f"{name}:{port}" for port in (self.cloud.https_port, *cfg.front_ports) for name in cfg.server_names]
        which = {UPDATE_PATH: "update", FILM_PATH: "film"}.get(req.path)
        meta = {"conn": n, "method": req.method, "path": req.target[:80], "body_len": len(req.body)}
        reply: Reply
        if sni and sni not in cfg.server_names:
            tr.client_sent("https", req.head, **meta)
            self._finding("tls.sni", n, "405", "server name is not the address dialled")
            reply = Reply(405, body=b"not allowed", label="405")
        elif req.get("Host") not in hosts:
            tr.client_sent("https", req.head, **meta)
            self._finding("http.host", n, "405", "Host header is not the address and port dialled")
            reply = Reply(405, body=b"not allowed", label="405")
        elif which is None:
            tr.client_sent("https", req.head, **meta)
            self._finding("http.path", n, "405", "path is not one of the two scripts")
            reply = Reply(405, body=b"not allowed", label="405")
        elif which == "update":
            reply = self._update(req, n, meta, hosts)
        else:
            reply = self._film(req, n, meta, hosts)
        if reply.hold:
            with contextlib.suppress(Exception):
                await asyncio.wait_for(reader.read(1), cfg.s(cfg.http_idle))
            return False
        fault = None
        if which is not None:
            self.requests[which] += 1
            fault = self.cloud.fault_for_request(which, self.requests[which])
        return await self._write(writer, n, reply, fault, reader)

    async def _write(self, writer, n: int, reply: Reply, fault, reader=None) -> bool:  # noqa: ANN001
        cfg, tr = self.cfg, self.tr
        body, status, chunked = reply.body, reply.status, False
        if fault is not None:
            name, arg = fault
            tr.count("faults_applied")
            tr.note("https", "fault", conn=n, fault=name, arg=-1 if arg is None or arg == float("inf") else int(arg * 1000))
            if name == "stall_reply":
                if arg is None or arg == float("inf"):
                    with contextlib.suppress(Exception):
                        await reader.read(1)
                    return False
                await asyncio.sleep(cfg.s(arg))
            elif name == "bad_json":
                body = body[:max(1, len(body) // 2)]
            elif name == "oversize":
                size = int(arg or 200000)
                body = b'{"pad":"' + b"x" * max(size - 10, 0) + b'"}'
            elif name == "status_500":
                status, body = 500, b"error"
            elif name == "chunked":
                chunked = True
        reason = {200: "OK", 400: "Bad Request", 405: "Not Allowed", 500: "Internal Server Error"}.get(status, "OK")
        keep = reply.keep and status == 200
        head = f"HTTP/1.1 {status} {reason}\r\nServer: mock-cloud\r\nContent-Type: {reply.ctype}\r\n"
        if chunked:
            mid = len(body) // 2
            payload = b"".join(f"{len(p):x}\r\n".encode("ascii") + p + b"\r\n" for p in (body[:mid], body[mid:]) if p) + b"0\r\n\r\n"
            head += "Transfer-Encoding: chunked\r\n"
        else:
            payload = body
            head += f"Content-Length: {len(body)}\r\n"
        head += f"Connection: {'keep-alive' if keep else 'close'}\r\n\r\n"
        raw = head.encode("ascii") + payload
        shown = raw if len(raw) <= 1024 else head.encode("ascii")
        if fault is not None and fault[0] == "reset_mid_reply":
            tr.mock_sent("https", raw[:len(raw) // 2], conn=n, status=status, reply=reply.label, cut=True)
            writer.write(raw[:len(raw) // 2])
            with contextlib.suppress(Exception):
                await writer.drain()
            reset_writer(writer)
            return False
        tr.mock_sent("https", shown, conn=n, status=status, reply=reply.label, body_len=len(payload))
        gone = writer.is_closing() or (reader is not None and reader.at_eof())  # the client left before the answer
        try:
            writer.write(raw)
            await writer.drain()
        except (ConnectionError, OSError, ssl.SSLError):
            return False
        changed = fault is not None and fault[0] in ("bad_json", "oversize", "status_500")
        if reply.sent is not None and not gone and not changed and not writer.is_closing():
            reply.sent()
        return keep

    # ------------------------------------------------------------ update.php

    def _update(self, req: HttpRequest, n: int, meta: dict, hosts: list[str]) -> Reply:
        cfg, tr = self.cfg, self.tr
        if req.method != "POST":
            tr.client_sent("https", req.head, **meta)
            self._finding("update.legacy_get", n, "old text reply", f"method {req.method}: this does not count as a keep-alive")
            return Reply(200, "text/html", LEGACY_REPLY, label="legacy")
        if not req.body:
            tr.client_sent("https", req.head, **meta)
            self._finding("update.empty_post", n, "never answered", "POST with no body")
            return Reply(hold=True)
        text = req.body.decode("latin-1")
        masked = re.sub(r'("token":\{"value":")([^"]*)(")', lambda m: m.group(1) + "*" * len(m.group(2)) + m.group(3), text)
        tr.client_sent("https", req.head, **meta, body_hex=masked.encode("latin-1"))
        tr.count("polls")
        want = [("Host", req.get("Host") or hosts[0]), ("Accept", "*/*"), ("Content-Type", "application/x-www-form-urlencoded"),
                ("Content-Length", str(len(req.body))), ("Connection", "close")]
        diff = header_difference(req.headers, want)
        if diff:
            self._finding("update.request", n, "answered", diff)
        try:
            obj = json.loads(req.body.decode("utf-8"))
        except (UnicodeDecodeError, ValueError):
            obj = None
        panel = obj.get("panel_id") if isinstance(obj, dict) else None
        if not isinstance(obj, dict) or not isinstance(panel, str) or not _HEX6.fullmatch(panel):
            tr.count("polls_bad")
            self._finding("update.not_json", n, "'error'", "body is not a JSON object with a six digit hex panel id")
            return Reply(200, "text/html", b"error", label="error")
        token = obj.get("token", {}).get("value") if isinstance(obj.get("token"), dict) else None
        token_ok = False
        if isinstance(token, str):
            with contextlib.suppress(binascii.Error, ValueError):
                token_ok = len(base64.b64decode(token, validate=True)) == 32
        if not token_ok:
            self._finding("update.token", n, "answered", "token is not 32 random bytes in base64")
        elif token in self.tokens:
            self._finding("update.token", n, "answered", "token was used on an earlier poll")
        else:
            self.tokens.add(token)
        model = {"account": cfg.account, "hw_ver": "plink3_1", "iface": "eth0", "panel_id": panel.upper(), "sw_ver": "7.6.94.14",
                 "token": {"value": token if isinstance(token, str) else ""}, "upgrade_status": 21, "var_ver": "uk", "version": 3}
        if req.body != json.dumps(model, separators=(",", ":")).encode("ascii"):
            got = list(obj.keys())
            if got != list(model):
                why = "keys or their order differ: " + ",".join(str(k)[:20] for k in got)
            else:
                bad = [k for k in model if k != "token" and obj.get(k) != model[k]]
                why = ("value differs: " + ",".join(bad)) if bad else "spacing or encoding differs from compact JSON"
            self._finding("update.body", n, "answered", why)
        if panel.upper() not in cfg.panels:
            tr.count("polls_bad")
            if cfg.unknown_panel == "refuse":
                self._finding("update.unknown_panel", n, "'error'", "panel id is not known to the service", tag="ASSUMED")
                return Reply(200, "text/html", b"error", label="error")
            # Answered, as the one instance seen live answered any panel id. It is no poll for the panel of this run.
            self._finding("update.unknown_panel", n, "answered", "panel id is not the one this run is about: the poll does not count")
        else:
            self.cloud.note_poll(panel.upper())
        out: dict = {}
        if cfg.update_cmds == "connect":
            out["cmds"] = [{"name": "connect", "params": {"port": self.cloud.tcp_port if cfg.connect_port == "session" else 5001}}]
        out["ka_time"] = cfg.ka_time
        out["version"] = 3
        return Reply(200, "application/json", json.dumps(out, separators=(",", ":")).encode("ascii"), label="keepalive")

    # ------------------------------------------------------------ pir_film.php

    def _film(self, req: HttpRequest, n: int, meta: dict, hosts: list[str]) -> Reply:
        cfg, tr = self.cfg, self.tr
        tr.count("film_posts")
        if req.method != "POST":
            tr.client_sent("https", req.head, **meta)
            self._finding("film.body", n, f"'{REPLY_FORMAT}'", f"method {req.method}")
            return Reply(200, "text/xml", REPLY_FORMAT.encode("ascii"), label=REPLY_FORMAT)
        connection = req.get("Connection") or ""
        reuse = cfg.film_conn == "reuse" and connection.lower() == "keep-alive"
        want = [("Host", req.get("Host") or hosts[0]), ("User-Agent", "GPRS modem"), ("Accept", "*/*"),
                ("Content-Type", "binary/octet-stream"), ("Content-Length", str(len(req.body))),
                ("Connection", connection if reuse else "close")]
        diff = header_difference(req.headers, want)
        parsed = parse_film_body(req.body)
        if isinstance(parsed, str):
            tr.client_sent("https", req.head, **meta)
            if diff:
                self._finding("film.request", n, "answered", diff)
            self._finding("film.body", n, f"'{REPLY_FORMAT}'", parsed)
            return Reply(200, "text/xml", REPLY_FORMAT.encode("ascii"), keep=reuse, label=REPLY_FORMAT)
        fields, data = parsed
        lines_len = len(req.body) - len(data) - 2
        extra = {"data_hex": data} if cfg.transcript_film_data else {}
        tr.client_sent("https", req.head, **meta, body_head_hex=req.body[:lines_len], data_len=len(data),
                       data_sha256=hashlib.sha256(data).hexdigest(), **extra)
        if diff:
            self._finding("film.request", n, "answered", diff)
        odd = [k for k, v in FILM_FIXED.items() if fields[k] != v]
        if odd:
            self._finding("film.body", n, "answered", "value differs from the reference client: " + ",".join(odd))
        text, broken, mark = self.cloud.films.post(fields["serial"], int(fields["camera"]), int(fields["index"]),
                                                   int(fields["filesCount"]), fields["fileType"], data)
        for key, answer, detail in broken:
            self._finding(key, n, answer, detail)
        return Reply(200, "text/xml", text.encode("ascii"), keep=reuse, label=text, sent=mark)
