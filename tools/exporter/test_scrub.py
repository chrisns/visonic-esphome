"""Unit tests for the scrubber, on synthetic inputs only. No capture file is opened here.

Run through check.py, or directly with the reference interpreter:
    python -B -m pytest -p no:cacheprovider tools/exporter/test_scrub.py

The canary values below are invented. They stand in for a real panel id and a real code so the
tests can prove that neither survives, in any encoding the leak check or the scrubber knows.
"""
from __future__ import annotations

import base64
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import fixture  # noqa: E402
import oracle  # noqa: E402
import scrub  # noqa: E402
import sources  # noqa: E402

codec = oracle.mod("pl31.codec")
film = oracle.mod("pl31.film")
frames = oracle.mod("panel_config.frames")

CANARY_ID = "7E57AB"  # plays the real panel id
CANARY_CODE = bytes.fromhex("9753")  # plays a real user or download code
CANARY_MAC = "7e:57:ab:00:c0:de"  # plays the module's hardware address
CANARY_TEXT = b"WREN COTTAGE ATTIC"  # plays a name the owner typed into the panel
CANARY_DIGITS = bytes.fromhex("0715550123")  # plays a telephone or account number in a setting
CANARY_CLOCK = bytes([57, 58, 23, 31, 12, 26])  # plays the panel's clock: 23:58:57 on 31 December 2026
CANARY_STAMP = b"_23:58:57,12-31-2026"  # the same moment as a cloud frame writes it
CANARY_COUNTS = (822, 649, 149)  # plantings: removed by a rule, rewritten clean, refused by the proof


def pf(text: str) -> bytes:
    return codec.build_panel_frame(bytes.fromhex(text.replace(" ", "")))


def plus1(frame: bytes) -> bytes:
    return frame[:-2] + bytes([(frame[-2] + 1) & 0xFF, 0x0A])


def f4(body: str) -> bytes:
    raw = bytes.fromhex(body.replace(" ", ""))
    return b"\x0d" + raw + film.f4_crc16(raw) + b"\x0a"


A5 = pf("a5 00 04 00 61 0a 0d 00 00 00 00 43")  # status, with 0a and 0d inside its data
A7 = pf("a7 ff 00 00 00 00 00 00 00 00 00 43")
A2 = pf("a2 00 00 08 00 00 00 00 00 00 00 43")
AB03 = pf("ab 03 00 1e 00 31 2e 30 00 00 00 43")
AB0E = pf("ab 0e 00 17 1e 00 00 03 01 05 00 43")
AB0C = pf("ab 0c 00 00 00 00 00 00 00 00 00 43")
AD0B = pf("ad 0b 03 01 ff ff 00 00 00 00 00 43")
ACK4, ACK5 = bytes.fromhex("0d02fd0a"), bytes.fromhex("0d0243ba0a")
LOGIN, EXIT = bytes.fromhex("0d09f60a"), bytes.fromhex("0d0ff00a")
INFO = frames.build(0x3C, bytes.fromhex("fd0a00003f0801000000"))
B0_READ = frames.b0_read_index(0x6B)
F4_07 = f4("f4 07 00 01 04 06 0a 00 00")  # capture number 0a: a first-0A reader cuts this short
F4_10 = f4("f4 10 00 01 04 00 06 0a 00")
F4_01 = f4("f4 01 00 00 00")
F4_05 = b"\x0d" + bytes([0xF4, 0x05, 0x00, 0x10, 8]) + fixture.JPEG_MAGIC + bytes(5) + b"\x00\x00\x0a"
F4_03 = b"\x0d" + bytes([0xF4, 0x03, 0x00, 0x00, 0x15]) + bytes(21) + b"\x00\x00\x0a"


def arm(code: bytes) -> bytes:
    return pf("a1 00 00 05" + code.hex() + "07 00 00 00 00 43")


def login24(code: bytes) -> bytes:
    return pf("24 00 00" + code.hex() + "00 00 00 00 00 00")


def enrol(code: bytes) -> bytes:
    return pf("ab 0a 00 00" + code.hex() + "00 00 00 00 00 43")


def reply35(index: int, value: bytes = b"\x1e") -> bytes:
    payload = bytes([index & 0xFF, index >> 8, 4]) + value
    return frames.build_b0(0x03, 0x35, bytes([0xFF, 0x08, 0xFF, len(payload)]) + payload + b"\x77")


def reply42(table: int) -> bytes:
    payload = bytes([table & 0xFF, table >> 8, 64, 0, 8, 0, 0, 0, 4, 0, 0, 0, 2, 0, 1, 2])
    return frames.build_b0(0x03, 0x42, bytes([0xFF, 0x08, 0x0C, len(payload)]) + payload + b"\x77")


def chunk(size: int, index: int, data: bytes) -> bytes:
    return bytes([0xFF, size, index, len(data)]) + data


def b0(sub: int, *chunks: bytes, kind: int = 0x03) -> bytes:
    """A B0 reply: its chunks and the counter byte that follows them."""
    return frames.build_b0(kind, sub, b"".join(chunks) + b"\x77")


def state24(clock: bytes, size: int = 21) -> bytes:
    """A panel state reply. Its chunk is 8 bytes of flags, 6 of clock, then partition data."""
    data = bytes([6, 0, 0, 0, 2, 0, 0, 0]) + clock + bytes([0x14, 0x06, 0x01, 0x00, 0x85, 0x00, 0x00, 0x00, 0x85, 0, 0, 0, 0x85, 0, 0])[: size - 14]
    return b0(0x24, chunk(0x08, 0xFF, data))


def table42(table: int, values: bytes, dtype: int = 4, first: int = 0) -> bytes:
    head = bytes([table & 0xFF, table >> 8, 64, 0, 8, 0, 0, 0, dtype, 0, first, 0, len(values), 0])
    return b0(0x42, chunk(0x08, 0x0C, head + values))


FLAGS18 = b0(0x18, chunk(0x01, 0x03, bytes([0x05, 0, 0, 0, 0, 0, 0, 0])))  # open or closed, one bit a zone
ASK39 = b0(0x39, chunk(0x08, 0xFF, bytes([0x24, 0x18])))
NOT_NOW = frames.build_b0(0x03, 0x06, bytes([0x0D, 0x35]))


@pytest.fixture
def s() -> scrub.Scrubber:
    return scrub.Scrubber(index_allow=frozenset({0x6B, 0x58}), table_allow=frozenset({0x2D}))


# ---- UART rules -------------------------------------------------------------------------------


@pytest.mark.parametrize("frame", [A5, A7, A2, AB03, AB0E, AD0B, ACK4, ACK5, LOGIN, EXIT, INFO, B0_READ, F4_07, F4_10, F4_01,
                                   bytes.fromhex("0d08f70a"), bytes.fromhex("0d06f90a"), FLAGS18, ASK39, NOT_NOW,
                                   state24(fixture.PANEL_CLOCK)])
def test_allowed_classes_pass_unchanged(s, frame):
    verdict = s.uart(frame, "rx")
    assert verdict.action == scrub.KEEP and verdict.out == frame


def test_both_checksum_forms_are_kept_and_recorded(s):
    assert s.uart(A5).form == "std"
    assert s.uart(plus1(A5)).form == "plus1" and s.uart(plus1(A5)).out == plus1(A5)
    assert s.uart(plus1(ACK5)).form == "plus1"
    assert s.uart(F4_07).form == "f4crc"


