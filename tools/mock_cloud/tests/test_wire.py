"""The mock's own codec, checked against the reference client's codec, plus the guards.

The two codecs were written apart. Where they disagree, one of them is wrong.
"""
from __future__ import annotations

import random
import socket
import unittest
from unittest import mock

from mock_cloud import Config, MockCloud, config, profile, script, wire
from mock_cloud.tests import support


class Differential(unittest.TestCase):
    def setUp(self) -> None:
        self.ref = support.reference()
        from pl31 import codec  # noqa: PLC0415

        self.codec = codec

    def test_crc_and_checksum_agree(self) -> None:
        rng = random.Random(1)
        self.assertEqual(wire.crc16_arc(b"123456789"), 0xBB3D)
        for _ in range(300):
            data = bytes(rng.randrange(256) for _ in range(rng.randrange(1, 80)))
            self.assertEqual(wire.crc16_arc(data), self.codec.crc16_arc(data))
            self.assertEqual(wire.panel_checksum(data), self.codec.panel_checksum(data))
            self.assertEqual(wire.panel_frame(data), self.codec.build_panel_frame(data))

    def test_frames_built_by_one_parse_in_the_other(self) -> None:
        rng = random.Random(2)
        for i in range(300):
            payload = wire.panel_frame(bytes(rng.randrange(256) for _ in range(rng.randrange(1, 60))))
            kind = rng.choice([wire.VIS_BBA, wire.VIS_ACK])
            msg_id = rng.randrange(1, 10000)
            ours = wire.build(kind, msg_id, "000000", support.PANEL, payload)
            theirs = self.codec.build_frame(kind, msg_id, "000000", support.PANEL, payload)
            self.assertEqual(ours, theirs, f"case {i}")
            f, g = wire.parse(theirs), self.codec.parse_frame(ours)
            self.assertEqual((f.kind, f.msg_id, f.account, f.panel_id, f.payload), (g.type, g.msg_id, g.account, g.panel_id, g.payload))

    def test_constants_agree(self) -> None:
        self.assertEqual(wire.HELLO, self.codec.HELLO_PAYLOAD)
        self.assertEqual(wire.HANGUP, self.codec.DISCONNECT_PAYLOAD)
        self.assertEqual((wire.ACK_PLAIN, wire.ACK_PLINK), (self.codec.PANEL_ACK, self.codec.PANEL_ACK_PLINK))
        for i in (1, 2, 4999, 9998, 9999):
            self.assertEqual(wire.next_id(i), self.codec.next_msg_id(i))

    def test_refusal_and_negative_ack_parse_in_the_reference(self) -> None:
        duh = self.codec.parse_frame(wire.build(wire.REFUSAL, 17, "0", support.PANEL))
        self.assertEqual((duh.type, duh.msg_id, duh.payload), ("DUH", 17, b""))
        nak = self.codec.parse_frame(wire.build_neg_ack(b"_10:10:18,07-30-2024"))
        self.assertEqual((nak.type, nak.msg_id, nak.trailer), ("NAK", 0, b"_10:10:18,07-30-2024"))
        # the layout the reference tests use for this frame (tests/pl31/test_codec.py:50)
        self.assertEqual(wire.build_neg_ack(b"_10:10:18,07-30-2024"), b'\nE5630025"NAK"0000R0L0A0[]_10:10:18,07-30-2024\r')

    def test_splitter_agrees_on_a_chopped_stream(self) -> None:
        rng = random.Random(3)
        frames = [wire.build(wire.VIS_BBA, i + 1, "000000", support.PANEL, wire.panel_frame(bytes([0xA5]) + bytes(rng.randrange(256) for _ in range(11))))
                  for i in range(40)]
        stream = b"".join(frames)
        ours, theirs = wire.Splitter(), self.codec.Pl31Reassembler()
        got_ours, got_theirs, i = [], [], 0
        while i < len(stream):
            step = rng.randrange(1, 23)
            got_ours += [e[1].raw for e in ours.feed(stream[i:i + step]) if e[0] == "frame"]
            got_theirs += [f.raw for f in theirs.feed(stream[i:i + step])]
            i += step
        self.assertEqual(got_ours, frames)
        self.assertEqual(got_theirs, frames)

    def test_every_scripted_request_is_what_the_reference_classifies_it_as(self) -> None:
        """Each request the mock sends, through the reference client's own gate (arbiter.py:103-135)."""
        from pl31.arbiter import classify_cloud_payload  # noqa: PLC0415

        want = {"read": "read", "download": "download", "arm": "arm", "write": "write", "code": "read"}
        cfg = Config()
        seen = set()
        for req in script.all_requests(cfg):
            kind, label = classify_cloud_payload(req.payload)
            seen.add(req.gate)
            if req.gate == "smuggle":
                self.assertIsNone(kind, f"{req.name}: the two-frame probe must not classify ({label})")
            else:
                self.assertEqual(kind, want[req.gate], f"{req.name}: {label}")
        self.assertEqual(seen, {"read", "download", "code", "arm", "write", "smuggle"})
        self.assertIsNone(classify_cloud_payload(wire.HANGUP)[0])  # the session consumes it; it never reaches the gate

    def test_reply_matching_agrees_with_the_reference(self) -> None:
        from pl31.arbiter import is_reply  # noqa: PLC0415

        a5 = wire.panel_frame(bytes.fromhex("a5 00 02 00 00 00 00 00 00 00 00 43"))
        b0_24 = wire.panel_frame(bytes.fromhex("b0 03 24 06 00 00 00 00 00 00 43"))
        b0_51 = wire.panel_frame(bytes.fromhex("b0 03 51 06 00 00 00 00 00 00 43"))
        asked = wire.panel_frame(bytes.fromhex("b0 03 35 09 ff 08 ff 04 58 00 04 1e 01 43"))
        other = wire.panel_frame(bytes.fromhex("b0 03 35 09 ff 08 ff 04 08 00 04 1e 01 43"))
        c3 = bytes.fromhex("0d 3c fd 0a 00 00 3f 08 01 00 00 00 73 0a")
        f3_ok = wire.panel_frame(bytes.fromhex("3f e0 01 01 02"))
        f3_bad = wire.panel_frame(bytes.fromhex("3f 00 02 01 02"))
        denied = bytes.fromhex("0d 08 f7 0a")
        cases = [(script.STATUS, a5), (script.STATUS, b0_24), (script.B0_STATUS, b0_24), (script.B0_STATUS, b0_51),
                 (script.B0_SETTING, asked), (script.B0_SETTING, other), (script.DL_ENTER, c3), (script.DL_ENTER, a5),
                 (script.DL_READ, f3_ok), (script.DL_READ, f3_bad), (script.ARM_AWAY, a5), (script.STATUS, denied),
                 (script.capture_request(3), a5), (script.DL_EXIT, a5)]
        for request, frame in cases:
            self.assertEqual(wire.reply_fits(request, frame) is None, is_reply(request, frame), f"{request.hex()} / {frame.hex()}")

    def test_the_three_loose_matches_the_review_named(self) -> None:
        """Each of these replies the reference keeps to itself, and the mock used to take as an answer. The requests
        are the shapes of the reference's own tests (tests/pl31/test_arbiter.py:653-656)."""
        from pl31.arbiter import is_reply  # noqa: PLC0415

        ask_list = bytes.fromhex("0d b0 01 17 08 01 ff 08 ff 02 51 0f 00 43 80 0a")
        table_range = bytes.fromhex("0d b0 01 42 0b 02 ff 08 0c 06 0d 00 00 00 ff ff 43 94 0a")
        table_one = bytes.fromhex("0d b0 01 42 0b 02 ff 08 0c 06 1e 01 01 00 01 00 43 80 0a")
        other_sub = wire.panel_frame(bytes.fromhex("b0 03 24 06 00 00 00 00 00 00 43"))
        code_setting = wire.panel_frame(bytes.fromhex("b0 03 35 09 ff 08 ff 04 0f 00 04 01 b9 43"))  # index 0f, the download code
        other_table = wire.panel_frame(bytes.fromhex("b0 03 42 13 ff 08 0c 0e 42 00 20 00 08 00 00 00 04 00 00 00 01 00 00 11 43"))
        outside = wire.panel_frame(bytes.fromhex("b0 03 42 13 ff 08 0c 0e 1e 01 20 00 08 00 00 00 04 00 05 00 01 00 00 11 43"))
        for request, frame in ((ask_list, other_sub), (ask_list, code_setting), (table_range, other_table), (table_one, outside)):
            self.assertFalse(is_reply(request, frame))
            self.assertIsNotNone(wire.reply_fits(request, frame), f"{request.hex(' ')} / {frame.hex(' ')}")

    def test_reply_matching_is_exactly_as_strict_as_the_reference_on_every_request_shape(self) -> None:
        """The review found the mock looser than the reference: any sub-command answered an ask-list, a
        settings reply with a code-bearing index among them, and a table reply was never held to its table or
        its range. Here every request shape the reference knows meets every reply shape, and then a
        few thousand made by chance. The two must give the same answer for every pair."""
        from pl31.arbiter import is_reply  # noqa: PLC0415

        pf = wire.panel_frame

        def b0(kind: int, sub: int, data: bytes) -> bytes:
            return pf(bytes([0xB0, kind, sub, len(data)]) + data + b"\x43")

        def reply35(*indexes: int, kind: int = 0x03) -> bytes:
            body = b"".join(bytes([0xFF, 0x08, 0xFF, 0x04]) + i.to_bytes(2, "little") + b"\x04\x01" for i in indexes)
            return b0(kind, 0x35, body + b"\xb9")

        def reply42(table: int, first: int = 0, count: int = 1, kind: int = 0x03, short: bool = False) -> bytes:
            rec = table.to_bytes(2, "little") + (b"" if short else bytes.fromhex("20 00 08 00 00 00 04 00") + first.to_bytes(2, "little")
                                                 + count.to_bytes(2, "little") + bytes(count))
            return b0(kind, 0x42, bytes([0xFF, 0x08, 0x0C, len(rec)]) + rec + b"\x11")

        requests = [script.STATUS, script.ARM_AWAY, script.DISARM, script.DL_ENTER, script.DL_EXIT, script.DL_READ, script.capture_request(3),
                    pf(bytes.fromhex("24 00 00 00 00 00 00 00 00 00 00")), script.B0_STATUS, script.B0_SETTING, script.B0_CODE_SETTING,
                    script.settings_read(config.MANY_INDEXES), script.settings_read((0x0F, 0x55, 0x54, 0x106)),
                    script.B0_TABLE_RANGE, script.table_range_read(0x11E, 1, 1), script.table_range_read(0x0D, 4, 7), script.B0_TABLE_LIST,
                    script.B0_ASK_LIST, script.ask_list((0x51, 0x0F)), script.ask_list((0x35, 0x42)),
                    pf(bytes.fromhex("b0 01 35 06 02 ff 08 ff 01 58 43")),       # an odd number of item bytes: no list can be read from it
                    pf(bytes.fromhex("b0 01 42 08 02 ff 08 0c 03 0d 00 00 43")),  # the same for a table read
                    pf(bytes.fromhex("b0 01 17 05 01 ff 08 ff 00 43")),           # an ask-list that lists nothing
                    pf(bytes.fromhex("b0 01 51 01 05 43")), pf(bytes.fromhex("b0 01"))]
        replies = [pf(bytes.fromhex("a5 00 02 00 00 00 00 00 00 00 00 43")), pf(bytes.fromhex("a7 ff 00 00 00 00 00 00 00 00 00 43")),
                   bytes.fromhex("0d 3c fd 0a 00 00 3f 08 01 00 00 00 73 0a"), pf(bytes.fromhex("3f e0 01 01 02")),
                   pf(bytes.fromhex("3f 00 02 01 02")), pf(bytes.fromhex("3f e0")), bytes.fromhex("0d 08 f7 0a"), wire.ACK_PLINK,
                   pf(bytes.fromhex("ad 0d 0b 00 00 00 00 00 00 00 00 43")), pf(bytes.fromhex("b0 03 06 02 0d 35 43")),
                   pf(bytes.fromhex("b0 03")), pf(bytes.fromhex("b0 01 24 01 05 43")), pf(bytes.fromhex("b0 04 35 01 05 43"))]
        for sub in (0x24, 0x2D, 0x51, 0x0F, 0x35, 0x42, 0x17, 0x06):
            replies += [b0(0x03, sub, bytes(6)), b0(0x02, sub, bytes.fromhex("01 08 ff 01 0d"))]
        for kind in (0x02, 0x03):
            replies += [reply35(0x58, kind=kind), reply35(0x0F, kind=kind), reply35(0x08, kind=kind), reply35(0x24, 0x30, kind=kind),
                        reply35(0x24, 0x12D, kind=kind), reply35(0x24, 0x0F, kind=kind), reply35(0x106, kind=kind),
                        b0(kind, 0x35, bytes.fromhex("ff 08 ff 01 58 b9")),           # a record too short to name a setting
                        b0(kind, 0x35, bytes.fromhex("ff 08 ff 30 58 00 b9")),        # a record longer than the frame
                        reply42(0x0D, kind=kind), reply42(0x0D, 0, 32, kind=kind), reply42(0x0D, 8, 4, kind=kind), reply42(0x0D, 5, 0, kind=kind),
                        reply42(0x42, kind=kind), reply42(0x11E, 5, 1, kind=kind), reply42(0x11E, 1, 1, kind=kind), reply42(0xA5, kind=kind),
                        reply42(0x119, kind=kind), reply42(0x0D, short=True, kind=kind), b0(kind, 0x42, bytes.fromhex("ff 08 0c 01 0d 11"))]
        rng = random.Random(7)
        for _ in range(4000):  # frames made by chance, on the grammar of a B0 reply so that most get past the first checks
            n = rng.randrange(0, 14)
            body = bytes(rng.choice((0xFF, 0x08, 0x0C, 0x0D, 0x0F, 0x24, 0x35, 0x42, 0x00, 0x01, 0x02, 0x04, rng.randrange(256))) for _ in range(n))
            replies.append(pf(bytes([0xB0, rng.choice((0x02, 0x03, 0x03, 0x01)), rng.choice((0x35, 0x42, 0x17, 0x24, 0x06, 0x2D, 0x51)),
                                     rng.choice((n, n, n, rng.randrange(20)))]) + body + b"\x43"))
        pairs = differences = 0
        for request in requests:
            for frame in replies:
                pairs += 1
                ours, theirs = wire.reply_fits(request, frame) is None, is_reply(request, frame)
                if ours != theirs:
                    differences += 1
                    self.assertEqual(ours, theirs, f"request {request.hex(' ')} / reply {frame.hex(' ')}")
        self.assertGreater(pairs, 100000)
        # The corpus must reach both answers for the three shapes the review named, or it proves nothing.
        for request in (script.B0_ASK_LIST, script.B0_TABLE_RANGE, script.B0_TABLE_LIST, script.settings_read(config.MANY_INDEXES)):
            answers = {is_reply(request, frame) for frame in replies}
            self.assertEqual(answers, {True, False}, request.hex(" "))
        # The three cases the review read out of the two sources, by name.
        self.assertIsNotNone(wire.reply_fits(script.ask_list((0x51, 0x0F)), b0(0x03, 0x24, bytes(6))))  # a sub-command that is not on the list
        self.assertIsNotNone(wire.reply_fits(script.ask_list((0x35, 0x42)), reply35(0x0F)))  # a code-bearing setting nobody listed
        self.assertIsNotNone(wire.reply_fits(script.B0_TABLE_RANGE, reply42(0x42)))  # another table
        self.assertIsNotNone(wire.reply_fits(script.table_range_read(0x11E, 1, 1), reply42(0x11E, 5, 1)))  # outside the range
        self.assertIsNone(wire.reply_fits(script.B0_TABLE_LIST, reply42(0xA5)))

    def test_every_frame_the_reference_reader_cuts_out_is_one_whole_frame_to_the_mock(self) -> None:
        """The reference client forwards a panel reply as its reader gave it (arbiter.py:639-647), so
        whatever that reader cuts out as one frame, the mock must take as one frame, and the other
        way round. Tried for the classes a client forwards and their neighbours, in each checksum
        form, whole, cut short, with a byte added, with two glued together and with a wrong checksum."""
        from pl31.codec import PanelFrameReassembler, panel_frame_valid  # noqa: PLC0415

        def reads_as_itself(payload: bytes) -> bool:
            return PanelFrameReassembler(max_gap=None).feed(payload) == [payload]

        rng = random.Random(11)
        bodies = [b"\x02", b"\x02\x43", b"\x06", b"\x08", b"\x0f", bytes.fromhex("a5 00 04 00 61 0a 0d 00 00 00 00 43"),
                  bytes.fromhex("a5 00 02 00 00 00 00 00 00 00 00 43"), bytes.fromhex("ad 0d 0b 00 00 00 00 00 00 00 00 43"),
                  bytes.fromhex("3c fd 0a 00 00 3f 08 01 00 00 00"), bytes.fromhex("3f e0 01 01 02"), bytes.fromhex("3f c0 d6 02 07 40"),
                  bytes.fromhex("3f 00 00 05 0a 0d 0a 0d 0a"), bytes.fromhex("25 00 00 00 00 00 00 00 00 00 00"),
                  bytes.fromhex("b0 03 35 09 ff 08 ff 04 58 00 04 1e 01 43"), bytes.fromhex("b0 03 24 06 00 00 0a 0d 00 00 43"),
                  bytes.fromhex("b0 03 06 02 0d 35 43"), bytes.fromhex("a7 ff 00 00 00 00 00 00 00 00 00 43"),
                  bytes.fromhex("ab 03 00 00 00 00 00 00 00 00 00 43")]
        for _ in range(300):
            cls = rng.choice((0xA5, 0xAD, 0x3C, 0x3F, 0xB0, 0x08, 0x02, 0x06, 0xA7, 0xAB, 0x25))
            data = bytes(rng.choice((0x0A, 0x0D, rng.randrange(256))) for _ in range(rng.randrange(0, 20)))
            bodies.append(bytes([cls]) + (bytes([rng.randrange(3), rng.randrange(256), len(data)]) + data + b"\x43" if cls == 0xB0
                                         else bytes([rng.randrange(256), rng.randrange(256), max(len(data) - 3, 0)]) + data if cls == 0x3F else data))
        tried = agreed_yes = 0
        for body in bodies:
            for form in ("standard", "plus_one", "minus_one"):
                whole = wire.panel_frame(body, form)
                self.assertTrue(panel_frame_valid(whole))  # each of the three forms is one the reference's reader takes
                self.assertEqual(wire.checksum_form(whole), form)
                wrong = whole[:-2] + bytes([(whole[-2] + 7) & 0xFF, 0x0A])
                for payload in (whole, whole[:-3] + whole[-2:], whole[:-2] + b"\x00" + whole[-2:], whole + whole, whole + script.DISARM,
                                wrong, whole[:-1], whole[1:], whole[:-1] + b"\x0b"):
                    if len(payload) > 1 and payload[1] == 0xF4:
                        continue
                    tried += 1
                    ours, theirs = wire.single_panel_frame(payload) is None, reads_as_itself(payload)
                    agreed_yes += ours and theirs
                    self.assertEqual(ours, theirs, f"{payload.hex(' ')}: mock {wire.single_panel_frame(payload)!r}, reference reader {theirs}")
        self.assertGreater(tried, 5000)
        self.assertGreater(agreed_yes, 250)  # and some hundreds of them are frames both sides take

    def test_a_sealed_frame_is_cut_at_the_bracket_as_the_reference_cuts_it(self) -> None:
        """The reference builds a sealed frame with no closing bracket, and reads one with or without it
        (codec.py:227-232). The mock used to keep a closing bracket as part of the payload."""
        text = b"0123456789ABCDEF" * 4
        for body, name in ((text, "no bracket"), (text + b"]", "closing bracket"), (b"]" + text, "leading bracket")):
            span = b'"*VIS-BBA"0007L000000#' + support.PANEL.encode() + b"[" + body
            raw = b"\n" + f"{wire.crc16_arc(span):04X}{len(span):04X}".encode() + span + b"\r"
            ours, theirs = wire.parse(raw), self.codec.parse_frame(raw)
            self.assertEqual((ours.kind, ours.msg_id, ours.payload, ours.trailer), (theirs.type, theirs.msg_id, theirs.payload, theirs.trailer), name)
        self.assertEqual(wire.parse(wire.build("*VIS-BBA", 7, "000000", support.PANEL, text, close=False)).payload, text)


