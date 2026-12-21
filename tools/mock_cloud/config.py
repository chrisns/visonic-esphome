"""Settings, named profiles and fault rules for the mock cloud."""
from __future__ import annotations

import dataclasses
import math
import re
from dataclasses import dataclass, field

from . import wire

LOOPBACK = "127.0.0.1"
FOREVER = math.inf


def require_loopback(host: str) -> str:
    """The one bind address this tool accepts. Anything else is refused before a socket exists."""
    if host != LOOPBACK:
        raise ValueError(f"mock cloud binds {LOOPBACK} only, not {host!r}")
    return host


# ---------------------------------------------------------------- faults

CONN_FAULTS = {
    "reset": "accept, then reset the connection at once",
    "drop": "accept, read and discard, close without a byte sent (arg: seconds held, default 1)",
    "stall": "accept, then say nothing for arg seconds (inf: until the client leaves), then carry on",
    "reset_mid_reply": "session channel only: send half of the hello acknowledgement, then reset",
    "slow_handshake": "HTTPS only: wait arg seconds before the TLS handshake starts",
    "wrong_cert": "HTTPS only: present the second certificate, not the one the ready line names",
}
REQUEST_FAULTS = {
    "stall_reply": "read the request, wait arg seconds (inf: until the client leaves), then answer",
    "reset_mid_reply": "send half of the reply, then reset",
    "bad_json": "update.php only: a reply that is cut off in the middle of the JSON",
    "oversize": "a reply of arg bytes (default 200000), far over what the client will read",
    "status_500": "status 500 with a short body",
    "chunked": "a valid reply sent with chunked transfer encoding (not a fault: an encoding the client must read)",
}


@dataclass(frozen=True)
class When:
    """Which connections or requests a fault applies to, counted from 1."""

    every: int = 0
    first: int = 0
    last: int = 0  # 0 with first>0 means open-ended when every==0 and first==last==0 -> all

    def hit(self, n: int) -> bool:
        if self.every:
            return n % self.every == 0
        if self.first == 0 and self.last == 0:
            return True
        return self.first <= n <= (self.last or self.first)

    @staticmethod
    def parse(text: str) -> "When":
        text = text.strip()
        if text in ("", "*", "all"):
            return When()
        m = re.fullmatch(r"every(\d+)", text)
        if m:
            return When(every=max(1, int(m.group(1))))
        m = re.fullmatch(r"(\d+)(?:-(\d+))?", text)
        if m:
            return When(first=int(m.group(1)), last=int(m.group(2) or m.group(1)))
        raise ValueError(f"bad fault selector {text!r}: use *, N, N-M or everyN")


@dataclass(frozen=True)
class Fault:
    """One fault rule. Text form: CHANNEL[.PATH]@WHEN=NAME[:ARG]

    CHANNEL is tcp or https. PATH (https only) is update or film and makes it a
    per-request rule counted per path; without PATH the rule is per connection.
    Examples: tcp@1-2=reset   https@*=slow_handshake:5   https.update@every3=stall_reply:15
    """

    channel: str
    name: str
    when: When = When()
    arg: float | None = None
    path: str | None = None

    @staticmethod
    def parse(text: str) -> "Fault":
        m = re.fullmatch(r"(tcp|https)(?:\.(update|film))?@([^=]*)=([a-z_0-9]+)(?::([0-9.]+|inf))?", text.strip())
        if not m:
            raise ValueError(f"bad fault {text!r}: use CHANNEL[.PATH]@WHEN=NAME[:ARG]")
        channel, path, when, name, arg = m.groups()
        table = REQUEST_FAULTS if path else CONN_FAULTS
        if name not in table:
            raise ValueError(f"unknown {'request' if path else 'connection'} fault {name!r}; known: {', '.join(table)}")
        if channel == "tcp" and (path or name in ("slow_handshake", "wrong_cert")):
            raise ValueError(f"fault {name!r} does not apply to the session channel")
        if name == "bad_json" and path != "update":
            raise ValueError("bad_json applies to https.update only")
        return Fault(channel, name, When.parse(when), None if arg is None else float(arg), path)


# ---------------------------------------------------------------- settings

# Script steps. Each maps to one or more requests in script.py.
STEPS = ("status", "probe", "settings", "settings_many", "table", "asklist", "eprom", "code_read", "arm", "disarm", "write", "capture",
         "smuggle", "burst", "mute", "siren")