@pytest.mark.parametrize(("frame", "rule"), [
    (F4_05, "image-data"),
    (F4_03, "image-data"),
    (f4("f4 15 00 00 00 00 00 00"), "f4-subtype-not-allowed"),
    (frames.build(0x3F, bytes.fromhex("0e0202") + CANARY_CODE), "panel-memory"),
    (frames.write_req(0x20E, CANARY_CODE), "panel-memory"),
    (pf("33 00 00 00 00 00 00 00 00 00 00"), "panel-memory"),
    (frames.index_write_req(CANARY_CODE, 0x6B, b"\x01"), "b0-write"),
    (frames.delete_req(CANARY_CODE, 3, 5), "b0-write"),
    (reply35(0x08, CANARY_CODE), "b0-reply-code-index"),
    (reply35(0x54, CANARY_CODE), "b0-reply-code-index"),
    (reply35(0x99), "b0-35-index-not-reviewed"),
    (reply42(0x36), "b0-42-table-not-reviewed"),
    (frames.build_b0(0x03, 0x35, bytes.fromhex("ff08ff40")), "b0-reply-records-unparsed"),
    (frames.build_b0(0x07, 0x35, b"\x00"), "b0-type-unknown"),
    (pf("e0 00 00 00 00 00 00 00"), "proxy-class"),
    (AB0C, "ab-subtype-not-decoded"),
    (pf("ad 01 00 00 00 00 00 00 00 00 00 43"), "ad-subtype-not-decoded"),
    (pf("aa 97 53 00 00 00 00 00 00 00 00 43"), "class-not-allowed"),
    (A5[:-2] + bytes([(A5[-2] + 2) & 0xFF, 0x0A]), "checksum"),
    (A5[:-3], "not-a-frame"),
    (A5 + A7, "checksum"),
    (b"\x0d\x09" + CANARY_CODE + bytes([codec.panel_checksum(b"\x09" + CANARY_CODE), 0x0A]), "09-with-payload"),
    (F4_07[:6] + b"\x0a", "length"),
    (F4_07[:-3] + b"\x00\x00\x0a", "f4-crc"),
    (frames.read_req(0x20E, 2), "read-area-not-reviewed"),
    (pf("a1 00 01 05 97 53 07 00 00 00 00 43"), "code-layout"),
])
def test_dropped_classes(s, frame, rule):
    verdict = s.uart(frame, "rx")
    assert verdict.action == scrub.DROP and verdict.out is None
    assert verdict.rule == rule


def test_a_second_frame_hidden_behind_a_valid_checksum_is_refused(s):
    body = arm(CANARY_CODE)[1:-2]
    for pad in range(256):
        glued = A2 + bytes([pad]) + b"\x0d" + body + bytes([codec.panel_checksum(body), 0x0A])
        if codec.panel_frame_valid(glued, tolerant=False):
            break
    assert s.uart(glued).rule in ("not-one-frame", "length")
    assert s.cloud(cloud(glued)).action == scrub.DROP


def test_reviewed_settings_replies_pass(s):
    assert s.uart(reply35(0x6B)).kept and s.uart(reply35(0x58)).kept and s.uart(reply42(0x2D)).kept
    two = bytes([0xFF, 0x08, 0xFF, 4, 0x6B, 0, 4, 1, 0xFF, 0x08, 0xFF, 4, 0x08, 0, 1, 0x97, 0x77])
    assert s.uart(frames.build_b0(0x03, 0x35, two)).rule == "b0-reply-code-index"


def test_code_bearing_indexes_can_never_be_allowlisted():
    wide_open = scrub.Scrubber(index_allow=frozenset(range(0x200)), table_allow=frozenset(range(0x200)))
    for index in wide_open.sensitive:
        assert wide_open.uart(reply35(index, CANARY_CODE)).action == scrub.DROP


def test_the_default_allowlist_is_the_reference_index_map():
    indexes, tables = scrub.reviewed_settings()
    real = scrub.Scrubber()
    assert indexes and tables and not (real.index_allow | real.table_allow) & real.sensitive
    assert real.uart(reply35(min(indexes))).kept and real.uart(reply42(min(tables))).kept


@pytest.mark.parametrize(("frame", "rule"), [
    (b0(0x21, chunk(0x08, 0x03, CANARY_TEXT)), "b0-reply-sub-not-allowed"),  # zone names
    (b0(0x2A, chunk(0x50, 0xFF, CANARY_CLOCK + bytes(4))), "b0-reply-sub-not-allowed"),  # event log
    (b0(0x4B, chunk(0x28, 0x03, CANARY_CLOCK[:4] + b"\x01")), "b0-reply-sub-not-allowed"),  # last event of each zone, with its time
    (b0(0x75, chunk(0x08, 0xFF, CANARY_CLOCK + CANARY_DIGITS)), "b0-reply-sub-not-allowed"),  # a log nobody has decoded
    (b0(0x58, chunk(0x68, 0xFF, CANARY_DIGITS + bytes(8))), "b0-reply-sub-not-allowed"),  # device information
    (b0(0x3D, chunk(0x08, 0x03, bytes(range(18, 26)))), "b0-reply-sub-not-allowed"),  # the temperature of each room
    (b0(0x0F, chunk(0x08, 0xFF, bytes(4))), "b0-reply-sub-not-allowed"),  # a panel state nobody has decoded
    (b0(0x64, chunk(0x08, 0xFF, CANARY_DIGITS[:3]), kind=0x02), "b0-reply-sub-not-allowed"),
    (b0(0x18, chunk(0x08, 0x03, CANARY_TEXT)), "b0-reply-shape-not-reviewed"),  # a flags reply must hold bits
    (b0(0x18, chunk(0x01, 0x03, bytes(9))), "b0-reply-shape-not-reviewed"),  # more bits than the panel has zones
    (b0(0x18, *[chunk(0x01, n, bytes(2)) for n in range(9)]), "b0-reply-shape-not-reviewed"),
    (b0(0x39, chunk(0x08, 0xFF, bytes(range(0x18, 0x29)))), "b0-reply-shape-not-reviewed"),  # too long for a list
    (b0(0x39, chunk(0x08, 0xFF, b"WREN")), "b0-reply-shape-not-reviewed"),  # not sub-command numbers
    (b0(0x39, chunk(0x08, 0xFF, bytes([0x24, 0x24]))), "b0-reply-shape-not-reviewed"),
    (b0(0x39, chunk(0x01, 0xFF, bytes(2))), "b0-reply-shape-not-reviewed"),
    (frames.build_b0(0x03, 0x06, bytes([0x0D, 0x35]) + CANARY_DIGITS), "b0-reply-shape-not-reviewed"),
    (state24(CANARY_CLOCK, size=14), "b0-reply-shape-not-reviewed"),
    (b0(0x24, chunk(0x08, 0xFF, bytes(8) + CANARY_CLOCK + bytes(7)), chunk(0x08, 0xFF, CANARY_TEXT)), "b0-reply-shape-not-reviewed"),
    (b0(0x18, chunk(0x01, 0x03, bytes(8)), kind=0x02), "b0-reply-in-parts"),
    (b0(0x42, chunk(0x08, 0x0C, bytes([0x31, 0, 64, 0, 8, 0, 0, 0, 4, 0, 0, 0, 2, 0, 1, 2])), kind=0x02), "b0-reply-in-parts"),
    (frames.build_b0(0x03, 0x18, bytes([0xFF, 0x01, 0x03, 0x09, 0x00])), "b0-reply-records-unparsed"),  # a chunk longer than the frame
])
def test_b0_replies_are_judged_by_sub_command_and_shape(s, frame, rule):
    """Before the allowlist every reply that was not a settings reply passed unread."""
    verdict = s.uart(frame, "rx")
    assert (verdict.action, verdict.rule, verdict.out) == (scrub.DROP, rule, None)
    assert s.cloud(cloud(frame)).rule == "inner:" + rule


@pytest.mark.parametrize("size", sorted(scrub.PANEL_STATE_SIZES))
def test_the_clock_of_a_panel_state_reply_becomes_the_fixture_moment(s, size):
    for variant in (state24(CANARY_CLOCK, size), plus1(state24(CANARY_CLOCK, size))):
        verdict = s.uart(variant, "rx")
        assert (verdict.action, verdict.rule) == (scrub.REWRITE, "clock-field")
        out = verdict.out
        assert len(out) == len(variant) and CANARY_CLOCK not in out and out[17:23] == fixture.PANEL_CLOCK
        assert out[:17] == variant[:17] and out[23:-2] == variant[23:-2]  # nothing else moved
        assert verdict.form == s.uart(variant, count=False).form and s._checksum_form(out) == verdict.form
        again = s.uart(out, "rx")  # the proof reads the output with the same rules: it must pass as it stands
        assert again.action == scrub.KEEP and again.out == out
    assert s.uart(state24(fixture.PANEL_CLOCK, size)).action == scrub.KEEP


