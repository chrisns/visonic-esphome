"""The function families: for each, how a call is replayed on the reference and how inputs are gated.

A vector is one flat JSON object. Inputs keep plain key names. Expected outputs start with ``x_``.
A rejection is ``x_ok: false`` with ``x_err`` (the exception class) and sometimes ``x_why`` (a short
code of ours). Python message text is never exported: it can echo its input.

Every family has:
    replay   flat inputs -> flat expected outputs, by calling the reference
    gate     for inputs recorded from the reference tests: scrub them, or drop them with a rule
    doc      the key list that docs/design/vector-format.md is generated from

Bytes are lower-case hex. A list is one string with ``,`` between items. A missing key means None.

Written fresh for this repo. Every expected output is what the reference Python tree returns at
the oracle tag.
"""
from __future__ import annotations

import asyncio
import datetime
import json
import re
from dataclasses import dataclass, field
from typing import Callable

import fixture
import oracle

oracle.setup_imports()
codec = oracle.mod("pl31.codec")
dc09 = oracle.mod("pl31.dc09")
film = oracle.mod("pl31.film")
keepalive = oracle.mod("pl31.keepalive")
session = oracle.mod("pl31.session")
arbiter = oracle.mod("pl31.arbiter")
frames = oracle.mod("panel_config.frames")
smap_mod = oracle.mod("panel_config.settings_map")
engine_mod = oracle.mod("panel_config.engine")
transport = oracle.mod("panel_config.transport")

UTC = datetime.timezone.utc


def B(text: str) -> bytes:
    return bytes.fromhex(text)


def L(text: str) -> list[bytes]:
    return [bytes.fromhex(part) for part in text.split(",")] if text else []


def J(items) -> str:
    return ",".join(bytes(i).hex() for i in items)


def N(items) -> str:
    return ",".join(str(int(i)) for i in items)


def rejected(err: BaseException, why: str = "") -> dict:
    out = {"x_ok": False, "x_err": type(err).__name__}
    if why:
        out["x_why"] = why
    return out


@dataclass
class Family:
    name: str
    module: str  # prefix of the vector ids
    reflects: str  # Python module and function names, nothing else
    replay: Callable[[dict], dict]
    doc: str  # "inputs | outputs | notes" in plain words, for the format document
    gate: Callable | None = None  # None: inputs hold no bytes, nothing to scrub
    recorded: bool = True  # False: inputs come from the generator only
    order: int = 0


FAMILIES: dict[str, Family] = {}


def family(name: str, module: str, reflects: str, doc: str, gate=None, recorded: bool = True):
    def wrap(fn):
        FAMILIES[name] = Family(name, module, reflects, fn, doc, gate, recorded, len(FAMILIES) + 1)
        return fn

    return wrap


# ---------------------------------------------------------------------------------------------
# gates. Each takes (scrubber, inputs) and returns (inputs or None, rule). They only ever see
# inputs recorded from the reference tests. Generator inputs do not pass through a gate; the proof
# in export.py still reads every byte of them.


class Drop(Exception):
    def __init__(self, rule: str) -> None:
        super().__init__(rule)
        self.rule = rule


def _cache(scrubber) -> dict:
    if not hasattr(scrubber, "vector_cache"):
        scrubber.vector_cache = {}
    return scrubber.vector_cache


def _frame(scrubber, hexed: str) -> str:
    cache = _cache(scrubber)
    if hexed not in cache:
        verdict = scrubber.uart(B(hexed), "vector", count=False)
        cache[hexed] = (verdict.out.hex() if verdict.kept else None, verdict.rule)
    out, rule = cache[hexed]
    if out is None:
        raise Drop(rule)
    return out


def g_frames(*keys: str):
    """Each key is one whole UART frame."""

    def gate(scrubber, inputs):
        return {**inputs, **{k: _frame(scrubber, inputs[k]) for k in keys if k in inputs}}

    return gate


def g_body(key: str = "body"):
    """The key is a frame without its 0d, checksum and 0a. Judged as the frame it would make."""

    def gate(scrubber, inputs):
        body = B(inputs[key])
        if not body:
            raise Drop("not-a-frame")
        whole = _frame(scrubber, codec.build_panel_frame(body).hex())
        return {**inputs, key: whole[2:-4]}

    return gate