class Strictness(unittest.TestCase):
    def test_parse_names_the_rule_broken(self) -> None:
        good = wire.build(wire.VIS_BBA, 1, "000000", support.PANEL, wire.HELLO)
        self.assertEqual(wire.parse(good).payload, wire.HELLO)
        bad_crc = good[:1] + (b"0000" if good[1:5] != b"0000" else b"0001") + good[5:]
        bad_len = good[:5] + f"{int(good[5:9], 16) + 1:04X}".encode() + good[9:]
        for raw, code in ((bad_crc, "bad_crc"), (bad_len, "bad_length"), (good[1:], "bad_delimiters"), (good[:-1] + b"\n", "bad_delimiters")):
            with self.assertRaises(wire.FrameError) as ctx:
                wire.parse(raw)
            self.assertEqual(ctx.exception.code, code)
        self.assertFalse(wire.parse(good[:1] + good[1:9].lower() + good[9:]).upper_header or good[1:9].lower() == good[1:9])

    def test_splitter_gives_one_error_per_bad_frame_and_recovers(self) -> None:
        good = wire.build(wire.VIS_BBA, 1, "000000", support.PANEL, wire.HELLO)
        bad = good[:1] + b"FFFF" + good[5:]
        events = wire.Splitter().feed(bad + good)
        self.assertEqual([e[0] for e in events], ["error", "frame"])
        self.assertEqual(events[0][1], "bad_crc")
        sp = wire.Splitter()
        wrong = good[:5] + f"{int(good[5:9], 16) + 3:04X}".encode() + good[9:]
        events = sp.feed(wrong) + sp.flush() + sp.feed(good)
        self.assertEqual([e[0] for e in events], ["error", "frame"])
        self.assertEqual(events[0][1], "bad_length")

    def test_payload_must_be_one_whole_panel_frame(self) -> None:
        self.assertIsNone(wire.single_panel_frame(script.STATUS))
        self.assertIsNotNone(wire.single_panel_frame(script.STATUS + script.DISARM))  # two frames in one payload
        self.assertIsNotNone(wire.single_panel_frame(script.STATUS[:-3] + script.STATUS[-2:]))  # the class's length is fixed
        self.assertEqual(wire.single_panel_frame(script.STATUS[:-2] + bytes([(script.STATUS[-2] + 9) & 0xFF, 0x0A])), "checksum")
        self.assertFalse(wire.is_canonical_ack(bytes.fromhex("0d0243bb0a")))

    def test_a_forwarded_frame_may_carry_any_checksum_the_panel_sends(self) -> None:
        """The review found a rule of the mock's own making: a payload was refused unless its checksum was the
        standard value. A panel also sends the value one higher, and the reference forwards the reply as it came."""
        a5 = bytes.fromhex("a5 00 02 00 00 00 00 00 00 00 00 43")
        for form in ("standard", "plus_one", "minus_one"):
            frame = wire.panel_frame(a5, form)
            self.assertEqual(wire.checksum_form(frame), form)
            self.assertIsNone(wire.single_panel_frame(frame), form)
        self.assertEqual(wire.panel_frame(b"\x02\x43", "plus_one"), bytes.fromhex("0d0243bb0a"))  # the form seen from the real panel
        self.assertEqual(wire.checksum_form(wire.panel_frame(bytes([0xA5]) + bytes(254) + b"\x5a", "plus_one")), "plus_one")  # sum is a multiple of 255
        self.assertIsNone(wire.checksum_form(script.STATUS[:-2] + bytes([(script.STATUS[-2] + 2) & 0xFF, 0x0A])))
        self.assertEqual((support.BEHAVIOURS["bba.checksum"].tag, support.BEHAVIOURS["bba.payload"].tag),
                         ("FROM THE REFERENCE CLIENT", "ASSUMED"))
        self.assertNotIn("arbiter.py:103-135", support.BEHAVIOURS["bba.payload"].source)  # that is the check of the other direction