def test_settings_pass_as_they_are_only_as_small_numbers(s):
    assert s.uart(reply35(0x6B, b"\x05")).action == scrub.KEEP
    assert s.uart(frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x6B, 0, 3, 0x10, 0x27])) + b"\x77")).action == scrub.KEEP
    text = frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x6B, 0, 6]) + CANARY_TEXT[:4]) + b"\x77")
    assert s.uart(text).rule == "b0-35-shape-not-reviewed"  # on the list as a number, and text here
    assert s.uart(reply35(0x6B, bytes(5))).rule == "b0-35-shape-not-reviewed"


@pytest.mark.parametrize(("index", "dtype", "value", "want"), [
    (0x0D, 6, CANARY_TEXT, fixture.FILL_TEXT + fixture.FILL_TEXT[:2]),  # zone names: text for text
    (0x42, 10, CANARY_TEXT.decode().encode("utf-16-le"), None),  # custom zone names in two-byte characters
    (0x00, 1, CANARY_DIGITS, bytes(5)),  # an account number: zeros, which is the fixture account
    (0x02, 8, CANARY_DIGITS, None),  # the panel's serial number
    (0x11, 1, CANARY_DIGITS, bytes(5)),  # a telephone number
    (0x03, 1, bytes([192, 168, 1, 77]), bytes(4)),  # an address
])
def test_named_settings_are_rewritten_to_the_same_shape(index, dtype, value, want):
    real = scrub.Scrubber()
    frame = frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([index & 0xFF, index >> 8, dtype]) + value) + b"\x77")
    for variant in (frame, plus1(frame)):
        verdict = real.uart(variant, "rx")
        assert (verdict.action, verdict.rule) == (scrub.REWRITE, "setting-value")
        out = verdict.out
        assert len(out) == len(variant) and value not in out and out[:12] == variant[:12]  # the index and the type stay
        assert want is None or out[12 : 12 + len(value)] == want
        assert real.uart(out).action == scrub.KEEP and real.uart(out).out == out
    assert real.cloud(cloud(frame)).kept and value not in real.cloud(cloud(frame)).out


def test_tables_with_one_entry_per_zone_lose_their_values():
    """The reviewer's point: zone types and zone names are numbers, and they are the layout of the house."""
    real = scrub.Scrubber()
    _indexes, tables = scrub.reviewed_settings()
    assert {0x31, 0x32} <= tables
    layout = bytes([7, 7, 1, 12, 5, 5, 3, 9])
    for table in sorted(tables):
        verdict = real.uart(table42(table, layout), "rx")
        assert (verdict.action, verdict.rule) == (scrub.REWRITE, "setting-value")
        assert layout not in verdict.out and verdict.out[23:31] == bytes([0, 1, 2, 3, 0, 1, 2, 3])
        assert verdict.out[:23] == table42(table, layout)[:23] and real.uart(verdict.out).action == scrub.KEEP
    names = real.uart(table42(0x0D, CANARY_TEXT, dtype=6))
    assert names.action == scrub.REWRITE and CANARY_TEXT not in names.out
    assert real.uart(table42(0x99, layout)).rule == "b0-42-table-not-reviewed"
    assert real.uart(table42(0x08, CANARY_CODE)).rule == "b0-reply-code-index"
    short = b0(0x42, chunk(0x08, 0x0C, bytes([0x31, 0, 64, 0, 8, 0])))
    assert real.uart(short).rule == "b0-reply-records-unparsed"


def test_one_record_off_the_list_condemns_the_whole_reply():
    real = scrub.Scrubber()
    good = chunk(0x08, 0xFF, bytes([0x0D, 0, 6]) + CANARY_TEXT)
    other = chunk(0x08, 0xFF, bytes([0x99, 0, 6]) + CANARY_TEXT)
    code = chunk(0x08, 0xFF, bytes([0x0F, 0, 1]) + CANARY_CODE)
    assert real.uart(frames.build_b0(0x03, 0x35, good + other + b"\x77")).rule == "b0-35-index-not-reviewed"
    assert real.uart(frames.build_b0(0x03, 0x35, good + code + b"\x77")).rule == "b0-reply-code-index"
    assert real.uart(frames.build_b0(0x03, 0x35, other + code + b"\x77")).rule == "b0-reply-code-index"
    both = real.uart(frames.build_b0(0x03, 0x35, good + good + b"\x77"))
    assert both.action == scrub.REWRITE and CANARY_TEXT not in both.out


def test_the_generator_lane_still_takes_any_reply(s):
    made = b0(0x21, chunk(0x08, 0x03, b"Front door      "))
    assert s.uart(made, synthetic=True).action == scrub.KEEP and not s.uart(made).kept
    assert s.uart(state24(bytes([1, 2, 3, 4, 5, 6]), 21), synthetic=True).out == state24(bytes([1, 2, 3, 4, 5, 6]), 21)


@pytest.mark.parametrize(("build", "at", "code"), [(arm, 5, fixture.USER_CODE), (login24, 4, fixture.DOWNLOAD_CODE), (enrol, 5, fixture.DOWNLOAD_CODE)])
def test_code_fields_are_rewritten_and_the_checksum_keeps_its_form(s, build, at, code):
    for variant in (build(CANARY_CODE), plus1(build(CANARY_CODE))):
        verdict = s.uart(variant, "tx")
        assert verdict.action == scrub.REWRITE and verdict.rule == "code-field"
        assert verdict.out[at : at + 2] == code and CANARY_CODE not in verdict.out
        assert len(verdict.out) == len(variant) and s.uart(verdict.out).action == scrub.KEEP
        assert verdict.form == ("std" if variant is not plus1(variant) and variant[-2] == build(CANARY_CODE)[-2] else "plus1")
    assert s.uart(build(code)).action == scrub.KEEP


def test_the_init_form_of_ab_0a_has_no_code_and_must_not_gain_one(s):
    init = pf("ab 0a 00 01 00 00 00 00 00 00 00 43")
    assert s.uart(init).out == init
    assert s.uart(pf("ab 0a 00 01 97 53 00 00 00 00 00 43")).rule == "code-layout"


def test_read_requests_only_for_reviewed_areas(s):
    smap = oracle.mod("panel_config.settings_map").SettingsMap.for_panel(oracle.MAP_DIR, *oracle.PM30)
    plain = next(x for x in smap if not x.sensitive and x.type == "BYTE" and not smap.is_sensitive(x.addr, 1))
    secret = next(x for x in smap if x.sensitive)
    assert s.uart(frames.read_req(plain.addr, 1)).kept
    assert s.uart(frames.read_req(secret.addr, secret.nbytes)).rule == "read-area-not-reviewed"
    assert s.uart(frames.read_req(max(0, secret.addr - 1), secret.nbytes + 2)).rule == "read-area-not-reviewed"


def test_the_generator_lane_needs_the_fixture_code_and_no_media_signature(s):
    assert s.uart(frames.index_write_req(fixture.DOWNLOAD_CODE, 0x6B, b"\x01"), synthetic=True).kept
    assert s.uart(frames.index_write_req(CANARY_CODE, 0x6B, b"\x01"), synthetic=True).rule == "synthetic-without-fixture-code"
    assert s.uart(arm(CANARY_CODE), synthetic=True).rule == "synthetic-without-fixture-code"
    assert s.uart(F4_05, synthetic=True).rule == "media-signature"
    clean = b"\x0d" + bytes([0xF4, 0x05, 0x00, 0x10, 8]) + fixture.pattern(8) + b"\x00\x00\x0a"
    assert s.uart(clean, synthetic=True).kept and not s.uart(clean).kept


@pytest.mark.parametrize("cmd", [0x3E, 0x41, 0x47])
def test_the_generator_lane_wants_the_user_code_in_a_write_that_takes_it(s, cmd):
    """Siren, set baud and siren mode carry the user code (py_types_sending.py:94-98), not the download code."""
    def write(code: bytes) -> bytes:
        return frames.build_b0(0x00, cmd, code + bytes([0, 0xFF, 8, 0x0C, 2, 1, 7]))
    assert s.uart(write(fixture.USER_CODE), synthetic=True).kept
    assert s.uart(write(fixture.DOWNLOAD_CODE), synthetic=True).rule == "synthetic-without-fixture-code"
    assert s.uart(write(CANARY_CODE), synthetic=True).rule == "synthetic-without-fixture-code"
    assert s.uart(write(fixture.USER_CODE)).rule == "b0-write"