def g_stream(key: str = "chunks"):
    """Chunks fed to a frame reader. Every byte must sit inside a frame the rules pass."""

    def gate(scrubber, inputs):
        import scrub  # noqa: PLC0415

        chunks = inputs[key].split(",") if inputs[key] else []
        sizes = [None if c == "R" else len(c) // 2 for c in chunks]
        stream = b"".join(B(c) for c in chunks if c != "R")
        cache = _cache(scrubber)
        if ("stream", stream) not in cache:  # the tests feed one stream in hundreds of chunkings
            try:
                clean_parts, pos = [], 0
                while pos < len(stream):
                    found = scrub.carve(stream, pos)
                    if found is None:
                        raise Drop("bytes-outside-a-valid-frame")
                    clean_parts.append(_frame(scrubber, found.hex()))
                    pos += len(found)
                cache[("stream", stream)] = (bytes.fromhex("".join(clean_parts)), "")
            except Drop as drop:
                cache[("stream", stream)] = (None, drop.rule)
        clean, rule = cache[("stream", stream)]
        if clean is None:
            raise Drop(rule)
        out, pos = [], 0
        for size in sizes:
            if size is None:
                out.append("R")
            else:
                out.append(clean[pos : pos + size].hex())
                pos += size
        return {**inputs, key: ",".join(out)}

    return gate


def g_built(build: Callable[[dict], bytes], *also: str):
    """Inputs that are not a frame yet: judged by the frame the reference builds from them."""

    def gate(scrubber, inputs):
        try:
            made = build(inputs)
        except Exception as err:  # noqa: BLE001 - a rejected call leaves bytes nobody can vouch for
            raise Drop("bytes-not-verifiable") from err
        _frame(scrubber, made.hex())
        return g_frames(*also)(scrubber, inputs) if also else inputs

    return gate


def g_cloud(key: str = "raw"):
    def gate(scrubber, inputs):
        verdict = scrubber.cloud(B(inputs[key]), "vector", count=False)
        if not verdict.kept:
            raise Drop(verdict.rule)
        return {**inputs, key: verdict.out.hex()}

    return gate


def g_drop(rule: str):
    def gate(scrubber, inputs):
        raise Drop(rule)

    return gate


# ---------------------------------------------------------------------------------------------
# pl31.codec


@family("codec_crc16", "codec", "pl31.codec.crc16_arc", "data: bytes | x_crc: int, the 16-bit CRC of the cloud framing",
        gate=g_drop("bytes-not-verifiable"))
def _crc16(i):
    return {"x_crc": codec.crc16_arc(B(i["data"]))}


@family("codec_checksum", "codec", "pl31.codec.panel_checksum, panel_checksum_alt, build_panel_frame",
        "body: the bytes between 0d and the checksum | x_cs: the checksum the firmware sends. x_alt: the second form, "
        "accepted on receive only. x_frame: 0d, body, x_cs, 0a", gate=g_body())
def _checksum(i):
    body = B(i["body"])
    return {"x_cs": codec.panel_checksum(body), "x_alt": codec.panel_checksum_alt(body), "x_frame": codec.build_panel_frame(body).hex()}


@family("codec_frame_valid", "codec", "pl31.codec.panel_frame_valid",
        "frame: bytes. tolerant: bool | x_valid: bool. Tolerant accepts the second form and one above or below the first",
        gate=g_frames("frame"))
def _frame_valid(i):
    return {"x_valid": codec.panel_frame_valid(B(i["frame"]), i["tolerant"])}


@family("codec_redact", "codec", "pl31.codec.redact_panel",
        "payload: bytes | x_text: the text that may go to a log. Classes not known to be free of codes show two bytes and a count",
        gate=g_frames("payload"))
def _redact_panel(i):
    return {"x_text": codec.redact_panel(B(i["payload"]))}


@family("codec_mask_id", "codec", "pl31.codec.mask_panel_id", "panel_id: text, missing means none | x_text", recorded=False)
def _mask_id(i):
    return {"x_text": codec.mask_panel_id(i.get("panel_id"))}


@family("codec_next_id", "codec", "pl31.codec.next_msg_id", "msg_id: int | x_next: int")
def _next_id(i):
    return {"x_next": codec.next_msg_id(i["msg_id"])}


@family("codec_id_ahead", "codec", "pl31.codec.msg_id_ahead", "a, b: int | x_ahead: bool, a is after b on the circle of ids")
def _id_ahead(i):
    return {"x_ahead": codec.msg_id_ahead(i["a"], i["b"])}


_PARSE_WHY = (("bad delimiters", "delimiters"), ("bad header", "header"), ("LEN", "len"), ("CRC", "crc"), ("no type", "no_type"),
              ("unterminated type", "type_unterminated"), ("no '['", "no_bracket"), ("bad msg id", "msg_id"),
              ("VIS frame without", "vis_unclosed"))


def _parse_why(err: BaseException) -> str:
    text = str(err)
    return next((code for prefix, code in _PARSE_WHY if text.startswith(prefix)), "other")


def _build_cloud(i):
    return codec.build_frame(i["type"], i["msg_id"], i["account"], i["panel_id"], B(i["payload"]), i.get("receiver"))


def _gate_cloud_build(scrubber, inputs):
    if not re.fullmatch(r"[A-Z*-]{1,10}", inputs.get("type", "")):
        raise Drop("cloud-type-not-allowed")
    clean = {**inputs, "account": fixture.ACCOUNT, "panel_id": fixture.PANEL_ID, "payload": _frame(scrubber, inputs["payload"])}
    clean.pop("receiver", None)
    return clean


@family("codec_cloud_build", "codec", "pl31.codec.build_frame",
        "type: text. msg_id: int. account, panel_id: text. payload: bytes. receiver: text, missing means none | "
        "x_ok. x_frame: the whole cloud frame with its CRC and length", gate=_gate_cloud_build)
def _cloud_build(i):
    try:
        return {"x_ok": True, "x_frame": _build_cloud(i).hex()}
    except ValueError as err:
        return rejected(err)


@family("codec_cloud_parse", "codec", "pl31.codec.parse_frame",
        "raw: bytes | x_ok. x_type, x_header: text. x_msg_id: int. x_account, x_panel_id: text, missing means none. "
        "x_payload, x_trailer: bytes. x_cmd: the class byte of the payload, missing when it has none. "
        "On rejection x_why is one of delimiters, header, len, crc, no_type, type_unterminated, no_bracket, msg_id, vis_unclosed",
        gate=g_cloud())
def _cloud_parse(i):
    try:
        f = codec.parse_frame(B(i["raw"]))
    except codec.Pl31Error as err:
        return rejected(err, _parse_why(err))
    out = {"x_ok": True, "x_type": f.type, "x_msg_id": f.msg_id, "x_header": f.header, "x_payload": f.payload.hex(), "x_trailer": f.trailer.hex()}
    if f.account is not None:
        out["x_account"] = f.account
    if f.panel_id is not None:
        out["x_panel_id"] = f.panel_id
    if f.panel_cmd is not None:
        out["x_cmd"] = f.panel_cmd
    return out


def _feed_all(reader, chunks: str, clock=None, times: list[int] | None = None):
    """Feed chunks in order. A chunk written R is a reset call. Returns frames and per-feed counts."""
    out, counts = [], []
    for n, chunk in enumerate(chunks.split(",") if chunks else []):
        if clock is not None:
            clock[0] = times[n] / 1000.0
        if chunk == "R":
            reader.reset()
            counts.append(0)
            continue
        got = reader.feed(B(chunk))
        counts.append(len(got))
        out.extend(got)
    return out, counts


_READER_DOC = ("chunks: list of byte chunks in feed order, the item R is a call to reset | x_frames: list of frames in the "
               "order they came out. x_counts: list, frames returned by each feed (0 for a reset). x_dropped: int, bytes "
               "thrown away so far. x_pending: int, bytes still buffered at the end")


@family("codec_cloud_reader", "codec", "pl31.codec.Pl31Reassembler.feed, reset",
        "max_buffer: int. " + _READER_DOC, gate=g_drop("bytes-not-verifiable"))
def _cloud_reader(i):
    reader = codec.Pl31Reassembler(i["max_buffer"])
    got, counts = _feed_all(reader, i["chunks"])
    return {"x_frames": J(f.raw for f in got), "x_counts": N(counts), "x_dropped": reader.dropped, "x_pending": len(reader._buf)}


@family("codec_panel_reader", "codec", "pl31.codec.PanelFrameReassembler.feed, reset",
        "max_gap_ms: int, -1 for no stale rule. max_size: int. t_ms: list, the monotonic time of each item of chunks in "
        "milliseconds. " + _READER_DOC + ". Stale rule: at a feed, when bytes are buffered and the time since the "
        "previous feed is max_gap_ms or more, the buffer is thrown away first and counted in x_dropped. This reader "
        "follows the length table and takes four checksum forms",
        gate=g_stream())
def _panel_reader(i):
    clock = [0.0]
    gap = None if i["max_gap_ms"] < 0 else i["max_gap_ms"] / 1000.0
    reader = codec.PanelFrameReassembler(max_gap=gap, max_size=i["max_size"], clock=lambda: clock[0])
    got, counts = _feed_all(reader, i["chunks"], clock, [int(t) for t in i["t_ms"].split(",")] if i["t_ms"] else [])
    return {"x_frames": J(got), "x_counts": N(counts), "x_dropped": reader.dropped, "x_pending": len(reader._buf)}


@family("codec_length_table", "codec", "pl31.codec.PANEL_LENGTHS, PANEL_F4_LENGTHS",
        "cls: int, the class byte. sub: int, the sub-type of class f4, else -1 | x_known: bool. x_length: int, 0 means "
        "the frame ends at the first 0a. x_varpos: int, index of the byte that adds to the length, 0 for none. "
        "x_flexible: int. x_check: bool, the checksum is checked", recorded=False)
def _length_table(i):
    table, key = (codec.PANEL_F4_LENGTHS, i["sub"]) if i["cls"] == 0xF4 else (codec.PANEL_LENGTHS, i["cls"])
    spec = table.get(key)
    if spec is None:
        return {"x_known": False}
    return {"x_known": True, "x_length": spec.length, "x_varpos": spec.varlenbytepos, "x_flexible": spec.flexible, "x_check": spec.check}


def _cipher(i):
    return dc09.AesCbc(B(i["k"]))


@family("codec_cloud_seal", "codec", "pl31.codec.build_encrypted_frame",
        "type, account, panel_id: text. msg_id: int. payload: bytes. k: bytes, the AES key. timestamp: text of 20 characters. rand_start: "
        "int, the random source yields bytes counting up from it. upper: bool. receiver: text, missing means none | "
        "x_ok. x_frame", recorded=False)
def _cloud_seal(i):
    try:
        raw = codec.build_encrypted_frame(i["type"], i["msg_id"], i["account"], i["panel_id"], B(i["payload"]), _cipher(i),
                                          i["timestamp"].encode("ascii"), i.get("receiver"), fixture.counter_stream(i["rand_start"]), i["upper"])
    except ValueError as err:
        return rejected(err)
    return {"x_ok": True, "x_frame": raw.hex()}


@family("codec_cloud_unseal", "codec", "pl31.codec.parse_frame, decrypt_frame",
        "raw: bytes. k: bytes, the AES key | x_ok. x_type: text without the star. x_payload: bytes. x_trailer: bytes, the timestamp. "
        "x_err is Pl31Error when the frame does not parse and Dc09Error when it does not decrypt", recorded=False)
def _cloud_unseal(i):
    try:
        clear = codec.decrypt_frame(codec.parse_frame(B(i["raw"])), _cipher(i))
    except (codec.Pl31Error, dc09.Dc09Error) as err:
        return rejected(err)
    return {"x_ok": True, "x_type": clear.type, "x_payload": clear.payload.hex(), "x_trailer": clear.trailer.hex()}


# ---------------------------------------------------------------------------------------------
# pl31.dc09 (generator inputs only: recorded keys and times cannot be vouched for)


@family("dc09_key", "dc09", "pl31.dc09.key_error, parse_key",
        "text: the key as typed | x_reason: empty when usable, else missing, not hex or wrong length. x_ok. x_key: bytes", recorded=False)
def _key(i):
    reason = dc09.key_error(i["text"])
    try:
        return {"x_reason": reason or "", "x_ok": True, "x_key": dc09.parse_key(i["text"]).hex()}
    except ValueError as err:
        return {"x_reason": reason or "", **rejected(err)}


@family("dc09_timestamp_format", "dc09", "pl31.dc09.format_timestamp", "epoch_s: int, seconds since 1970 UTC | x_text", recorded=False)
def _ts_format(i):
    return {"x_text": dc09.format_timestamp(datetime.datetime.fromtimestamp(i["epoch_s"], UTC)).decode("ascii")}


@family("dc09_timestamp_parse", "dc09", "pl31.dc09.parse_timestamp", "text | x_ok: false means none. x_epoch_s: int", recorded=False)
def _ts_parse(i):
    got = dc09.parse_timestamp(i["text"])
    return {"x_ok": False} if got is None else {"x_ok": True, "x_epoch_s": int(got.timestamp())}


@family("dc09_skew", "dc09", "pl31.dc09.skew_ok", "stamp_s, now_s: int, seconds | x_ok: bool, the stamp is inside the window", recorded=False)
def _skew(i):
    at = lambda s: datetime.datetime.fromtimestamp(s, UTC)  # noqa: E731
    return {"x_ok": dc09.skew_ok(at(i["stamp_s"]), at(i["now_s"]))}


@family("dc09_pad", "dc09", "pl31.dc09.pad_length, make_pad",
        "region_len: int, bytes from the bar onwards. rand_start: int | x_pad_len: int. x_pad: bytes, the first x_pad_len "
        "bytes of the random stream that are not a bar or a square bracket", recorded=False)
def _pad(i):
    n = dc09.pad_length(i["region_len"])
    return {"x_pad_len": n, "x_pad": dc09.make_pad(n, fixture.counter_stream(i["rand_start"])).hex()}


@family("dc09_aes", "dc09", "pl31.dc09.AesCbc.encrypt, decrypt",
        "k: bytes, the AES key. plain: bytes | x_ok. x_cipher: bytes, AES-CBC with a zero vector. decrypt(x_cipher) is plain. Rejected "
        "when plain is not whole blocks or the key has a wrong length", recorded=False)
def _aes(i):
    try:
        cipher = _cipher(i)
        out = cipher.encrypt(B(i["plain"]))
        assert cipher.decrypt(out) == B(i["plain"])
    except ValueError as err:
        return rejected(err)
    return {"x_ok": True, "x_cipher": out.hex()}


@family("dc09_seal", "dc09", "pl31.dc09.seal",
        "k: bytes, the AES key. data: bytes. timestamp: text. rand_start: int. upper: bool | x_ok. x_text: the hex text that follows the "
        "opening bracket", recorded=False)
def _seal(i):
    try:
        text = dc09.seal(_cipher(i), B(i["data"]), i["timestamp"].encode("ascii"), fixture.counter_stream(i["rand_start"]), i["upper"])
    except ValueError as err:
        return rejected(err)
    return {"x_ok": True, "x_text": text.decode("ascii")}


@family("dc09_unseal", "dc09", "pl31.dc09.unseal", "k: bytes, the AES key. text: the hex text | x_ok. x_data: bytes. x_stamp: text", recorded=False)
def _unseal(i):
    try:
        data, stamp = dc09.unseal(_cipher(i), i["text"].encode("latin-1"))
    except dc09.Dc09Error as err:
        return rejected(err)
    return {"x_ok": True, "x_data": data.hex(), "x_stamp": stamp.decode("ascii")}


# ---------------------------------------------------------------------------------------------
# pl31.arbiter and pl31.session: the cloud gates

def _classify_why(reason: str) -> str:
    if reason == "not a panel frame":
        return "not_frame"
    if reason.startswith("class "):
        return "class"
    for tail, code in ((" is not allowed", "kind"), (" checksum", "checksum"), (" does not read as one panel frame", "not_single")):
        if reason.endswith(tail):
            return code
    return "length" if " bytes, expected " in reason else "other"


@family("arb_classify", "arb", "pl31.arbiter.classify_cloud_payload",
        "payload: bytes, what the cloud asks to be written | x_allowed: bool. x_kind: read, arm, write or download. "
        "x_label: text. When refused, x_why is not_frame, class, kind, length, checksum or not_single",
        gate=g_frames("payload"))
def _classify(i):
    kind, text = arbiter.classify_cloud_payload(B(i["payload"]))
    return {"x_allowed": False, "x_why": _classify_why(text)} if kind is None else {"x_allowed": True, "x_kind": kind, "x_label": text}


@family("arb_single", "arb", "pl31.arbiter.is_single_frame", "payload: bytes | x_single: bool, the reader sees exactly this one frame",
        gate=g_frames("payload"))
def _single(i):
    return {"x_single": arbiter.is_single_frame(B(i["payload"]))}


@family("arb_request_items", "arb", "pl31.arbiter.b0_request_items",
        "request: bytes | x_shape: none, indexes, tables, subs or range. x_items: list of ints in rising order. For "
        "range it is table, first, last", gate=g_frames("request"))
def _request_items(i):
    got = arbiter.b0_request_items(B(i["request"]))
    if got is None:
        return {"x_shape": "none"}
    return {"x_shape": got[0], "x_items": N(got[1] if got[0] == "range" else sorted(got[1]))}


@family("arb_reply_records", "arb", "pl31.arbiter.b0_reply_records",
        "frame: bytes | x_ok: false means none. x_n: int. x_records: list of record payloads", gate=g_frames("frame"))
def _reply_records(i):
    got = arbiter.b0_reply_records(B(i["frame"]))
    return {"x_ok": False} if got is None else {"x_ok": True, "x_n": len(got), "x_records": J(got)}


@family("arb_is_reply", "arb", "pl31.arbiter.is_reply",
        "request, frame: bytes | x_reply: bool, the panel frame may go to the cloud as the answer. This holds the "
        "sensitive-setting filter", gate=g_frames("request", "frame"))
def _is_reply(i):
    return {"x_reply": arbiter.is_reply(B(i["request"]), B(i["frame"]))}


@family("arb_image_acks", "arb", "pl31.arbiter.f4_image_acks", "zone_bcd, uid, image_id: int | x_first, x_second: the two acknowledgement frames")
def _image_acks(i):
    first, second = arbiter.f4_image_acks(i["zone_bcd"], i["uid"], i["image_id"])
    return {"x_first": first.hex(), "x_second": second.hex()}


@family("arb_canonical_ack", "arb", "pl31.arbiter.Uplink.on_panel_frame",
        "ack: bytes, a class 02 frame from the panel while one cloud request (a status poll) is in flight | x_relayed: "
        "bytes, the payload of the acknowledgement sent to the cloud, empty when none was sent", recorded=False)
def _canonical_ack(i):
    class Cloud:
        auto_ack, connected, on_cloud_request, on_disconnected = True, True, None, None

        def __init__(self):
            self.sent = []

        def set_paused(self, *_a, **_k):
            return None

        def send_bba(self, _payload):
            return True

        def send_ack(self, _msg_id, payload):
            self.sent.append(bytes(payload))

    class Panel:
        connected, on_panel_frame = True, None

        def write(self, _data):
            return True

    async def run():
        cloud, panel = Cloud(), Panel()
        arbiter.Uplink(cloud, panel, ack_wait=30.0, window=30.0)
        cloud.on_cloud_request(codec.build_panel_frame(B("a200003f0000000000000043")), 7)
        await asyncio.sleep(0)
        panel.on_panel_frame(B(i["ack"]))
        return cloud.sent

    sent = asyncio.run(run())
    return {"x_relayed": sent[0].hex() if sent else ""}


@family("arb_class_sets", "arb", "pl31.arbiter.DEFAULT_NEVER_FORWARD, DOWNLOAD_TYPES, NO_HOST_ACK, DOWNLOAD_REQUESTS, NO_REPLY_REQUESTS",
        "cls: int | x_never_forward, x_download_type, x_no_host_ack, x_download_request, x_no_reply_request: bool", recorded=False)
def _class_sets(i):
    c = i["cls"]
    return {"x_never_forward": c in arbiter.DEFAULT_NEVER_FORWARD, "x_download_type": c in arbiter.DOWNLOAD_TYPES,
            "x_no_host_ack": c in arbiter.NO_HOST_ACK, "x_download_request": c in arbiter.DOWNLOAD_REQUESTS,
            "x_no_reply_request": c in arbiter.NO_REPLY_REQUESTS}


@family("arb_sensitive_index", "arb", "pl31.arbiter.SENSITIVE_B0_INDEXES, panel_config.engine.PanelConfigEngine._check_index",
        "index: int | x_cloud_filter: bool, the cloud gate treats the index as code-bearing. x_engine_refuses: bool", recorded=False)
def _sensitive_index(i):
    try:
        engine_mod.PanelConfigEngine._check_index(i["index"], engine_mod.SensitiveRead)
        refuses = False
    except engine_mod.SensitiveRead:
        refuses = True
    return {"x_cloud_filter": i["index"] in arbiter.SENSITIVE_B0_INDEXES, "x_engine_refuses": refuses}


@family("sess_payload", "sess", "pl31.session.synth_ack, is_disconnect",
        "payload: bytes | x_ack: the acknowledgement to send for it. x_disconnect: bool", gate=g_frames("payload"))
def _sess_payload(i):
    p = B(i["payload"])
    return {"x_ack": session.synth_ack(p).hex(), "x_disconnect": session.is_disconnect(p)}


def _gate_update_reply(scrubber, inputs):
    verdict = scrubber.update_reply(inputs["text"])
    if not verdict.kept:
        raise Drop(verdict.rule)
    return {**inputs, "text": verdict.out.decode("ascii")}


@family("sess_update_reply", "sess", "pl31.session.parse_update_reply",
        "text | x_n: int. x_pairs: the pairs in order, one per line, as key=value", gate=_gate_update_reply)
def _update_reply(i):
    got = session.parse_update_reply(i["text"])
    return {"x_n": len(got), "x_pairs": "\n".join(f"{k}={v}" for k, v in got.items())}


@family("sess_log_raw", "sess", "pl31.session._mask_raw, _raw_for_log",
        "payload, raw: bytes. panel_id: text | x_masked: raw with the id after the hash masked. x_text: what the log may show", recorded=False)
def _log_raw(i):
    return {"x_masked": session._mask_raw(B(i["raw"]), i.get("panel_id")).hex(),
            "x_text": session._raw_for_log(B(i["payload"]), B(i["raw"]), i.get("panel_id"))}


def _session(i):
    return session.CloudSession(fixture.LOOPBACK_HOST, 1, i.get("panel_id", fixture.PANEL_ID), account=i.get("account", fixture.ACCOUNT),
                                backoff_initial=i.get("initial_ms", 10000) / 1000,
                                backoff_max=i.get("max_ms", 300000) / 1000)


@family("sess_delays", "sess", "pl31.session.CloudSession._backoff_base, _next_backoff",
        "initial_ms, max_ms: int, the configured first and longest backoff. backoff_ms: int, the backoff in force. reason: "
        "text, why the link closed. stable: bool, the link had lasted | x_base_ms: int, the wait before this redial. "
        "x_next_ms: int, the backoff in force after it", recorded=False)
def _delays(i):
    s = _session(i)
    back = i["backoff_ms"] / 1000
    ms = lambda v: round(v * 1000)  # noqa: E731
    return {"x_base_ms": ms(s._backoff_base(back, i["reason"], i["stable"])), "x_next_ms": ms(s._next_backoff(back, i["reason"], i["stable"]))}


# ---------------------------------------------------------------------------------------------
# panel_config.frames


def _try(build, *errors):
    try:
        return {"x_ok": True, "x_frame": build().hex()}
    except (errors or (ValueError,)) as err:
        return rejected(err)


@family("frm_checksum", "frm", "panel_config.frames.checksum", "body: bytes | x_cs: int, the end-around-carry form", gate=g_body())
def _frm_checksum(i):
    return {"x_cs": frames.checksum(B(i["body"]))}


def _b_build(i):
    return frames.build(i["ftype"], B(i["body"]))


@family("frm_build", "frm", "panel_config.frames.build", "ftype: int. body: bytes | x_ok. x_frame", gate=g_built(_b_build))
def _frm_build(i):
    return _try(lambda: _b_build(i))


def _b_build_b0(i):
    return frames.build_b0(i["f1"], i["cmd"], B(i["data"]))


@family("frm_build_b0", "frm", "panel_config.frames.build_b0", "f1, cmd: int. data: bytes | x_ok. x_frame", gate=g_built(_b_build_b0))
def _frm_build_b0(i):
    return _try(lambda: _b_build_b0(i))


@family("frm_read_req", "frm", "panel_config.frames.read_req", "addr, n: int | x_ok. x_frame")
def _read_req(i):
    return _try(lambda: frames.read_req(i["addr"], i["n"]))


@family("frm_write_req", "frm", "panel_config.frames.write_req", "addr: int. data: bytes | x_ok. x_frame", gate=g_drop("panel-memory"))
def _write_req(i):
    return _try(lambda: frames.write_req(i["addr"], B(i["data"])))


@family("frm_index_read", "frm", "panel_config.frames.b0_read_index, index_read_req", "idx: int | x_ok. x_frame")
def _index_read(i):
    assert _try(lambda: frames.b0_read_index(i["idx"])) == _try(lambda: frames.index_read_req(i["idx"]))
    return _try(lambda: frames.index_read_req(i["idx"]))


@family("frm_table_read", "frm", "panel_config.frames.table_read_req", "tbl, first, last: int | x_ok. x_frame")
def _table_read(i):
    return _try(lambda: frames.table_read_req(i["tbl"], i["first"], i["last"]))


_CODE = "dc: bytes, the two-byte download code. "


@family("frm_enrol", "frm", "panel_config.frames.enrol_req", _CODE + "prefix, id4: text of digits. zone: int | x_ok. x_frame", gate=g_drop("b0-write"))
def _enrol(i):
    return _try(lambda: frames.enrol_req(B(i["dc"]), i["prefix"], i["id4"], i["zone"]))


@family("frm_delete", "frm", "panel_config.frames.delete_req", _CODE + "devtype, number: int | x_ok. x_frame", gate=g_drop("b0-write"))
def _delete(i):
    return _try(lambda: frames.delete_req(B(i["dc"]), i["devtype"], i["number"]))


@family("frm_partition", "frm", "panel_config.frames.partition_req", _CODE + "table, number, mask: int | x_ok. x_frame", gate=g_drop("b0-write"))
def _partition(i):
    return _try(lambda: frames.partition_req(B(i["dc"]), i["table"], i["number"], i["mask"]))


@family("frm_index_write", "frm", "panel_config.frames.index_write_req", _CODE + "idx: int. value: bytes | x_ok. x_frame", gate=g_drop("b0-write"))
def _index_write(i):
    return _try(lambda: frames.index_write_req(B(i["dc"]), i["idx"], B(i["value"])))


@family("frm_table_write", "frm", "panel_config.frames.table_write_req", _CODE + "tbl, element: int. value: bytes | x_ok. x_frame", gate=g_drop("b0-write"))
def _table_write(i):
    return _try(lambda: frames.table_write_req(B(i["dc"]), i["tbl"], i["element"], B(i["value"])))


@family("frm_is_valid", "frm", "panel_config.frames.is_valid", "frame: bytes | x_valid: bool, exactly one whole frame", gate=g_frames("frame"))
def _is_valid(i):
    return {"x_valid": frames.is_valid(B(i["frame"]))}


@family("frm_reader", "frm", "panel_config.frames.FrameReader.feed, reset",
        "max_buffer: int. " + _READER_DOC + ". x_ok is present and false only when max_buffer cannot hold the longest "
        "frame, and then there is no other output. This reader follows the type rules, is strict without the 43 byte and "
        "takes two checksum forms with it", gate=g_stream())
def _frm_reader(i):
    try:
        reader = frames.FrameReader(i["max_buffer"])
    except ValueError as err:
        return rejected(err)
    got, counts = _feed_all(reader, i["chunks"])
    return {"x_frames": J(got), "x_counts": N(counts), "x_dropped": reader.dropped, "x_pending": reader.pending}


@family("frm_predicates", "frm", "panel_config.frames.frame_type, is_ack, is_session_ack, is_normal_ack, is_busy",
        "frame: bytes | x_ok: false when there is no type byte. x_type: int. x_ack, x_session_ack, x_normal_ack, x_busy: bool",
        gate=g_frames("frame"))
def _predicates(i):
    f = B(i["frame"])
    out = {"x_ack": frames.is_ack(f), "x_session_ack": frames.is_session_ack(f), "x_normal_ack": frames.is_normal_ack(f), "x_busy": frames.is_busy(f)}
    try:
        return {"x_ok": True, "x_type": frames.frame_type(f), **out}
    except ValueError:
        return {"x_ok": False, **out}


@family("frm_parse_3f", "frm", "panel_config.frames.parse_3f", "frame: bytes | x_ok. x_addr: int. x_data: bytes", gate=g_frames("frame"))
def _parse_3f(i):
    try:
        addr, data = frames.parse_3f(B(i["frame"]))
    except ValueError as err:
        return rejected(err)
    return {"x_ok": True, "x_addr": addr, "x_data": data.hex()}


@family("frm_parse_3c", "frm", "panel_config.frames.parse_3c", "frame: bytes | x_ok. x_panel_type, x_revision: int", gate=g_frames("frame"))
def _parse_3c(i):
    try:
        ptype, rev = frames.parse_3c(B(i["frame"]))
    except ValueError as err:
        return rejected(err)
    return {"x_ok": True, "x_panel_type": ptype, "x_revision": rev}


@family("frm_parse_b0", "frm", "panel_config.frames.parse_b0, b0_records",
        "frame: bytes | x_ok. x_f1, x_cmd: int. x_data: bytes. x_n: int, records in the data. x_records: list, each "
        "written r0:type:sub:payload with the three numbers in decimal", gate=g_frames("frame"))
def _parse_b0(i):
    try:
        f1, cmd, data = frames.parse_b0(B(i["frame"]))
    except ValueError as err:
        return rejected(err)
    recs = frames.b0_records(data)
    return {"x_ok": True, "x_f1": f1, "x_cmd": cmd, "x_data": data.hex(), "x_n": len(recs),
            "x_records": ",".join(f"{a}:{b}:{c}:{bytes(p).hex()}" for a, b, c, p in recs)}


@family("frm_index_reply", "frm", "panel_config.frames.parse_b0_index, parse_index_reply",
        "frame: bytes | x_ok: false means none. x_index, x_dtype: int. x_values: bytes", gate=g_frames("frame"))
def _index_reply(i):
    got = frames.parse_index_reply(B(i["frame"]))
    assert got == frames.parse_b0_index(B(i["frame"]))
    return {"x_ok": False} if got is None else {"x_ok": True, "x_index": got[0], "x_dtype": got[1], "x_values": got[2].hex()}


@family("frm_table_reply", "frm", "panel_config.frames.parse_table_reply",
        "frame: bytes | x_ok: false means none. x_table, x_total, x_bits, x_dtype, x_first, x_count: int. x_values: bytes",
        gate=g_frames("frame"))
def _table_reply(i):
    got = frames.parse_table_reply(B(i["frame"]))
    if got is None:
        return {"x_ok": False}
    return {"x_ok": True, "x_table": got.table, "x_total": got.total, "x_bits": got.bits, "x_dtype": got.dtype,
            "x_first": got.first, "x_count": got.count, "x_values": got.values.hex()}


def _ranges(text: str):
    if text == "none":
        return None
    return [tuple(int(n) for n in part.split("-")) for part in text.split(",")] if text else []


@family("frm_redact", "frm", "panel_config.frames.redact",
        "frame: bytes. ranges: the sensitive address ranges as first-last pairs in decimal, the word none when they are "
        "not known, empty for no range | x_text: spaced hex with ** for each hidden byte", gate=g_frames("frame"))
def _frm_redact(i):
    return {"x_text": frames.redact(B(i["frame"]), _ranges(i["ranges"]))}


@family("xport_auto_ack", "frm", "panel_config.transport.NO_ACK", "cls: int | x_auto_ack: bool, the reader answers this class with an acknowledgement", recorded=False)
def _auto_ack(i):
    return {"x_auto_ack": i["cls"] not in transport.NO_ACK}


# ---------------------------------------------------------------------------------------------
# pl31.film and the HTTP requests


def _gate_f4_body(scrubber, inputs):
    body = B(inputs["body"])
    _frame(scrubber, (b"\x0d" + body + film.f4_crc16(body) + b"\x0a").hex())
    return inputs


@family("film_crc", "film", "pl31.film.f4_crc16", "body: bytes | x_crc: two bytes, low byte first", gate=_gate_f4_body)
def _film_crc(i):
    return {"x_crc": film.f4_crc16(B(i["body"])).hex()}


@family("film_camera", "film", "pl31.film.camera_number", "zone_bcd: int | x_ok. x_camera: int")
def _camera(i):
    try:
        return {"x_ok": True, "x_camera": film.camera_number(i["zone_bcd"])}
    except ValueError as err:
        return rejected(err)


@family("film_body", "film", "pl31.film.film_body",
        "serial, file_type, film_type: text. zone_bcd, index, count: int. data: bytes | x_ok. x_body: the request body",
        gate=g_drop("http-body-never-copied"))
def _film_body(i):
    try:
        return {"x_ok": True, "x_body": film.film_body(i["serial"], i["zone_bcd"], i["index"], i["count"], B(i["data"]), i["file_type"], i["film_type"]).hex()}
    except ValueError as err:
        return rejected(err)


@family("film_assembler", "film", "pl31.film.F4Assembler.feed, FilmFile.file_type",
        "frames: list of image frames in feed order | x_files: int. x_at: list, the 0-based feed that completed each "
        "file. x_meta: list, each zone:uid:image_id:last:total:type in decimal with last as 0 or 1. x_data: list of file contents",
        gate=g_drop("image-data"))
def _assembler(i):
    asm = film.F4Assembler()
    at, meta, data = [], [], []
    for n, frame in enumerate(L(i["frames"])):
        done = asm.feed(frame)
        if done is not None:
            at.append(n)
            meta.append(f"{done.zone_bcd}:{done.uid}:{done.image_id}:{int(done.last)}:{done.total}:{done.file_type}")
            data.append(done.data)
    return {"x_files": len(at), "x_at": N(at), "x_meta": ",".join(meta), "x_data": J(data)}


class _Wire:
    """An in-process stand-in for a TCP connection: records what is written, replays a fixed reply."""

    def __init__(self, reply: bytes) -> None:
        self.sent = bytearray()
        self.reply = reply
        self.opened: list[tuple] = []

    async def open_connection(self, host, port, ssl=None):
        self.opened.append((host, port, ssl is not None))
        reader = asyncio.StreamReader()  # made inside the running loop
        reader.feed_data(self.reply)
        reader.feed_eof()
        return reader, self

    def write(self, data: bytes) -> None:
        self.sent += data

    async def drain(self) -> None:
        return None

    def close(self) -> None:
        return None

    async def wait_closed(self) -> None:
        return None

    def is_closing(self) -> bool:
        return False


def _with_wire(module, reply: bytes, run):
    wire = _Wire(reply)
    real_open, real_ctx = module.asyncio.open_connection, module._unverified_context
    module.asyncio.open_connection = wire.open_connection
    module._unverified_context = lambda: object()
    try:
        return wire, asyncio.run(run(wire))
    finally:
        module.asyncio.open_connection, module._unverified_context = real_open, real_ctx


_HTTP_DOC = ("url: text. reply: bytes, everything the server sends before it closes | x_host: text. x_port: int. x_tls: "
             "bool. x_request: bytes, the whole HTTP request as written to the socket")


@family("film_post", "film", "pl31.film.FilmUploader._post, film_body",
        "panel_id, file_type: text. zone_bcd, index, count: int. data: bytes. " + _HTTP_DOC + ". x_ok. x_reply: text, the "
        "stripped reply body. x_fatal: bool, the reply ends the film. x_stored: bool, the reply is 0 OK", recorded=False)
def _film_post(i):
    async def run(wire):
        up = film.FilmUploader(i["url"], i["panel_id"])
        body = film.film_body(up.panel_id, i["zone_bcd"], i["index"], i["count"], B(i["data"]), i["file_type"], up.film_type)
        try:
            return await up._post(body)
        except Exception as err:  # noqa: BLE001 - the reference catches everything here too
            return err

    wire, got = _with_wire(film, B(i["reply"]), run)
    host, port, tls = wire.opened[0]
    out = {"x_host": host, "x_port": port, "x_tls": tls, "x_request": bytes(wire.sent).hex()}
    if isinstance(got, Exception):
        return {**out, **rejected(got)}
    return {**out, "x_ok": True, "x_reply": got, "x_fatal": got.split(" ", 1)[0] in film.FATAL_REPLIES, "x_stored": got == "0 OK"}


@family("film_upload", "film", "pl31.film.FilmUploader.upload",
        "files: int, files in the capture. replies: the reply text for each post in turn, one per line, the line ! is a "
        "post that failed twice | x_posts: int, files that were posted. x_uploaded, x_failed: int, the counters after", recorded=False)
def _film_upload(i):
    replies = iter(i["replies"].split("\n"))
    posted = []

    async def run():
        up = film.FilmUploader(f"https://{fixture.LOOPBACK_HOST}:8443/scripts/pir_film.php", fixture.PANEL_ID)

        async def fake(body, what):
            posted.append(body)
            text = next(replies)
            return None if text == "!" else text

        up._post_with_retry = fake
        await up.upload(0x05, [("image", fixture.pattern(40, n)) for n in range(i["files"])])
        return up

    up = asyncio.run(run())
    return {"x_posts": len(posted), "x_uploaded": up.uploaded, "x_failed": up.failed}


@family("ka_body", "ka", "pl31.keepalive.build_body", "panel_id: text. rand: bytes, the 32 random bytes | x_body: bytes", recorded=False)
def _ka_body(i):
    real = keepalive.os.urandom
    keepalive.os.urandom = lambda n: B(i["rand"])[:n]
    try:
        return {"x_body": keepalive.build_body(i["panel_id"]).hex()}
    finally:
        keepalive.os.urandom = real


def _ms(seconds: float) -> int:
    return round(seconds * 1000)


@family("ka_poll", "ka", "pl31.keepalive.UpdateKeepAlive.poll_once, _post, next_interval, wants_connect",
        "panel_id: text. rand: bytes, the 32 random bytes. " + _HTTP_DOC + ". x_ok: bool, the poll counts as good. x_interval_ms: int, wait "
        "before the next poll. x_connect: bool, the cloud asks for the session", recorded=False)
def _ka_poll(i):
    async def run(wire):
        ka = keepalive.UpdateKeepAlive(i["url"], i["panel_id"])
        return await ka.poll_once()

    real = keepalive.os.urandom
    keepalive.os.urandom = lambda n: B(i["rand"])[:n]
    try:
        wire, reply = _with_wire(keepalive, B(i["reply"]), run)
    finally:
        keepalive.os.urandom = real
    host, port, tls = wire.opened[0]
    return {"x_host": host, "x_port": port, "x_tls": tls, "x_request": bytes(wire.sent).hex(), "x_ok": reply is not None,
            "x_interval_ms": _ms(keepalive.next_interval(reply)), "x_connect": keepalive.wants_connect(reply)}


@family("ka_interval", "ka", "pl31.keepalive.next_interval, wants_connect",
        "body: text, the JSON reply | x_interval_ms: int. x_connect: bool", gate=g_drop("http-body-never-copied"))
def _ka_interval(i):
    reply = json.loads(i["body"])
    return {"x_interval_ms": _ms(keepalive.next_interval(reply)), "x_connect": keepalive.wants_connect(reply)}


@family("http_reply", "ka", "pl31.keepalive._read_reply",
        "raw: bytes, everything the server sends before it closes | x_ok. x_status: int. x_body: bytes", recorded=False)
def _http_reply(i):
    async def run():
        reader = asyncio.StreamReader()
        reader.feed_data(B(i["raw"]))
        reader.feed_eof()
        return await keepalive._read_reply(reader)

    try:
        status, body = asyncio.run(run())
    except Exception as err:  # noqa: BLE001 - any failure is a failed poll in the reference
        return rejected(err)
    return {"x_ok": True, "x_status": status, "x_body": body.hex()}


# ---------------------------------------------------------------------------------------------
# panel_config.settings_map and the pure parts of panel_config.engine

_pm30: dict = {}


def pm30():
    if not _pm30:
        _pm30["map"] = smap_mod.SettingsMap.for_panel(oracle.MAP_DIR, *oracle.PM30)
        eng = engine_mod.PanelConfigEngine(fixture.LOOPBACK_HOST, 1, map_dir=oracle.MAP_DIR, panel=oracle.PM30)
        eng._map, eng._index = eng._load_maps(*oracle.PM30)
        _pm30["engine"] = eng
    return _pm30["map"], _pm30["engine"]


@family("smap_filename", "smap", "panel_config.settings_map.map_filename", "ptype, rev: int | x_name: text")
def _filename(i):
    return {"x_name": smap_mod.map_filename(i["ptype"], i["rev"])}


@family("smap_setting", "smap", "panel_config.settings_map.SettingsMap.get, Setting.nbytes, end, mask, partial, writable",
        "setting: text, the key of a setting in the PowerMaster-30 map | x_found: bool. x_type: text. x_addr, x_bits, x_bitoff, x_nbytes, "
        "x_end, x_mask: int. x_partial, x_sensitive, x_writable: bool. x_kind: text and x_number: int when the setting "
        "belongs to a device", recorded=False)
def _setting(i):
    s = pm30()[0].get(i["setting"])
    if s is None:
        return {"x_found": False}
    out = {"x_found": True, "x_type": s.type, "x_addr": s.addr, "x_bits": s.bits, "x_bitoff": s.bitoff, "x_nbytes": s.nbytes,
           "x_end": s.end, "x_mask": s.mask, "x_partial": s.partial, "x_sensitive": s.sensitive, "x_writable": s.writable}
    if s.device is not None:
        out.update({"x_kind": s.kind, "x_number": s.number})
    return out


@family("smap_sensitive", "smap", "panel_config.settings_map.SettingsMap.is_sensitive",
        "addr, n: int | x_sensitive: bool, some byte of the area holds a code or another secret", recorded=False)
def _sensitive(i):
    return {"x_sensitive": pm30()[0].is_sensitive(i["addr"], i["n"])}


def _made_setting(i):
    options = {int(n): n for n in i["s_options"].split(",")} if i.get("s_options") else None
    return smap_mod.Setting(key="S", label="", path=(), type=i["s_type"], addr=0, bits=i["s_bits"], bitoff=i["s_bitoff"], options=options,
                            min=i.get("s_min"), max=i.get("s_max"), default=None, show=True, sensitive=False, show_if=(), base="S",
                            device=None, rf_class_addr=None)


_SETTING_DOC = "s_type: text. s_bits, s_bitoff: int. "
_PRIVATE_TYPES = {"CODE": "sensitive-setting-value", "CODE_HEX": "sensitive-setting-value", "PIN": "sensitive-setting-value",
                  "ACCOUNT": "sensitive-setting-value", "PHONE": "sensitive-setting-value", "STRING": "free-text-value",
                  "IP_STRING": "network-setting-value", "RFID": "device-id-value"}


def _gate_setting_value(scrubber, inputs):
    if inputs.get("s_sensitive"):
        raise Drop("sensitive-setting-value")
    if inputs["s_type"] in _PRIVATE_TYPES:
        raise Drop(_PRIVATE_TYPES[inputs["s_type"]])
    return {k: v for k, v in inputs.items() if k != "s_sensitive"}


@family("smap_decode", "smap", "panel_config.settings_map.SettingsMap.decode",
        _SETTING_DOC + "raw: bytes | x_ok. x_kind: int or str. x_int: int or x_str: text", gate=_gate_setting_value)
def _decode(i):
    try:
        got = pm30()[0].decode(_made_setting(i), B(i["raw"]))
    except (ValueError, TypeError, NotImplementedError) as err:
        return rejected(err)
    return {"x_ok": True, "x_kind": "int", "x_int": got} if isinstance(got, int) else {"x_ok": True, "x_kind": "str", "x_str": got}


@family("smap_encode", "smap", "panel_config.settings_map.SettingsMap.encode",
        _SETTING_DOC + "s_min, s_max: int, missing means no limit. s_options: list of allowed numbers, missing means "
        "free. v_kind: int, str or bool, with the value in v_int, v_str or v_bool. current: bytes now in the panel, "
        "missing means not given | x_ok. x_raw: bytes. x_err is ValueError for a bad value and NotImplementedError for "
        "a type that cannot be written", gate=_gate_setting_value)
def _encode(i):
    value = i[{"int": "v_int", "str": "v_str", "bool": "v_bool"}[i["v_kind"]]]
    try:
        raw = pm30()[0].encode(_made_setting(i), value, B(i["current"]) if "current" in i else None)
    except (ValueError, TypeError, NotImplementedError) as err:
        return rejected(err)
    return {"x_ok": True, "x_raw": raw.hex()}


@family("eng_route", "eng", "panel_config.engine.PanelConfigEngine._route, needs_session",
        "setting: text, the key of a setting | x_route: none, scalar or table. x_index, x_element: int. x_needs_session: bool", recorded=False)
def _route(i):
    smap, eng = pm30()
    s = smap.get(i["setting"])
    got = eng._route(s)
    out = {"x_route": "none"} if got is None else {"x_route": got[0], "x_index": got[1], "x_element": got[2]}
    return {**out, "x_needs_session": eng.needs_session(s)}


@family("eng_plan", "eng", "panel_config.engine.PanelConfigEngine._plan",
        "keys: setting keys with a bar between them. merge_gap: int | x_reads: list of raw reads, each address:count in decimal", recorded=False)
def _plan(i):
    smap, eng = pm30()
    return {"x_reads": ",".join(f"{a}:{n}" for a, n in eng._plan([smap.get(k) for k in i["keys"].split("|")], i["merge_gap"]))}


@family("eng_describe", "eng", "panel_config.engine.PanelConfigEngine._describe",
        "kind: text. record: the 10-byte device record | x_present, x_enrolled, x_pre_enrolled: bool. x_rf_class: int. "
        "x_prefix, x_enrol_id: text, missing means none", recorded=False)
def _describe(i):
    got = pm30()[1]._describe(i["kind"], B(i["record"]))
    out = {"x_present": got["present"], "x_enrolled": got["enrolled"], "x_pre_enrolled": got["pre_enrolled"], "x_rf_class": got["rf_class"]}
    if got["class_prefix"] is not None:
        out["x_prefix"] = got["class_prefix"]
    if got["enrol_id"] is not None:
        out["x_enrol_id"] = got["enrol_id"]
    return out


@family("eng_frames", "eng", "panel_config.engine._login_answer, _session_over, _session_over_shared, _why",
        "frame: bytes | x_login_answer, x_session_over, x_session_over_shared: bool. x_why: busy, ignored, blocked, ended or other",
        recorded=False)
def _eng_frames(i):
    f = B(i["frame"])
    text = engine_mod._why(f)
    why = next((code for start, code in (("the panel is busy", "busy"), ("the panel was not", "ignored"), ("the panel blocked", "blocked"),
                                         ("the panel ended", "ended")) if text.startswith(start)), "other")
    return {"x_login_answer": engine_mod._login_answer(f), "x_session_over": engine_mod._session_over(f),
            "x_session_over_shared": engine_mod._session_over_shared(f), "x_why": why}