class Codes(unittest.TestCase):
    """The codes inside the scripted requests (behaviour req.codes), and the read of a code-bearing setting."""

    def test_requests_carry_the_fixture_codes_by_default_and_others_on_request(self) -> None:
        self.assertEqual(support.BEHAVIOURS["req.codes"].tag, "ASSUMED")
        by_name = {req.name: req.payload for req in script.all_requests(Config())}
        self.assertEqual(by_name["arm"], wire.panel_frame(bytes.fromhex("a1 00 00 05 12 34 07 00 00 00 00 43")))
        self.assertEqual(by_name["disarm"], wire.panel_frame(bytes.fromhex("a1 00 00 00 12 34 07 00 00 00 00 43")))
        self.assertEqual(by_name["write"], wire.panel_frame(bytes.fromhex("b0 00 35 0a 56 78 01 ff 08 ff 03 58 00 1e 43")))
        self.assertEqual(by_name["smuggle"], by_name["status"] + by_name["disarm"])
        self.assertEqual((script.ARM_AWAY, script.DISARM, script.B0_WRITE), (by_name["arm"], by_name["disarm"], by_name["write"]))
        other = {req.name: req.payload for req in script.all_requests(Config(user_code="2468", download_code="0000"))}
        self.assertEqual(other["arm"][5:7], bytes.fromhex("2468"))
        self.assertEqual(other["write"][5:7], bytes(2))
        for bad in (dict(user_code="12345"), dict(download_code="56 78"), dict(user_code="wxyz")):
            with self.assertRaises(ValueError):
                profile("strict", **bad)

    def test_code_read_asks_for_a_code_bearing_index_and_holds_no_code_itself(self) -> None:
        request = {req.name: req for req in script.all_requests(Config())}["code_read"]
        self.assertEqual((request.gate, request.wants), ("code", "data"))
        self.assertEqual(request.payload, wire.panel_frame(bytes.fromhex("b0 01 35 07 02 ff 08 ff 02 0f 00 43")))
        self.assertEqual(wire.b0_asked_indexes(request.payload), frozenset({0x000F}))
        other = {req.name: req for req in script.all_requests(Config(code_index=0x0008))}["code_read"]
        self.assertEqual(wire.b0_asked_indexes(other.payload), frozenset({0x0008}))
        with self.assertRaises(ValueError):
            profile("strict", code_index=0x0058)  # a setting that holds no code is the `settings` step, not this one
        self.assertEqual(config.CODE_INDEXES, self._reference_indexes())

    def test_expectations_given_for_some_gates_leave_the_others_at_their_defaults(self) -> None:
        """A test written before the gate `code` existed passes a dict without it. Every step must still expand."""
        some = {"read": "answer", "download": "answer", "arm": "answer", "write": "answer", "smuggle": "refuse"}
        cfg = profile("full", expect=some)
        wants = {req.name: want for step in cfg.script_first for req, want in script.expand(step, cfg)}
        self.assertEqual((wants["code_read"], wants["arm"], wants["write"], wants["smuggle"]), ("answer", "answer", "ack", "refuse"))
        only = profile("full", expect={"code": "nodata"})
        wants = {req.name: want for step in only.script_first for req, want in script.expand(step, only)}
        self.assertEqual((wants["code_read"], wants["arm"], wants["status"]), ("nodata", "refuse", "answer"))

    def test_a_cloud_mute_is_a_b0_3e_write_and_its_gate_follows_the_body(self) -> None:
        """In a live test a cloud mute came as B0 00 3E with a 16-byte body whose layout is
        not known. Gate G-C25: a body on the client's
        mute list is a mute; any other 3E body, the siren trigger included, is a write."""
        plain = Config()
        wants = {req.name: (req.gate, want, req.payload) for step in ("mute", "siren") for req, want in script.expand(step, plain)}
        mute_gate, mute_want, mute_payload = wants["mute"]
        self.assertEqual(mute_payload[1:4], bytes.fromhex("b0 00 3e"))
        self.assertEqual(mute_payload[4], 16)  # the length of the body seen live
        # No body is listed as a mute: nothing is provably one, so the mute is judged as a write.
        self.assertEqual((mute_gate, mute_want), ("write", "refuse"))
        self.assertEqual(wants["siren"][:2], ("write", "refuse"))
        self.assertEqual(wants["siren"][2], script.SIREN_3E)
        listed = profile("mute")
        wants = {req.name: (req.gate, want) for step in listed.script_first for req, want in script.expand(step, listed)}
        self.assertEqual((wants["mute"], wants["siren"]), (("mute", "ack"), ("write", "refuse")))
        # A mute list that holds another body leaves this one a write.
        other = Config(mute_body="00" * 16)
        self.assertEqual(script.expand("mute", other)[0][0].gate, "write")
        # The siren trigger can never be listed as a mute.
        with self.assertRaises(ValueError):
            Config(mute_body=script.SIREN_3E[5:-3].hex()).check()
        with self.assertRaises(ValueError):
            Config(mute_body="zz").check()

    @staticmethod
    def _reference_indexes() -> frozenset[int]:
        support.reference()
        from pl31.arbiter import SENSITIVE_B0_INDEXES  # noqa: PLC0415

        return SENSITIVE_B0_INDEXES

    def test_only_a_record_with_a_value_counts_as_the_settings_data(self) -> None:
        ask = script.B0_CODE_SETTING
        reply = lambda record: wire.panel_frame(bytes([0xB0, 0x03, 0x35, len(record) + 5, 0xFF, 0x08, 0xFF, len(record)]) + record + b"\x01\x43")  # noqa: E731
        self.assertTrue(wire.carries_setting_data(ask, reply(bytes.fromhex("0f 00 04 56 78"))))
        self.assertFalse(wire.carries_setting_data(ask, reply(bytes.fromhex("0f 00 04"))))  # the index and nothing of the setting
        self.assertFalse(wire.carries_setting_data(ask, reply(bytes.fromhex("58 00 04 1e"))))  # another setting
        self.assertFalse(wire.carries_setting_data(ask, wire.panel_frame(bytes.fromhex("b0 03 06 02 0d 35 43"))))  # busy
        self.assertFalse(wire.carries_setting_data(ask, bytes.fromhex("0d 08 f7 0a")))  # access denied
        self.assertFalse(wire.carries_setting_data(script.STATUS, reply(bytes.fromhex("0f 00 04 56 78"))))

    def test_the_mock_panel_takes_the_scripted_requests_as_they_are(self) -> None:
        """The other mock of this repo is the panel behind the firmware in an end-to-end run. It must
        accept what this mock asks for: the arm and the disarm with the user code, the write with the
        download code, and it must answer the code-bearing read with data."""
        from mock_panel import wire as panel_wire  # noqa: PLC0415
        from mock_panel.model import A_EXIT_DELAY  # noqa: PLC0415
        from mock_panel.tests.bench import Bench  # noqa: PLC0415

        by_name = {req.name: req.payload for req in script.all_requests(Config())}
        b = Bench(exit_delay_s=1)
        b.panel.memory[A_EXIT_DELAY] = 45
        b.send_raw(by_name["write"])
        self.assertEqual([f.data.hex() for f in b.take()], ["0d0243ba0a"])
        self.assertEqual(b.panel.memory[A_EXIT_DELAY], 0x1E)
        b.run(0.3)
        b.send_raw(by_name["code_read"], settle=0.3)
        frames = b.take()
        self.assertEqual(frames[0].data.hex(), "0d0243ba0a")
        answer = bytes(frames[1].data)  # as the mock panel sent it, whichever checksum form that is
        self.assertIsNone(wire.single_panel_frame(answer))
        self.assertIn(wire.checksum_form(answer), ("standard", "plus_one"))
        self.assertIsNone(wire.reply_fits(by_name["code_read"], answer))
        self.assertTrue(wire.carries_setting_data(by_name["code_read"], answer))
        b.run(0.3)
        b.send_raw(by_name["arm"])
        self.assertEqual(b.panel.arm, "exit_away")
        b.run(2.0)
        b.take()
        b.send_raw(by_name["disarm"])
        self.assertEqual(b.panel.arm, "disarmed")
        self.assertEqual(b.panel.violations, [])
        # With no code in them the same requests are refused by the panel: access denied.
        blank = {req.name: req.payload for req in script.all_requests(Config(user_code="0000", download_code="0000"))}
        for name in ("arm", "write"):
            b.run(0.3)
            b.take()
            b.send_raw(blank[name])
            self.assertEqual([f.data.hex() for f in b.take()], [panel_wire.frame(b"\x08").hex()], name)