def test_every_decision_is_counted(s):
    for frame in (A5, A5, F4_05, arm(CANARY_CODE)):
        s.uart(frame, "rx")
    assert s.report.total(kind="uart") == 4
    assert s.report.total(action=scrub.DROP, rule="image-data") == 1
    assert s.report.total(action=scrub.REWRITE) == 1 and s.report.total(label="a5 04", action=scrub.KEEP) == 2
    assert all(set(row) == {"kind", "direction", "label", "action", "rule", "count"} for row in s.report.as_lines())


# ---- cloud rules ------------------------------------------------------------------------------


def cloud(payload: bytes, *, kind="VIS-BBA", msg_id=7, account="123456", pid=CANARY_ID, receiver=None) -> bytes:
    return codec.build_frame(kind, msg_id, account, pid, payload, receiver)


def bare(kind: str, msg_id: int, trailer: bytes = b"", payload: bytes = b"", pid: str = CANARY_ID) -> bytes:
    span = f'"{kind}"{msg_id:04d}L123456#{pid}['.encode() + payload + b"]" + trailer
    return b"\x0a" + f"{codec.crc16_arc(span):04X}{len(span):04X}".encode() + span + b"\x0d"


def test_cloud_frames_are_rebuilt_under_the_fake_id(s):
    for raw in (cloud(A2), cloud(ACK5, kind="VIS-ACK", msg_id=9999), cloud(A5, receiver="77", account="")):
        verdict = s.cloud(raw, "rx")
        back = codec.parse_frame(verdict.out)  # verifies length and CRC
        assert (back.panel_id, back.account, back.header) == (fixture.PANEL_ID, fixture.ACCOUNT, f"L{fixture.ACCOUNT}#{fixture.PANEL_ID}")
        assert back.payload == codec.parse_frame(raw).payload and back.msg_id == codec.parse_frame(raw).msg_id
        assert CANARY_ID.encode() not in verdict.out and b"123456" not in verdict.out and b"R77" not in verdict.out


def test_inner_frame_decides_and_code_fields_inside_are_rewritten(s):
    assert s.cloud(cloud(F4_05)).rule == "inner:image-data"
    assert s.cloud(cloud(frames.build(0x3F, b"\x00\x02\x02" + CANARY_CODE))).rule == "inner:panel-memory"
    assert s.cloud(cloud(b"")).rule == "inner:not-a-frame"
    out = s.cloud(cloud(arm(CANARY_CODE))).out
    assert codec.parse_frame(out).payload == arm(fixture.USER_CODE)
    assert s.report.total(kind="cloud-inner", rule="code-field") == 1


def test_cloud_frames_that_are_refused(s):
    broken = bytearray(cloud(A2))
    broken[20] ^= 1
    assert s.cloud(bytes(broken)).rule == "cloud-length-or-crc"
    assert s.cloud(cloud(A2)[:-3] + b"\x0d").rule == "cloud-length-or-crc"
    cipher = oracle.mod("pl31.dc09").AesCbc(fixture.KEY_128)
    sealed = codec.build_encrypted_frame("VIS-BBA", 1, "0", CANARY_ID, A2, cipher, fixture.TIMESTAMP, rand=fixture.counter_stream())
    assert s.cloud(sealed).rule == "cloud-encrypted"
    assert s.cloud(bare("ADM-CID", 3)).rule == "cloud-type-not-allowed"
    assert s.cloud(bare("DUH", 3, payload=b"x")).rule == "cloud-payload-not-understood"
    assert s.cloud(bare("NAK", 0, trailer=b"_not a time stamp")).rule == "cloud-trailer-unknown"


def test_bare_types_are_rebuilt_and_their_time_is_rebased(s):
    out = s.cloud(bare("NAK", 0, trailer=b"_23:59:58,12-17-2026")).out
    back = codec.parse_frame(out)
    assert (back.type, back.panel_id, back.trailer) == ("NAK", fixture.PANEL_ID, fixture.TIMESTAMP)
    assert b"2026" not in out
    assert codec.parse_frame(s.cloud(bare("DUH", 12)).out).type == "DUH"


def test_a_frame_for_another_installation_is_refused():
    ours = scrub.Scrubber(own_ids=frozenset({CANARY_ID}))
    assert ours.cloud(cloud(A2)).kept and ours.cloud(cloud(A2, pid=CANARY_ID.lower())).kept
    assert ours.cloud(cloud(A2, pid="0DDBA1")).rule == "cloud-foreign-id"


# ---- HTTP rules -------------------------------------------------------------------------------


def test_update_request_is_rebuilt_and_an_unknown_key_fails_the_export(s):
    query = f"serial={CANARY_ID.lower()}&id={CANARY_ID}&account=445566&ver_sw=&ver_hw=&ver_var=&upgrade_status=0&configuration_status=0"
    out = s.update_query(query).out
    assert out.startswith(b"serial=1a2b3c&id=1A2B3C&account=000000") and CANARY_ID.encode() not in out.upper()
    with pytest.raises(ValueError):
        s.update_query(query + "&session=abcdef")
    body = oracle.mod("pl31.keepalive").build_body(CANARY_ID)
    rebuilt = json.loads(s.keepalive_body(body).out)
    assert rebuilt["panel_id"] == fixture.PANEL_ID and rebuilt["token"]["value"] == base64.b64encode(fixture.TOKEN_BYTES).decode()
    with pytest.raises(ValueError):
        s.keepalive_body(body[:-1] + b',"wifi":"home"}')


def test_update_reply_keeps_four_keys_with_plain_values(s):
    assert s.update_reply("status =4&ka_time =5&request_for_connection =SCM&allow =0&").out == b"status =4&ka_time =5&request_for_connection =SCM&allow =0&"
    trimmed = s.update_reply(f"status =4&ka_time =5&panel ={CANARY_ID}&")
    assert trimmed.out == b"status =4&ka_time =5&" and trimmed.rule == "update-reply-keys-removed"
    assert s.update_reply(f"status ={CANARY_ID}&ka_time =5&").rule == "update-reply-value"
    assert s.update_reply("hello").rule == "update-reply-no-known-key"


def test_film_request_keeps_its_shape_and_loses_its_picture(s):
    picture = fixture.JPEG_MAGIC + b"\xdb" + bytes(range(200)) + b"\xff\xd9"
    body = film.film_body(CANARY_ID, 0x16, 2, 11, picture, "image")
    out = s.film_request(body).out
    head, _, data = out.partition(b"\r\ndata: ")
    assert b"serial: 1A2B3C" in head and b"camera: 22" in head and b"index: 2" in head and b"filesCount: 11" in head
    assert data.startswith(b"206\r\n") and len(data) == len(b"206\r\n") + 206 + 2
    assert fixture.JPEG_MAGIC not in out and CANARY_ID.encode() not in out and picture[4:40] not in out
    assert s.film_request(body.replace(b"version: 0", b"version: 0\r\nowner: me")).rule == "film-header-unknown-key"
    assert s.film_request(body[:-10]).rule == "film-length"
    assert s.film_request(body.replace(b"fileType: image", b"fileType: " + CANARY_ID.encode())).rule == "film-header-value"
    assert s.film_reply("0 OK").kept and s.film_reply(" 4 no open task \n").kept
    assert s.film_reply(f"<html>{CANARY_ID}</html>").rule == "film-reply-not-a-status"


# ---- source formats ---------------------------------------------------------------------------


def hx(frame: bytes, sep: str = " ") -> str:
    return frame.hex(sep) if sep else frame.hex()


def december_line(clock: str, logger: str, message: str, level: str = "DEBUG") -> str:
    return f"2026-12-15 {clock} {level:<7} {logger} {message}\n"