# What the reference client's default switches do with each gated class (cloud_uplink.py:87-89):
# downloads are passed on, arm and write are not. A read of a code-bearing setting is a read like
# any other to that client: the reply goes up when the service listed the index (arbiter.py:208-224).
# A mute listed by the client (gate G-C25) is refused too: `cloud.allow_mute` is off in the schema.
DEFAULT_EXPECT = {"read": "answer", "download": "answer", "code": "answer", "arm": "refuse", "mute": "refuse", "write": "refuse", "smuggle": "refuse"}
# What a step can be expected to end as. "nodata" is the strict form of "ack": the request is
# acknowledged and no reply frame comes back for it.
EXPECTATIONS = ("answer", "ack", "refuse", "any", "nodata")
# Setting indexes that hold a code, a password or a key (arbiter.py:59-61). A code_read step must ask for one of them.
CODE_INDEXES = wire.CODE_INDEXES
# The fourteen settings the multi-setting read asks for. None of them holds a code.
MANY_INDEXES = (0x24, 0x30, 0x29, 0x2D, 0x3C, 0x3D, 0x3E, 0x00, 0x0E, 0x10, 0x2C, 0x07, 0x5B, 0x5C)

# ---------------------------------------------------------------- what a run must show

# A verdict is not "nothing went wrong". It is "the thing this profile is about was seen, and
# nothing went wrong". Each profile names what must be seen. The verdict prints every line of it.
REQUIREMENTS = {
    "hellos_min": "session links on which the hello was acknowledged",
    "scripts_min": "sessions on which every request of the script got its outcome",
    "idle_reads_min": "status reads answered after the script, on a session that stays up",
    "hangups_min": "hang-ups sent by the service",
    "redials_min": "redials seen inside the redial window",
    "polls_min": "valid keep-alive polls for the panel",
    "poll_gap_max_s": "longest pause between two valid polls, or from the last one to the stop, in real seconds",
    "films_min": "captures the service holds whole",
    "film_gap_min_s": "longest pause between two posts of one capture, in the service's seconds",
    "faults_min": "faults the mock applied",
    "sessions_min": "connections made to the session port",
    "https_connections_min": "connections made to the HTTPS port",
    "tls_failures_min": "TLS handshakes that failed",
    "tls_failures_max": "TLS handshakes that failed",
    "https_requests_max": "requests served over HTTPS",
    "connections_max": "connections made to either port",
}
# Demanded of every run, whatever the profile.
ALWAYS = {
    "findings_max": "rules broken",
    "steps_failed_max": "requests that did not end as expected",
    "films_failed_max": "captures that failed",
    "redial_pending_max": "hang-ups still waiting for their redial when the run was stopped",
}

# The reply asks for a poll every 10 s. A client may stretch that while it posts a capture, and
# the panel goes offline after 240 s. 90 s is the firmware's own bound on the pause.
_POLLS = {"polls_min": 2, "poll_gap_max_s": 90}
# A session is never enough on its own: the panel shows online only while it polls, so every
# profile that asks for a session asks for the keep-alive too, unless its HTTPS port is down.
_SESSION = {"hellos_min": 1, "scripts_min": 1, **_POLLS}
_CYCLE = {"hellos_min": 2, "scripts_min": 2, "hangups_min": 1, "redials_min": 1}
_TLS_OK = {"tls_failures_max": 0}
STRICT_NEEDS = {**_CYCLE, **_POLLS, **_TLS_OK}
_FILM = {**_SESSION, "films_min": 1}
_SHUT_OUT = {"tls_failures_min": 1, "https_requests_max": 0}