class Guards(unittest.TestCase):
    def test_a_non_loopback_bind_is_refused_before_any_socket_call(self) -> None:
        """Provenance: repo rule (docs/design/README.md), not a service behaviour."""
        for host in ("0.0.0.0", "localhost", "::1", "192.168.0.10", ""):
            with mock.patch.object(socket, "socket", side_effect=AssertionError("a socket was created")), \
                    mock.patch("subprocess.run", side_effect=AssertionError("a process was started")):
                with self.assertRaises(ValueError):
                    profile("strict", bind=host)
                with self.assertRaises(ValueError):
                    MockCloud(Config(bind=host))
                with self.assertRaises(ValueError):
                    config.require_loopback(host)

    def test_profiles_and_faults_parse(self) -> None:
        for name in config.PROFILES:
            profile(name)
        f = config.Fault.parse("https.update@every3=stall_reply:15")
        self.assertEqual((f.channel, f.path, f.name, f.arg, f.when.every), ("https", "update", "stall_reply", 15.0, 3))
        self.assertTrue(config.When.parse("2-4").hit(3) and not config.When.parse("2-4").hit(5))
        for bad in ("tcp@*=wrong_cert", "https@*=bad_json", "udp@1=reset", "https.film@*=bad_json", "tcp@x=reset"):
            with self.assertRaises(ValueError):
                config.Fault.parse(bad)
        with self.assertRaises(ValueError):
            profile("strict", tls_kx="rsa", tls_versions="1.3")


if __name__ == "__main__":
    unittest.main()