def december_log() -> str:
    rx_a2, tx_a5 = cloud(A2, msg_id=41), cloud(A5, msg_id=3)
    rx_hidden = "0d 09 <2 bytes redacted>"
    lines = [
        december_line("12:00:00.000", "pl31_bridge", f"bridge for panel {CANARY_ID} starting", "INFO"),
        december_line("12:00:00.100", "pl31.session", f"[cloud] connected to cloud.example:5001 as L123456#{CANARY_ID}", "INFO"),
        december_line("12:00:00.200", "pl31.session", f"[cloud] RX VIS-BBA 0041 L123456#{CANARY_ID} [{hx(A2)}] raw={hx(rx_a2)}"),
        december_line("12:00:00.250", "pl31.arbiter", f"[uplink] cloud 0041 a2 (read) -> panel: {hx(A2)}", "INFO"),
        december_line("12:00:00.300", "pl31.arbiter", f"[uplink] RX panel 02: {hx(plus1(ACK5))}"),
        december_line("12:00:00.310", "pl31.session", f"[cloud] TX VIS-ACK 0041 [{hx(ACK5)}] raw={hx(cloud(ACK5, kind='VIS-ACK', msg_id=41))}"),
        december_line("12:00:00.400", "pl31.arbiter", f"[uplink] RX panel a5: {hx(A5)}"),
        december_line("12:00:00.410", "pl31.session", f"[cloud] TX VIS-BBA 0003 [{hx(A5)}] raw={hx(tx_a5)}"),
        december_line("12:00:00.500", "pl31.arbiter", f"[uplink] cloud 0041 a2 -> panel: ack {hx(ACK5)}, 1 frame(s) to cloud [a5], 0.25s, window", "INFO"),
        december_line("12:00:01.000", "pl31.session", f"[cloud] RX VIS-BBA 0042 L123456#{CANARY_ID} [{rx_hidden}] raw=<redacted>"),
        december_line("12:00:01.010", "pl31.arbiter", f"[uplink] cloud 0042 09 (download) (download) -> panel: {rx_hidden}", "INFO"),
        december_line("12:00:01.100", "pl31.arbiter", f"[uplink] RX panel 3c: {hx(INFO)}"),
        december_line("12:00:01.200", "pl31.arbiter", "[uplink] cloud 0043 3e (download) (download) -> panel: 0d 3e <12 bytes redacted>", "INFO"),
        december_line("12:00:01.300", "pl31.arbiter", f"[uplink] RX panel 3f: {hx(frames.build(0x3F, bytes.fromhex('0e0202') + CANARY_CODE))}"),
        december_line("12:00:01.400", "pl31.arbiter", f"[uplink] RX panel b0: {hx(reply35(0x08, CANARY_CODE))}"),
        december_line("12:00:01.500", "pl31.arbiter", f"[uplink] RX panel b0: {hx(reply35(0x6B))}"),
        december_line("12:00:01.600", "pl31.arbiter", f"[uplink] RX panel f4: {hx(F4_05)}"),
        december_line("12:00:01.700", "pl31.session", f"[cloud] RX DUH 0003 L123456#{CANARY_ID} [] raw={hx(bare('DUH', 3))}"),
        "Traceback (most recent call last):\n",
        december_line("12:00:02.000", "pl31.arbiter", "[uplink] RX panel a5: 0d a5 zz"),
    ]
    return "".join(lines)


def run(tmp_path, name, text, parser, scrubber, rules=None):
    path = tmp_path / name
    if isinstance(text, bytes):
        path.write_bytes(text)
    else:
        path.write_text(text)
    skipped = sources.Skipped()
    records = list(sources.PARSERS[parser](path, skipped))
    lines = sources.scrub_capture(records, scrubber)
    sources.prove_trace(lines, scrubber, rules)
    return records, lines, skipped


@pytest.fixture
def canary_rules(tmp_path, monkeypatch):
    deny = tmp_path / "denylist"
    deny.write_text(f"# canaries\n{CANARY_ID}\n{CANARY_MAC}\n{CANARY_MAC.replace(':', '')}\n")
    monkeypatch.setenv("VISONIC_DENYLIST", str(deny))
    return scrub.denylist_patterns()


def test_december_log(tmp_path, s, canary_rules):
    records, lines, skipped = run(tmp_path, "run.log", december_log(), "december", s, canary_rules)
    assert len(records) == 15
    assert skipped.counts == {"line-without-a-frame": 3, "line-not-in-log-format": 1, "hex-malformed": 1}
    shown = [(line["ch"], line["dir"], line["hex"]) for line in lines]
    assert ("panel", "tx", hx(A2, "")) in shown and ("panel", "rx", hx(plus1(ACK5), "")) in shown
    assert ("panel", "tx", "0d09f60a") in shown  # hidden in the source, regenerated and marked
    assert [line.get("synthetic", False) for line in lines if line["hex"] == "0d09f60a"] == [True]
    assert lines[0]["t_ms"] == 0 and lines[-1]["t_ms"] == 1500
    assert s.report.total(rule="hidden-in-source") == 1 and s.report.total(rule="regenerated-synthetic") == 2
    assert s.report.total(action=scrub.DROP, kind="uart") == 4
    kept_cloud = [codec.parse_frame(bytes.fromhex(line["hex"])) for line in lines if line["ch"] == "cloud"]
    assert len(kept_cloud) == 5 and all(f.panel_id == fixture.PANEL_ID for f in kept_cloud)
    assert all(set(line) <= {"t_ms", "ch", "dir", "hex", "cs", "synthetic"} for line in lines)


def test_raw_cloud_bytes(tmp_path, s, canary_rules):
    blob = b"\x00junk" + cloud(A2, msg_id=1) + cloud(ACK4, kind="VIS-ACK", msg_id=2) + cloud(A5, msg_id=3)[:-4]
    records, lines, skipped = run(tmp_path, "rx.bin", blob, "rawbin", s, canary_rules)
    assert len(records) == 2 and len(lines) == 2 and skipped.counts["bytes-outside-a-cloud-frame"] > 5
    assert all(codec.parse_frame(bytes.fromhex(line["hex"])).panel_id == fixture.PANEL_ID for line in lines)


def tap_line(clock: str, tap: str, chunk: bytes, declared: int | None = None) -> str:
    text = "".join(f"{b:02X} " for b in chunk)
    return f"[{clock}][D][tap{tap}:082]: {len(chunk) if declared is None else declared}: {text}\n"


def test_tap_log(tmp_path, s, canary_rules):
    f4_07_cut = F4_07.index(b"\x0a") + 1  # the sniffer splits at every 0a, so this one arrives in two chunks
    text = "".join([
        "[12:19:40][C][wifi:600]: SSID: 'home'\n",
        tap_line("12:19:43.100", "B", A5[:6]),  # a5 holds 0a: split by the sniffer
        tap_line("12:19:43.105", "B", A5[6:]),
        tap_line("12:19:43.200", "A", plus1(ACK5)),
        tap_line("12:19:43.300", "A", F4_07[:f4_07_cut]),
        tap_line("12:19:43.301", "A", F4_07[f4_07_cut:]),
        tap_line("12:19:43.400", "A", F4_10),
        tap_line("12:19:43.500", "A", enrol(CANARY_CODE)),
        tap_line("12:19:43.600", "B", bytes.fromhex("0df4050010c0") + bytes(155), declared=200),  # cut by the log path
        tap_line("12:19:43.700", "B", A7 + AB03),
        tap_line("12:19:43.800", "A", frames.index_write_req(CANARY_CODE, 0x42, b"\x01\x02")),
        tap_line("12:19:43.900", "A", bytes([0xF8, 0x80, 0x78, 0x00, 0xF8])),  # another baud rate, unreadable
    ])
    records, lines, skipped = run(tmp_path, "monitor.log", text, "tap", s, canary_rules)
    got = [(line["dir"], line["hex"]) for line in lines]
    assert got == [("rx", hx(A5, "")), ("tx", hx(plus1(ACK5), "")), ("tx", hx(F4_07, "")), ("tx", hx(F4_10, "")),
                   ("tx", hx(enrol(fixture.DOWNLOAD_CODE), "")), ("rx", hx(A7, "")), ("rx", hx(AB03, ""))]
    assert skipped.counts["chunk-cut-short"] == 1 and skipped.counts["line-without-a-tap-chunk"] == 1
    assert skipped.counts["bytes-outside-a-frame"] == 5
    assert s.report.total(rule="b0-write") == 1 and s.report.total(rule="code-field") == 1
    assert lines[0]["t_ms"] == 0 and lines[1]["t_ms"] == 95  # stamped when the frame was complete