@dataclass
class Config:
    profile: str = "strict"
    bind: str = LOOPBACK
    tcp_port: int = 0
    https_port: int = 0
    panels: tuple[str, ...] = ("1A2B3C",)
    account: str = "000000"  # what a client sends
    cloud_account: str = "0"  # what the service sends
    time_scale: float = 1.0  # every duration below is multiplied by this at use

    # session channel, seconds as the real service is seen or believed to behave
    hello_window: float = 60.0
    frame_timeout: float = 5.0  # a partial frame older than this is a length error
    resend_interval: float = 10.0
    resends: int = 2
    reply_window: float = 10.0  # from the acknowledgement to the first reply frame
    reply_tail: float = 2.0  # quiet time that ends a multi-frame reply
    step_gap: float = 0.2
    hangup_after: float | None = 5.0  # None: stay up and poll
    status_poll: float = 30.0
    close_window: float = 5.0
    redial_window: float = 30.0
    max_sessions: int = 0  # 0: no limit; N: connections after the Nth get the hello acknowledged, then nothing
    script_first: tuple[str, ...] = ("status", "probe", "settings", "settings_many", "table", "eprom")
    script_next: tuple[str, ...] = ("status",)
    expect: dict[str, str] = field(default_factory=lambda: dict(DEFAULT_EXPECT))
    # What the run must show for its verdict to be ok (REQUIREMENTS above). A profile sets it.
    require: dict[str, int] = field(default_factory=lambda: dict(STRICT_NEEDS))
    many_indexes: tuple[int, ...] = MANY_INDEXES  # the settings the settings_many step asks for
    capture_zone: int = 3
    capture_wait: float = 120.0  # how long a capture step waits for the upload to finish
    # Codes inside the scripted requests, four hex digits each. The defaults are the fixture
    # values of the repo (docs/design/INDEX.md section 12), which the mock panel holds too.
    user_code: str = "1234"  # in the arm and disarm requests
    download_code: str = "5678"  # in the settings write
    code_index: int = 0x000F  # the code-bearing setting the code_read step asks for (the download code)
    # The B0 00 3E body, in hex, that the client under test lists as a mute (gate G-C25). Empty:
    # it lists none, as the firmware does until a capture shows the real body, so the mute step
    # is judged as a write.
    mute_body: str = ""
    burst: int = 6
    unknown_panel: str = "accept"  # accept: answered as the one instance seen live answered any panel id. refuse: the other belief
    id_skip: str = "refuse"
    unsolicited: str = "refuse"
    bba_checksum: str = "any"  # any: a reply may carry any checksum the panel sends. exact: only the standard one (a what-if)
    fragment: bool = False  # write the mock's own frames in odd pieces
    aes_key: bytes | None = None
    clock_offset: float = 0.0  # seconds added to the mock's clock in the sealed variant

    # HTTPS
    ka_time: int = 10
    update_cmds: str = "connect"  # connect | none
    connect_port: str = "session"  # session | 5001
    offline_after: float = 240.0
    server_names: tuple[str, ...] = ("127.0.0.1", "localhost")
    front_ports: tuple[int, ...] = ()  # ports of a forwarder in front of the HTTPS port: a Host header may name one of them
    http_idle: float = 30.0
    max_body: int = 1 << 20

    # film
    film_tasks: tuple[int, ...] = ()  # camera numbers with a capture open from the start
    film_count_ahead: str = "accept"
    film_count_change: str = "reject"
    film_short: str = "reject"
    film_end_idle: float = 120.0
    film_gap_max: float = 0.0  # 0: no limit
    film_conn: str = "close"
    film_reuse_idle: float = 5.0
    film_same_bytes: str = "accept"  # the same bytes under two indexes of one capture
    film_repost: str = "accept"  # the same index again: accept (stored once), reject (reply 4), store_twice (counted as one more file)
    film_index_gap: str = "reject"  # an index ahead of the next one expected: reject (reply 4) or accept (the gap stays open)
    film_task_life: float = 0.0  # seconds a capture stays open after it was asked for. 0: no limit
    film_span_max: float = 0.0  # seconds from the first post of a capture to its last. 0: no limit
    film_pace: str = "burst"  # burst: a pause over film_burst_gap is a finding (the one upload seen live came in a burst). any: no such rule
    film_burst_gap: float = 30.0

    # TLS
    tls_versions: str = "any"  # any | 1.2 | 1.3
    tls_kx: str = "any"  # any | ecdhe | rsa
    tls_cert: str = "rsa"  # rsa | ecdsa | chain (an RSA 4096 key under an intermediate and a root of the mock's own)
    tls_curves: str = "any"  # any | p256 (a client that offers no P-256 key share cannot connect)
    tls_order: str = "library"  # library | probed (the listener prefers the TLS 1.2 suite the probe of the real service recorded)
    cert_names: tuple[str, ...] = ()  # subjectAltName entries; empty: the certificate names nothing a client dials

    faults: tuple[Fault, ...] = ()
    listen_tcp: bool = True  # False: the port is reserved, then left closed, so a dial is refused
    listen_https: bool = True

    transcript: str | None = None
    verdict: str | None = None
    transcript_film_data: bool = False

    def s(self, seconds: float) -> float:
        """A duration after time scaling."""
        return seconds * self.time_scale

    def check(self) -> None:
        require_loopback(self.bind)
        for name, allowed in (("unknown_panel", ("refuse", "accept")), ("id_skip", ("refuse", "accept")),
                              ("unsolicited", ("refuse", "accept")), ("update_cmds", ("connect", "none")),
                              ("connect_port", ("session", "5001")), ("film_count_ahead", ("accept", "reject")),
                              ("film_count_change", ("reject", "accept")), ("film_short", ("reject", "accept")),
                              ("film_conn", ("close", "reuse")), ("film_same_bytes", ("accept", "reject")),
                              ("film_repost", ("accept", "reject", "store_twice")), ("film_index_gap", ("reject", "accept")),
                              ("film_pace", ("burst", "any")), ("bba_checksum", ("any", "exact")),
                              ("tls_versions", ("any", "1.2", "1.3")), ("tls_kx", ("any", "ecdhe", "rsa")),
                              ("tls_cert", ("rsa", "ecdsa", "chain")), ("tls_curves", ("any", "p256")),
                              ("tls_order", ("library", "probed"))):
            if getattr(self, name) not in allowed:
                raise ValueError(f"{name} must be one of {', '.join(allowed)}")
        for k, v in self.require.items():
            if k not in REQUIREMENTS or isinstance(v, bool) or not isinstance(v, int) or v < 0:
                raise ValueError(f"bad requirement {k}={v!r}; known: {', '.join(REQUIREMENTS)}")
        if not self.many_indexes or any(i in CODE_INDEXES or not 0 <= i <= 0xFFFF for i in self.many_indexes):
            raise ValueError("many_indexes lists setting indexes that hold no code")
        if any(not 0 < p < 65536 for p in self.front_ports):
            raise ValueError("front_ports are port numbers")
        if self.tls_kx == "rsa" and (self.tls_versions == "1.3" or self.tls_cert == "ecdsa"):
            raise ValueError("RSA key exchange needs TLS 1.2 and an RSA certificate")
        if self.tls_kx == "rsa" and self.tls_curves != "any":
            raise ValueError("a curve limit means nothing with RSA key exchange")
        for name in ("user_code", "download_code"):
            if not re.fullmatch(r"[0-9a-fA-F]{4}", getattr(self, name)):
                raise ValueError(f"{name} is four hex digits")
        if self.mute_body:
            if not re.fullmatch(r"([0-9a-fA-F]{2})+", self.mute_body):
                raise ValueError("mute_body is hex bytes")
            if bytes.fromhex(self.mute_body)[2:] == bytes.fromhex("05 ff 08 02 03 00 00 01"):
                raise ValueError("mute_body is the siren trigger's body: that is a write, never a mute")
        if self.code_index not in CODE_INDEXES:
            raise ValueError("code_index must be one of the setting indexes that hold a code")
        for p in self.panels:
            if not re.fullmatch(r"[0-9A-F]{6}", p):
                raise ValueError("panel ids are six upper-case hex digits")
        for step in (*self.script_first, *self.script_next):
            name = step.split(":", 1)[0]
            if name not in STEPS:
                raise ValueError(f"unknown script step {name!r}; known: {', '.join(STEPS)}")
            if ":" in step and step.split(":", 1)[1] not in EXPECTATIONS:
                raise ValueError(f"bad expectation in {step!r}: use {', '.join(EXPECTATIONS)}")
        for k, v in self.expect.items():
            if k not in DEFAULT_EXPECT or v not in EXPECTATIONS:
                raise ValueError(f"bad expectation {k}={v}")
        if not 0 <= self.capture_zone <= 99:
            raise ValueError("capture_zone is 0 to 99")