def test_config_tool_log(tmp_path, s, canary_rules):
    text = "".join([
        f"TX login: {hx(LOGIN)}\n", f"   RX {hx(ACK4)}\n", f"   RX {hx(INFO)}\n",
        f"TX read: {hx(frames.read_req(0x20E, 2))}\n", f"   RX {hx(frames.build(0x3F, bytes.fromhex('0e0202') + CANARY_CODE))}\n",
        "TX enrol: 0d b0 00 25 10 ** ** 01 ff 08 ff 09 31 30 34 36 33 32 39 0c 00 43 ** 0a\n",
        f"TX write: {hx(frames.index_write_req(CANARY_CODE, 0x6B, bytes([1])))}\n",
        f"   RX(idle) {hx(A5)}\n", f"TX logout: {hx(EXIT)}\n", "done in 3 s\n",
    ])
    records, lines, skipped = run(tmp_path, "rehearsal.log", text, "txrx", s, canary_rules)
    assert [line["hex"] for line in lines] == [hx(f, "") for f in (LOGIN, ACK4, INFO, A5, EXIT)]
    assert skipped.counts == {"frame-masked-or-malformed-in-source": 1, "line-without-a-frame": 1}
    assert s.report.total(rule="panel-memory") == 1 and s.report.total(rule="b0-write") == 1
    assert s.report.total(rule="read-area-not-reviewed") == 1


def test_bare_hex_image_capture_yields_nothing(tmp_path, s, canary_rules):
    text = "\n".join([hx(F4_03, ""), hx(F4_05, ""), hx(F4_05), "not hex", hx(F4_01, "")]) + "\n"
    records, lines, skipped = run(tmp_path, "real_capture.txt", text, "barehex", s, canary_rules)
    assert len(records) == 4 and [line["hex"] for line in lines] == [hx(F4_01, "")]
    assert s.report.total(rule="image-data") == 3


def test_other_logs_with_direction_words(tmp_path, canary_rules):
    ours = scrub.Scrubber(index_allow=frozenset({0x6B}), table_allow=frozenset(), own_ids=frozenset({CANARY_ID}))
    text = "".join([
        f"2026-07-28 08:01:08.100 DEBUG (MainThread) [pyvisonic] Received frame {hx(F4_05)}\n",
        f"2026-07-28 08:01:08.200 DEBUG (MainThread) [pyvisonic] Sending {hx(F4_07)}\n",
        f"2026-07-28 08:01:08.300 DEBUG (MainThread) [pyvisonic] Sending {hx(F4_10)}\n",
        "2026-12-17 07:36:32.000 DEBUG (MainThread) [uplink] RX panel b0: 0d b0 <23 bytes redacted>\n",
        "2026-12-17 07:36:33.000 DEBUG (MainThread) [cloud] update.php reply status =4&ka_time =5&request_for_connection =&allow =0&\n",
        f"2025-09-20 10:00:00.000 INFO proxy cloud to module {hx(cloud(arm(CANARY_CODE), pid='0DDBA1'))}\n",
        f"2025-09-20 10:00:01.000 INFO proxy cloud to module {hx(cloud(A2))}\n",
        f"2026-07-02 15:31:38.000 INFO homeassistant.core entity light.{CANARY_ID} changed\n",
    ])
    path = tmp_path / "ha.log"
    path.write_text(text)
    skipped = sources.Skipped()
    lines = sources.scrub_capture(list(sources.parse_hexlog(path, skipped)), ours)
    sources.prove_trace(lines, ours, canary_rules)
    assert [(line["ch"], line["dir"]) for line in lines] == [("panel", "tx"), ("panel", "tx"), ("https", "rx"), ("cloud", "rx")]
    assert lines[2]["text"] == "status =4&ka_time =5&request_for_connection =&allow =0&"
    assert ours.report.total(rule="cloud-foreign-id") == 1 and ours.report.total(rule="hidden-in-source") == 1
    assert ours.report.total(rule="image-data") == 1


def test_scrubbed_captures_can_only_be_written_under_private(tmp_path):
    with pytest.raises(PermissionError):
        sources.write_private(tmp_path / "trace.jsonl", {"schema": 1}, [])
    with pytest.raises(PermissionError):
        sources.write_private(oracle.VECTORS / "trace.jsonl", {"schema": 1}, [])
    with pytest.raises(PermissionError):
        sources.write_private(oracle.PRIVATE / "scrubbed" / ".." / "escape.jsonl", {"schema": 1}, [])


def test_dropped_cloud_frames_leave_a_record_of_their_message_ids(s):
    records = [sources.Record("cloud", "rx", 0, cloud(A2, msg_id=5)), sources.Record("cloud", "rx", 1, cloud(F4_05, msg_id=6)),
               sources.Record("cloud", "tx", 2, cloud(frames.build(0x3F, b"\x00\x02\x01\x07"), msg_id=40)),
               sources.Record("cloud", "rx", 3, None, (0x3E, 14), "VIS-BBA", 7)]
    gaps: dict = {}
    lines = sources.scrub_capture(records, s, gaps)
    assert len(lines) == 1 and gaps == {"rx": [6, 7], "tx": [40]}


# ---- the reference tree guard -----------------------------------------------------------------


def test_the_guard_refuses_a_tree_that_is_dirty_or_not_at_the_tag(monkeypatch):
    answers = {"HEAD": "aaaa", "tag": "aaaa", "status": ""}

    def fake_git(*args):
        if args[0] == "status":
            return answers["status"]
        return answers["tag"] if args[-1].endswith("^{commit}") else answers["HEAD"]

    monkeypatch.setattr(oracle, "_git", fake_git)
    assert oracle.guard() == "aaaa"
    answers["status"] = "?? tests/pl31/__pycache__/x.pyc\n"
    with pytest.raises(oracle.OracleError):
        oracle.guard()
    answers.update(status="", HEAD="bbbb")
    with pytest.raises(oracle.OracleError):
        oracle.guard()
    answers.update(HEAD="aaaa", status=" M custom_components/visonic/direct/pl31/codec.py\n")
    with pytest.raises(oracle.OracleError):
        oracle.guard()


def test_the_fingerprint_sees_a_new_file_a_changed_file_and_a_removed_file(tmp_path, monkeypatch):
    monkeypatch.setattr(oracle, "TREE", tmp_path)
    (tmp_path / "a.py").write_text("x = 1\n")
    (tmp_path / ".git").mkdir()
    first = oracle.fingerprint()
    (tmp_path / ".git" / "index").write_text("ignored")
    assert oracle.fingerprint() == first
    (tmp_path / "__pycache__").mkdir()
    (tmp_path / "__pycache__" / "a.pyc").write_bytes(b"\x00")
    second = oracle.fingerprint()
    assert second != first
    (tmp_path / "a.py").write_text("x = 22\n")
    assert oracle.fingerprint() not in (first, second)


# ---- the adversarial test ---------------------------------------------------------------------


def encodings(value: str) -> dict[str, bytes]:
    """One denylist value in every encoding the leak check and the scrubber's proof know."""
    out = {"text": value.encode(), "text lower": value.lower().encode(), "ascii hex": value.encode().hex().encode(),
           "ascii hex spaced": value.encode().hex(" ").encode(), "base64 text": base64.b64encode(value.encode()),
           "percent text": "".join(f"%{b:02X}" for b in value.encode()).encode()}
    compact = value.replace(":", "")
    raw = bytes.fromhex(compact)
    out.update({
        "raw": raw, "raw reversed": raw[::-1], "hex pairs spaced": raw.hex(" ").encode(), "hex pairs colon": raw.hex(":").encode(),
        "hex pairs dash": raw.hex("-").encode(), "c array": ", ".join(f"0x{b:02X}" for b in raw).encode(),
        "backslash-x": "".join(f"\\x{b:02x}" for b in raw).encode(), "base64 raw": base64.b64encode(raw),
        "percent raw": "".join(f"%{b:02x}" for b in raw).encode(), "reversed as hex": raw[::-1].hex().encode(),
    })
    return out


@pytest.mark.parametrize("value", [CANARY_ID, CANARY_MAC])
def test_the_detector_sees_every_encoding(canary_rules, value):
    """Without this the survival test below could pass because the scan is blind."""
    for name, planted in encodings(value).items():
        for wrap in (planted, b"\x00\x01" + planted + b"\xfe", b'{"hex": "' + planted + b'"}'):
            with pytest.raises(scrub.Leak):
                scrub.scan(wrap, canary_rules)
        hexed = planted.hex().encode()
        if len(planted) >= 4 and name not in ("raw", "raw reversed"):
            continue
        with pytest.raises(scrub.Leak):
            scrub.scan(b'{"hex": "' + hexed + b'"}', canary_rules)
    scrub.scan(json.dumps({"hex": A5.hex(), "panel_id": fixture.PANEL_ID}).encode(), canary_rules)


def plant_positions(secret: bytes) -> dict[str, tuple[str, bytes | str]]:
    """One record per field position that could carry a secret. Value: (record kind, content)."""

    def fit(n: int) -> bytes:
        return (secret * (n // len(secret) + 1))[:n]

    return {
        "cloud panel id": ("cloud", bare("DUH", 1, pid=secret.decode("latin-1")) if secret.isascii() and b"[" not in secret and b"#" not in secret else b""),
        "cloud account": ("cloud", codec.build_frame("VIS-BBA", 1, secret.decode("latin-1"), "112233", A2) if secret.isascii() else b""),
        "cloud receiver": ("cloud", codec.build_frame("VIS-BBA", 1, "0", "112233", A2, secret.decode("latin-1")) if secret.isascii() else b""),
        "cloud trailer": ("cloud", bare("NAK", 0, trailer=secret)),
        "cloud bare payload": ("cloud", bare("DUH", 1, payload=secret.replace(b"]", b""))),
        "cloud inner status": ("cloud", cloud(pf("a5 00 04" + fit(8).hex() + "43"), pid="112233")),
        "status data": ("uart", pf("a5 00 04" + fit(8).hex() + "43")),
        "event data": ("uart", pf("a7" + fit(10).hex() + "43")),
        "keep-alive data": ("uart", pf("ab 03" + fit(9).hex() + "43")),
        "panel info": ("uart", frames.build(0x3C, fit(10))),
        "settings request": ("uart", frames.build_b0(0x01, 0x35, bytes([2, 0xFF, 8, 0xFF, len(fit(6))]) + fit(6))),
        "reviewed setting value": ("uart", reply35(0x6B, fit(max(len(secret), 2)))),
        "reviewed setting, four bytes": ("uart", reply35(0x6B, fit(4))),
        "code setting value": ("uart", reply35(0x08, secret)),
        "zone name setting": ("uart", frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x0D, 0, 6]) + secret) + b"\x77")),
        "account setting": ("uart", frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x00, 0, 1]) + secret) + b"\x77")),
        "serial number setting": ("uart", frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x02, 0, 8]) + secret) + b"\x77")),
        "setting not on any list": ("uart", frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x99, 0, 6]) + secret) + b"\x77")),
        "zone type table": ("uart", table42(0x31, secret)),
        "zone name table": ("uart", table42(0x0D, secret, dtype=6)),
        "table not on any list": ("uart", table42(0x77, secret)),
        "settings reply in parts": ("uart", b0(0x42, chunk(0x08, 0xFF, secret), kind=0x02)),
        "panel state clock": ("uart", b0(0x24, chunk(0x08, 0xFF, bytes(8) + fit(6) + bytes(7)))),
        "panel state data": ("uart", b0(0x24, chunk(0x08, 0xFF, fit(21)))),
        "zone flags": ("uart", b0(0x18, chunk(0x01, 0x03, fit(8)))),
        "ask-me list": ("uart", b0(0x39, chunk(0x08, 0xFF, fit(3)))),
        "not-now reply": ("uart", frames.build_b0(0x03, 0x06, fit(2))),
        "zone names reply": ("uart", b0(0x21, chunk(0x08, 0x03, secret))),
        "event log reply": ("uart", b0(0x2A, chunk(0x50, 0xFF, fit(10)))),
        "device information reply": ("uart", b0(0x58, chunk(0x68, 0xFF, fit(13)))),
        "cloud inner zone names": ("cloud", cloud(b0(0x21, chunk(0x08, 0x03, secret)), pid="112233")),
        "cloud inner zone name setting": ("cloud", cloud(frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([0x0D, 0, 6]) + secret) + b"\x77"), pid="112233")),
        "panel time reply": ("uart", pf("ab 01 00" + fit(6).hex() + "00 00 00 43")),
        "set time request": ("uart", frames.build(0x46, b"\xf8\x00" + fit(6) + b"\xff\xff")),
        "event log entry": ("uart", pf("a0 05 01 00" + fit(7).hex() + "43")),
        "settings write": ("uart", frames.index_write_req(fit(2), 0x6B, secret[:0xB0])),
        "memory data": ("uart", frames.build(0x3F, bytes([0, 2, len(secret)]) + secret)),
        "memory write": ("uart", frames.write_req(0x200, secret[:0xB0])),
        "image data": ("uart", b"\x0d" + bytes([0xF4, 0x05, 0, 0x10, len(secret)]) + secret + b"\x00\x00\x0a"),
        "image header": ("uart", b"\x0d" + bytes([0xF4, 0x03, 0, 0, 0x15]) + fit(21) + b"\x00\x00\x0a"),
        "arm code": ("uart", arm(fit(2))),
        "login code": ("uart", login24(fit(2))),
        "enrol code": ("uart", enrol(fit(2))),
        "long login": ("uart", b"\x0d\x09" + secret + bytes([codec.panel_checksum(b"\x09" + secret), 0x0A])),
        "read address": ("uart", frames.read_req(int.from_bytes(fit(2), "little"), 1) if int.from_bytes(fit(2), "little") < 0xFFFF else b""),
        "garbage between frames": ("stream", A5 + secret + A7),
        "truncated frame": ("uart", (pf("a5 00 04" + fit(8).hex() + "43"))[:-2]),
        "bad checksum": ("uart", pf("a5 00 04" + fit(8).hex() + "43")[:-2] + b"\x00\x0a"),
        "update reply value": ("https", f"status ={secret.decode('latin-1')}&ka_time =5&"),
        "update reply key": ("https", f"status =4&{secret.decode('latin-1')} =5&"),
        "log text": ("text", f"[cloud] connected to host as L0#{secret.decode('latin-1')}"),
    }


def test_no_planted_secret_survives(tmp_path, canary_rules):
    """Plant the canary id and address in every encoding, in every field position. None may reach output.

    Two lines of defence are counted separately: the scrubber removes or rewrites the record, or the
    proof finds the value in what was kept and refuses to write. Either way nothing is written.
    """
    removed = refused = clean_pass = 0
    for value in (CANARY_ID, CANARY_MAC):
        for enc_name, secret in encodings(value).items():
            for where, (kind, content) in plant_positions(secret).items():
                if content in (b"", ""):
                    continue
                scrubber = scrub.Scrubber()  # the real lists: what a dry run over a capture uses
                if kind == "cloud":
                    records = [sources.Record("cloud", "rx", 0, content)]
                elif kind == "uart":
                    records = [sources.Record("panel", "rx", 0, content)]
                elif kind == "https":
                    records = [sources.Record("https", "rx", 0, text=content)]
                elif kind == "stream":
                    found, _ = scrub.split_frames(content)
                    records = [sources.Record("panel", "rx", 0, f) for f in found]
                else:
                    path = tmp_path / "planted.log"
                    path.write_text(december_line("12:00:00.000", "pl31.session", content, "INFO"))
                    records = list(sources.parse_december(path, sources.Skipped()))
                lines = sources.scrub_capture(records, scrubber)
                written = None
                try:
                    sources.prove_trace(lines, scrubber, canary_rules)
                    written = "\n".join(json.dumps(line, sort_keys=True) for line in lines).encode()
                except scrub.Leak:
                    refused += 1
                if written is None:
                    continue
                # Independent check of what would be written: search for the planted bytes directly.
                decoded = b"".join(bytes.fromhex(line["hex"]) for line in lines if "hex" in line)
                for needle in encodings(value).values():
                    assert needle not in written and needle.lower() not in written.lower(), (enc_name, where)
                    if len(needle) >= 3:
                        assert needle not in decoded, (enc_name, where)
                if lines:
                    clean_pass += 1
                else:
                    removed += 1
    print(f"canary: {removed} removed by a rule, {clean_pass} rewritten or rebuilt clean, {refused} refused by the proof")
    assert (removed, clean_pass, refused) == CANARY_COUNTS