# ---------------------------------------------------------------- profiles

def _f(*texts: str) -> tuple[Fault, ...]:
    return tuple(Fault.parse(t) for t in texts)


_CAPTURE = {"script_first": ("status", "capture"), "require": _FILM}

PROFILES: dict[str, tuple[str, dict]] = {
    "strict": ("Every rule on. First session runs status, download probe, settings reads (one setting, fourteen settings, two table reads) and an EPROM cycle, then the service hangs up and expects a redial. Later sessions run status only.",
               {"require": STRICT_NEEDS}),
    "stay_up": ("As strict, but the service never hangs up. It reads status every 30 s.",
                {"hangup_after": None, "require": {**_SESSION, "idle_reads_min": 1, **_POLLS, **_TLS_OK}}),
    "full": ("As strict, plus an ask-list, a read of a code-bearing setting, arm, disarm, a settings write, a camera capture and the two-frame probe. Arm and write are expected to be refused unless --expect says otherwise.",
             {"script_first": ("status", "probe", "settings", "settings_many", "table", "asklist", "eprom", "code_read", "arm", "disarm", "write",
                               "smuggle", "capture"),
              "require": {**STRICT_NEEDS, "films_min": 1}}),
    "no_cloud": ("For a run that is not about the cloud. Nothing may connect to either port: one connection fails the run.",
                 {"require": {"connections_max": 0}}),
    "code_read": ("Status, then a read of a code-bearing setting. The reply must carry the setting's data, as the reference client sends it.",
                  {"script_first": ("status", "code_read"), "require": _SESSION}),
    "code_read_nodata": ("The same read, for a client that keeps codes from the service: it must acknowledge the request and send no data for it.",
                         {"script_first": ("status", "code_read"), "expect": {**DEFAULT_EXPECT, "code": "nodata"}, "require": _SESSION}),
    "mute": ("Status, the cloud's mute (B0 00 3E, the stand-in body of the length seen live) and the siren trigger (B0 00 3E, pyvisonic's body). For a client "
             "with cloud.allow_mute on, cloud.allow_write off and the stand-in on its mute list: the mute is acknowledged, the siren trigger is refused (gate G-C25).",
             {"script_first": ("status", "mute", "siren"), "expect": {**DEFAULT_EXPECT, "mute": "ack", "write": "refuse"},
              "mute_body": "1234" + "00" * 14, "require": _SESSION}),
    "capture": ("Status, then a camera capture request. The upload must follow, in the form seen live: one burst, each file once.",
                {**_CAPTURE, "script_next": ("status",)}),
    "hangup_storm": ("Status only, and a hang-up 2 s after every status read, for ever.",
                     {"script_first": ("status",), "hangup_after": 2.0,
                      "require": {"hellos_min": 4, "scripts_min": 4, "hangups_min": 3, "redials_min": 3, **_POLLS}}),
    "burst": ("Status, then six reads back to back, faster than the client may answer.", {"script_first": ("status", "burst"), "require": _SESSION}),
    "fragment": ("As strict, with every frame the mock sends cut into odd pieces.", {"fragment": True, "require": STRICT_NEEDS}),
    "bba_checksum_exact": ("As strict, but a reply whose checksum is not the standard value is refused, as the real service refused such an acknowledgement. Nobody has seen it refuse such a reply.",
                           {"bba_checksum": "exact", "require": STRICT_NEEDS}),
    "unknown_panel_refuse": ("As strict, but a panel id the service does not hold is refused on both channels. The one instance seen live answered any id.",
                             {"unknown_panel": "refuse", "require": STRICT_NEEDS}),
    # session channel faults
    "tcp_refuse": ("The session port is closed: a dial is refused. The mock cannot see such a dial, so the verdict asks only that the keep-alive goes on.",
                   {"listen_tcp": False, "require": {**_POLLS, **_TLS_OK}}),
    "tcp_reset": ("Every session connection is accepted, then reset. The client must keep dialling.",
                  {"faults": _f("tcp@*=reset"), "require": {"sessions_min": 3, "faults_min": 3}}),
    "tcp_drop": ("Every session connection is accepted, read and closed with nothing sent. The client must keep dialling.",
                 {"faults": _f("tcp@*=drop"), "require": {"sessions_min": 3, "faults_min": 3}}),
    "tcp_stall_5": ("Every session connection stalls 5 s before the hello is answered.",
                    {"faults": _f("tcp@*=stall:5"), "require": {**_SESSION, "faults_min": 1}}),
    "tcp_stall_15": ("Every session connection stalls 15 s before the hello is answered.",
                     {"faults": _f("tcp@*=stall:15"), "require": {**_SESSION, "faults_min": 1}}),
    "tcp_stall_forever": ("Session connections are accepted and never answered. The client must give up and dial again.",
                          {"faults": _f("tcp@*=stall:inf"), "require": {"sessions_min": 2, "faults_min": 2}}),
    "tcp_reset_mid_reply": ("Every second session connection is reset half way through the hello acknowledgement. The client must come back.",
                            {"faults": _f("tcp@every2=reset_mid_reply"), "require": {"hellos_min": 2, "scripts_min": 2, "faults_min": 1, **_POLLS}}),
    # HTTPS faults
    "https_refuse": ("The HTTPS port is closed: a dial is refused. The session must carry on without it.",
                     {"listen_https": False, "require": _CYCLE}),
    "https_reset": ("Every HTTPS connection is accepted, then reset. The client must keep trying.",
                    {"faults": _f("https@*=reset"), "require": {"https_connections_min": 3, "faults_min": 3}}),
    "https_drop": ("Every HTTPS connection is accepted and closed before the handshake. The client must keep trying.",
                   {"faults": _f("https@*=drop"), "require": {"https_connections_min": 3, "faults_min": 3}}),
    "tls_slow_5": ("The TLS handshake starts 5 s late on every connection.",
                   {"faults": _f("https@*=slow_handshake:5"), "require": {"faults_min": 1, "polls_min": 1}}),
    "tls_slow_15": ("The TLS handshake starts 15 s late on every connection.",
                    {"faults": _f("https@*=slow_handshake:15"), "require": {"faults_min": 1, "polls_min": 1}}),
    "https_stall_5": ("Every reply is held back 5 s.",
                      {"faults": _f("https.update@*=stall_reply:5", "https.film@*=stall_reply:5"), "require": {"faults_min": 1, "polls_min": 1}}),
    "https_stall_15": ("Every reply is held back 15 s.",
                       {"faults": _f("https.update@*=stall_reply:15", "https.film@*=stall_reply:15"), "require": {"faults_min": 1, "polls_min": 1}}),
    "https_stall_forever": ("Requests are read and never answered. The client must give up and poll again.",
                            {"faults": _f("https.update@*=stall_reply:inf", "https.film@*=stall_reply:inf"),
                             "require": {"faults_min": 2, "polls_min": 2}}),
    "https_reset_mid_reply": ("Every second reply is cut off half way and the connection reset.",
                              {"faults": _f("https.update@every2=reset_mid_reply", "https.film@every2=reset_mid_reply"),
                               "require": {"faults_min": 1, "polls_min": 3}}),
    "https_wrong_cert": ("Every connection is offered the second certificate. A client that pins the first must refuse it: one request served fails the run.",
                         {"faults": _f("https@*=wrong_cert"), "require": _SHUT_OUT}),
    "https_bad_json": ("Every second update.php reply is cut off inside the JSON.",
                       {"faults": _f("https.update@every2=bad_json"), "require": {"faults_min": 1, "polls_min": 3}}),
    "https_oversize": ("Every second reply is 200,000 bytes long.",
                       {"faults": _f("https.update@every2=oversize", "https.film@every2=oversize"), "require": {"faults_min": 1, "polls_min": 3}}),
    "https_500": ("Every second reply is status 500.",
                  {"faults": _f("https.update@every2=status_500", "https.film@every2=status_500"), "require": {"faults_min": 1, "polls_min": 3}}),
    "https_chunked": ("Replies use chunked transfer encoding.",
                      {"faults": _f("https.update@*=chunked", "https.film@*=chunked"), "require": {"faults_min": 2, "polls_min": 2}}),
    # film switches
    "film_streamed": ("Capture profile for a client that posts each file as it completes. ASSUMED: the service takes files spread over the capture. Nobody has seen that.",
                      {**_CAPTURE, "film_pace": "any"}),
    "film_count_ahead_reject": ("Capture profile. A post that declares more files than are stored is refused.",
                                {**_CAPTURE, "film_count_ahead": "reject", "film_count_change": "accept"}),
    "film_count_change_accept": ("Capture profile. The declared count may change between posts.", {**_CAPTURE, "film_count_change": "accept"}),
    "film_short_accept": ("Capture profile. A capture that ends short of its count is kept as it is.", {**_CAPTURE, "film_short": "accept"}),
    "film_reuse": ("Capture profile. One connection may carry several posts.", {**_CAPTURE, "film_conn": "reuse"}),
    "streaming_as_seen": ("The cloud's half of a streamed upload against a panel in the regime seen live, where every file is sent three times about 37 s apart. The mock panel must be put in that regime in the same run. Files may arrive spread over the capture (ASSUMED), a file posted twice is a finding, the capture must be whole, and at least one pause of 60 s must be seen, or the panel was not in that regime.",
                          {**_CAPTURE, "film_pace": "any", "require": {**_FILM, "film_gap_min_s": 60}}),
    "film_gap_10": ("Capture profile for a streamed upload. More than 10 s between two posts ends the capture.",
                    {**_CAPTURE, "film_pace": "any", "film_gap_max": 10.0}),
    "film_span_120": ("Capture profile for a streamed upload. The capture is closed 120 s after its first post.",
                      {**_CAPTURE, "film_pace": "any", "film_span_max": 120.0}),
    "film_task_life_600": ("Capture profile for a streamed upload. The capture is closed 600 s after it was asked for.",
                           {**_CAPTURE, "film_pace": "any", "film_task_life": 600.0}),
    "film_same_bytes_reject": ("Capture profile. A post whose bytes are already stored under another index of the capture is refused.",
                               {**_CAPTURE, "film_same_bytes": "reject"}),
    "film_repost_reject": ("Capture profile. An index posted a second time is refused, so a retry after a lost reply breaks the capture.",
                           {**_CAPTURE, "film_repost": "reject"}),
    "film_repost_twice": ("Capture profile. An index posted a second time is counted as one more file, so the count is reached one file early.",
                          {**_CAPTURE, "film_repost": "store_twice"}),
    "film_index_gap_accept": ("Capture profile. An index may be left out: the files after it are stored, and the capture ends short.",
                              {**_CAPTURE, "film_index_gap": "accept"}),
    # TLS offers
    "tls12_only": ("As strict, TLS 1.2 only.", {"tls_versions": "1.2", "require": STRICT_NEEDS}),
    "tls13_only": ("As strict, TLS 1.3 only.", {"tls_versions": "1.3", "require": STRICT_NEEDS}),
    "tls_rsa_kx_only": ("TLS 1.2 with RSA key exchange only. A client that offers only ECDHE cannot connect, and must not: one request served fails the run.",
                        {"tls_versions": "1.2", "tls_kx": "rsa", "require": _SHUT_OUT}),
    "tls_ecdsa_cert": ("As strict, with an ECDSA P-256 certificate.", {"tls_cert": "ecdsa", "require": STRICT_NEEDS}),
    "tls_probed": ("As strict, with the TLS the real service showed on 17 Dec 2026: an RSA 4096 key, a chain of two certificates under one root, the name localhost in the certificate, no curve but P-256, and ECDHE-RSA-AES128-GCM-SHA256 for a TLS 1.2 client.",
                   {"tls_cert": "chain", "tls_curves": "p256", "tls_order": "probed", "cert_names": ("localhost",), "require": STRICT_NEEDS}),
    "tls_probed_wrong_root": ("As tls_probed, but every connection is offered a chain under a second root. The ready line still names the first root. A client that pins it must refuse: one request served fails the run.",
                              {"tls_cert": "chain", "tls_curves": "p256", "tls_order": "probed", "cert_names": ("localhost",),
                               "faults": _f("https@*=wrong_cert"), "require": _SHUT_OUT}),
}


def profile_needs(name: str) -> dict[str, int]:
    """What the named profile demands, as it is defined."""
    return dict(PROFILES[name][1].get("require", STRICT_NEEDS))


def profile(name: str, **over) -> Config:
    """The settings of a named profile, with overrides."""
    if name not in PROFILES:
        raise ValueError(f"unknown profile {name!r}; known: {', '.join(PROFILES)}")
    values = dict(PROFILES[name][1])
    needs = profile_needs(name)
    if "require" in over:
        # A caller changes single lines of what the profile demands. None takes a line away.
        for k, v in over.pop("require").items():
            if v is None:
                needs.pop(k, None)
            else:
                needs[k] = v
    values.update(over)
    values["require"] = needs
    cfg = dataclasses.replace(Config(profile=name), **values)
    cfg.check()
    return cfg