def survivors(records, needles: list[bytes]) -> tuple[list[dict], list[bytes]]:
    """Scrub the records with the real lists. Returns the trace lines and the needles still in them."""
    scrubber = scrub.Scrubber()
    lines = sources.scrub_capture(records, scrubber)
    sources.prove_trace(lines, scrubber, [])
    written = "\n".join(json.dumps(line, sort_keys=True) for line in lines).encode()
    decoded = b"".join(bytes.fromhex(line["hex"]) for line in lines if "hex" in line)
    return lines, [n for n in needles if n in decoded or n in written or n.hex().encode() in written]


def test_no_planted_text_survives_in_a_setting_or_a_reply():
    """Text the owner typed and digits that name the installation, in every place a reply can hold them.

    A denylist cannot know these values, so only the rules stand between them and a fixture.
    """
    planted = {}
    for label_, secret in (("text", CANARY_TEXT), ("wide text", CANARY_TEXT.decode().encode("utf-16-le")), ("digits", CANARY_DIGITS)):
        for index in sorted(set(scrub.REWRITE_35) | {0x99, 0x6B, 0x58, 0x08, 0x0F}):
            for dtype in (0, 1, 4, 6, 10):
                planted[f"{label_} in setting {index:02x} type {dtype}"] = frames.build_b0(0x03, 0x35, chunk(0x08, 0xFF, bytes([index, 0, dtype]) + secret) + b"\x77")
        for table in sorted(set(scrub.REWRITE_42) | {0x31, 0x32, 0x33, 0x100, 0x99, 0x08}):
            head = bytes([table & 0xFF, table >> 8, 64, 0, 8, 0, 0, 0, 6, 0, 0, 0, 1, 0])
            planted[f"{label_} in table {table:02x}"] = b0(0x42, chunk(0x08, 0x0C, head + secret))
            planted[f"{label_} in table {table:02x}, in parts"] = b0(0x42, chunk(0x08, 0x0C, head + secret), kind=0x02)
        for sub in range(0x80):
            if sub in (0x35, 0x42):
                continue
            for size in (0x01, 0x08, 0x10, 0x28, 0x50):
                planted[f"{label_} in reply {sub:02x} size {size:02x}"] = b0(sub, chunk(size, 0x03, secret))
            planted[f"{label_} in reply {sub:02x}, no chunk"] = frames.build_b0(0x03, sub, secret)
    needles = [CANARY_TEXT, CANARY_TEXT.decode().encode("utf-16-le"), CANARY_DIGITS, CANARY_TEXT[:8], CANARY_DIGITS[1:]]
    as_it_was, rewritten = [], 0
    for where, frame in planted.items():
        for record in (sources.Record("panel", "rx", 0, frame), sources.Record("cloud", "tx", 0, cloud(frame))):
            lines, left = survivors([record], needles)
            if left and record.link == "panel":
                as_it_was.append(where)
            elif not left:
                rewritten += bool(lines)
    # The one place where planted bytes stay: a flags reply. Up to eight bytes there are one bit
    # for each zone, and nothing can tell five planted bytes from forty flags. It is the same for
    # the status data of a5 and a7 (scrubber.md section 11, point 2). The test pins that this is
    # the only place, and that it takes nothing longer than eight bytes.
    assert as_it_was == [f"digits in reply {sub:02x} size 01" for sub in sorted(scrub.B0_FLAGS)]
    tables = set(scrub.REWRITE_42) | scrub.reviewed_settings()[1]
    assert rewritten == 2 * 3 * (len(scrub.REWRITE_35) * 5 + len(tables))


def test_no_planted_date_survives():
    """A date and a time in every frame that has a place for one. Each is rewritten or the frame is dropped."""
    wide = b0(0x24, chunk(0x08, 0xFF, bytes([0x0B, 0, 0, 0, 0, 0, 0, 0]) + CANARY_CLOCK + bytes([0x14, 7, 0, 0x85, 0, 0, 0, 0x85, 0, 0, 0, 0x85, 0, 0])))
    epoch = (1798761537).to_bytes(4, "little")  # the same moment as seconds since 1970
    planted = {
        "panel state, one partition": state24(CANARY_CLOCK, 21), "panel state, short": state24(CANARY_CLOCK, 20),
        "panel state, three partitions": wide, "panel state, second checksum form": plus1(state24(CANARY_CLOCK, 21)),
        "panel state of another shape": state24(CANARY_CLOCK, 14),
        "panel time reply": pf("ab 01 00" + CANARY_CLOCK.hex() + "00 00 00 43"),
        "set time request": frames.build(0x46, b"\xf8\x00" + CANARY_CLOCK + b"\xff\xff"),
        "event log entry": pf("a0 05 01 00 00" + CANARY_CLOCK[1:].hex() + "00 43"),
        "event log reply": b0(0x2A, chunk(0x50, 0xFF, epoch + bytes(6))),
        "last event of a zone": b0(0x4B, chunk(0x28, 0x03, epoch + b"\x01")),
        "old event log reply": b0(0x36, chunk(0x50, 0xFF, CANARY_CLOCK + bytes(4))),
        "a log nobody has decoded": b0(0x75, chunk(0x08, 0xFF, CANARY_CLOCK)),
        "image header": b"\x0d" + bytes([0xF4, 0x03, 0, 0, 0x15]) + CANARY_CLOCK + bytes(15) + b"\x00\x00\x0a",
    }
    needles = [CANARY_CLOCK, CANARY_CLOCK[1:], epoch, CANARY_STAMP, CANARY_STAMP[1:9], b"2026"]
    kept = []
    for where, frame in planted.items():
        for record in (sources.Record("panel", "rx", 0, frame), sources.Record("cloud", "tx", 0, cloud(frame))):
            lines, left = survivors([record], needles)
            assert not left, where
            if lines and record.link == "panel":
                kept.append(where)
                assert bytes.fromhex(lines[0]["hex"])[17:23] == fixture.PANEL_CLOCK
    assert kept == ["panel state, one partition", "panel state, short", "panel state, three partitions", "panel state, second checksum form"]
    for kind in ("NAK", "ACK", "DUH"):
        lines, left = survivors([sources.Record("cloud", "rx", 0, bare(kind, 4, trailer=CANARY_STAMP))], needles)
        assert not left and codec.parse_frame(bytes.fromhex(lines[0]["hex"])).trailer == fixture.TIMESTAMP
    # A capture's own clock: trace times count from the first record, whatever the log said.
    path_text = december_line("23:58:57.000", "pl31.arbiter", f"[uplink] RX panel a5: {hx(A5)}").replace("2026-12-15", "2026-12-31")
    assert "23:58:57" in path_text


def test_no_planted_code_survives_in_a_code_field():
    """Codes are too short for a denylist scan, so the structural rules must hold on their own."""
    scrubber = scrub.Scrubber(index_allow=frozenset({0x6B}), table_allow=frozenset())
    for code in (CANARY_CODE, b"\x00\x00", b"\xff\xff", b"\x0a\x0d"):
        planted = [arm(code), plus1(arm(code)), login24(code), enrol(code), frames.index_write_req(code, 0x6B, b"\x01"),
                   frames.enrol_req(code, "123", "4567", 3), frames.delete_req(code, 3, 3), frames.partition_req(code, 0x36, 3, 1),
                   frames.table_write_req(code, 0x2D, 1, b"\x02"), reply35(0x08, code), reply35(0x0F, code), reply35(0x54, code),
                   reply35(0xE5, code * 4), frames.build(0x3F, bytes([0x0E, 0x02, 2]) + code), frames.write_req(0x20E, code),
                   pf("aa" + code.hex() + "00 00 00 00 00 00 00 00 43")]
        planted += [cloud(frame) for frame in planted]
        for raw in planted:
            is_cloud = raw[:1] == b"\x0a"
            verdict = scrubber.cloud(raw) if is_cloud else scrubber.uart(raw)
            if not verdict.kept:
                continue
            inner = codec.parse_frame(verdict.out).payload if is_cloud else verdict.out
            at = {0xA1: 5, 0x24: 4, 0xAB: 5}[inner[1]]
            assert inner[at : at + 2] == (fixture.USER_CODE if inner[1] == 0xA1 else fixture.DOWNLOAD_CODE)
            sources.prove_trace([{"t_ms": 0, "ch": "cloud" if is_cloud else "panel", "dir": "rx", "hex": verdict.out.hex()}], scrubber, [])
    assert scrubber.report.total(action=scrub.REWRITE, rule="code-field") + scrubber.report.total(kind="cloud-inner", rule="code-field") >= 12
