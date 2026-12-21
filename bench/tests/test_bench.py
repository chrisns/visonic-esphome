#!/usr/bin/env python3
"""Unit tests for the bench capture tools. All data is made up; no device is opened.

    python3 -m unittest discover -s bench/tests        (from the repo root)
    python3 bench/tests/test_bench.py                  (same thing)

Standard library only. Runs on the system Python (3.9) and on Homebrew Python.
"""

from __future__ import annotations

import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

BENCH = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, BENCH)

import capture  # noqa: E402
import decode  # noqa: E402
import loopback_script  # noqa: E402
import synth  # noqa: E402
import visonic_frames as vf  # noqa: E402
import vtap_analysis as va  # noqa: E402
import vtap_format as fmt  # noqa: E402
import vtap_paths  # noqa: E402

A, B = 0, 1


def frames_of(d, wire):
    return [f.raw for f in d.frames if f.wire == wire and f.kind == "frame"]


def unframed_of(d, wire=None):
    return [f.raw for f in d.frames if f.kind == "unframed" and (wire is None or f.wire == wire)]


def a5(sub, plus_one=False):
    return vf.build(0xA5, bytes([0x00, sub, 0x33, 0, 0, 0, 0, 0, 0, 0]), plus_one=plus_one)


STATUS_REQ = vf.build(0xA2, bytes.fromhex("00003f00000000000000"))
SET_BAUD = vf.build_b0(0x00, 0x41, bytes.fromhex("aaaa01ff280c050100bbbb0005"))


class FormatTests(unittest.TestCase):
    def test_crc_known_value(self):
        self.assertEqual(fmt.crc16(b"123456789"), 0x29B1)

    def test_varint_round_trip(self):
        for value in (0, 1, 127, 128, 300, 16383, 16384, 2 ** 28 - 1, 2 ** 32 - 1):
            packed = fmt.put_varint(value)
            self.assertEqual(fmt.get_varint(packed, 0), (value, len(packed)))
        with self.assertRaises(ValueError):
            fmt.get_varint(b"\x80\x80", 0)

    def test_record_round_trip_in_any_piece_size(self):
        writer = fmt.RecordWriter()
        payloads = [bytes([i]) * (i * 7 % 200) for i in range(40)]
        for i, payload in enumerate(payloads):
            writer.emit(fmt.REC_TEXT if i % 2 else fmt.REC_EVENT, payload)
        stream = bytes(writer.out)
        for size in (1, 2, 3, 5, 64, 1000, len(stream)):
            parser = fmt.StreamParser()
            got = []
            for pos in range(0, len(stream), size):
                got += parser.feed(stream[pos : pos + size])
            got += parser.finish()
            self.assertEqual([r.payload for r in got], payloads)
            self.assertEqual([r.seq for r in got], list(range(40)))
            self.assertEqual((parser.crc_errors, parser.junk_bytes), (0, 0))

    def test_parser_resyncs_after_junk_and_damage(self):
        writer = fmt.RecordWriter()
        recs = [writer.emit(fmt.REC_TEXT, fmt.pack_text(i, "record %d" % i)) for i in range(5)]
        damaged = bytearray(recs[2])
        damaged[10] ^= 0xFF
        stream = b"boot text\r\n" + recs[0] + b"\xa5\x5a\xff junk with a sync look-alike" + recs[1] + bytes(damaged) + recs[3] + recs[4][:7]
        parser = fmt.StreamParser()
        got = parser.feed(stream)
        tail = len(parser.pending)
        got += parser.finish()
        self.assertEqual([fmt.parse_text(r.payload)[1] for r in got], ["record 0", "record 1", "record 3"])
        self.assertGreaterEqual(parser.crc_errors, 1)
        self.assertGreater(parser.junk_bytes, 20)
        self.assertEqual(tail, 7)

    def test_a_good_record_after_a_cut_off_one_is_found(self):
        writer = fmt.RecordWriter()
        first = writer.emit(fmt.REC_TEXT, fmt.pack_text(1, "x" * 100))
        second = writer.emit(fmt.REC_TEXT, fmt.pack_text(2, "the end"))
        parser = fmt.StreamParser()
        got = parser.feed(first[:20] + second) + parser.finish()
        self.assertEqual([fmt.parse_text(r.payload)[1] for r in got], ["the end"])

    def test_heartbeat_and_hello_round_trip(self):
        hb = {"t_us": 5, "records_sent": 1, "out_bytes": 2, "byte_ring_drops": 3, "edge_ring_drops": 4,
              "byte_ring_high": 5, "edge_ring_high": 6, "out_stall_ms": 7, "free_heap_min": 8,
              "wire": [dict((k, i + n) for n, k in enumerate(fmt.WIRE_STAT_KEYS)) for i in (0, 1)]}
        for w in hb["wire"]:
            w["level"] &= 0xFF
            w["flags"] &= 0xFF
        self.assertEqual(fmt.parse_heartbeat(fmt.pack_heartbeat(hb)), hb)
        hello = fmt.parse_hello(fmt.pack_hello({"t_us": 99, "fw": "vtap test", "uart_baud": (9600, 38400)}))
        self.assertEqual((hello["t_us"], hello["fw"], hello["uart_baud"], hello["tick_hz"]), (99, "vtap test", (9600, 38400), 80000000))


class FrameRuleTests(unittest.TestCase):
    def scan(self, data, complete=False):
        return vf.scan(bytes(data), complete)

    def test_short_frames(self):
        self.assertEqual(self.scan(vf.ACK), ("frame", 4, "sum"))
        self.assertEqual(self.scan(vf.ACK_PL), ("frame", 5, "sum"))
        self.assertEqual(self.scan(vf.ACK_PL_PLUS1), ("frame", 5, "sum"))
        self.assertEqual(self.scan(vf.ACK_PL[:4]), ("need", 0, ""))
        self.assertEqual(vf.checksum_form(vf.ACK_PL_PLUS1), "plus1")

    def test_fixed_length_wins_over_an_early_0a(self):
        # Body bytes equal to 0A and 0D must not end the frame.
        frame = vf.build(0xA5, bytes.fromhex("000a0d0a0a0d00000000"))
        self.assertEqual(self.scan(frame + vf.ACK), ("frame", 15, "sum"))
        ack07 = vf.build_f4(0x07, 0x00, 0x01, bytes([0x07, 0x0A, 0x01, 0x00]))
        self.assertEqual(len(ack07), 13)
        self.assertIn(0x0A, ack07[:-1])
        self.assertEqual(self.scan(ack07 + b"\x0d"), ("frame", 13, "crc"))
        ack10 = vf.build_f4(0x10, 0x00, 0x01, bytes([0x00, 0x07, 0x0A, 0x01]))
        self.assertEqual(self.scan(ack10), ("frame", 13, "crc"))
        self.assertEqual(self.scan(ack10[:12]), ("need", 0, ""))

    def test_variable_length_frames(self):
        b0 = vf.build_b0(0x03, 0x24, bytes(range(0x30)))
        self.assertEqual(self.scan(b0), ("frame", len(b0), "sum"))
        data = vf.build_f4(0x05, 0x00, 0x10, bytes([0x0A] * 0xB0))
        self.assertEqual(self.scan(data), ("frame", 9 + 0xB0, "crc"))
        bad_crc = bytearray(data)
        bad_crc[-2] ^= 1
        self.assertEqual(self.scan(bad_crc), ("frame", 9 + 0xB0, "crc-bad"))
        block = vf.build(0x3F, bytes([0x00, 0x03, 0x08]) + bytes(range(8)))
        self.assertEqual(self.scan(block), ("frame", len(block), "sum"))

    def test_wrong_checksum_is_kept_and_named(self):
        frame = bytearray(a5(4))
        frame[-2] ^= 0x10
        self.assertEqual(self.scan(frame), ("frame", 15, "sum-bad"))

    def test_unknown_type_by_checksum_and_garbage(self):
        odd = vf.build(0x77, bytes.fromhex("0102030405"))
        self.assertEqual(self.scan(odd + b"\x00" * 10), ("frame", len(odd), "by-sum"))
        self.assertEqual(self.scan(bytes.fromhex("0d00112233")), ("bad", 0, ""))
        self.assertEqual(self.scan(bytes.fromhex("0d77112233"), complete=True), ("bad", 0, ""))

    def test_class_labels_and_sides(self):
        self.assertEqual(vf.frame_class(vf.ACK_PL), "02 (5)")
        self.assertEqual(vf.frame_class(a5(4)), "a5 04")
        self.assertEqual(vf.frame_class(SET_BAUD), "b0 00 41")
        self.assertEqual(vf.class_side("a5 04"), "p")
        self.assertEqual(vf.class_side("b0 01 6a"), "m")
        self.assertEqual(vf.class_side("ab 03"), "")

    def test_b0_chunks(self):
        chunk = bytes([0xFF, 0x08, 0x03, 0x04, 1, 2, 3, 4])
        frame = vf.build_b0(0x03, 0x24, chunk + chunk + bytes([0x5C]))
        self.assertEqual([c[3] for c in vf.b0_chunks(frame)], [4, 4])
        self.assertEqual(vf.b0_chunks(vf.build_b0(0x01, 0x6A, b"")), [])


class EdgeDecodeTests(unittest.TestCase):
    def wave(self, data, baud, t0=1000.0):
        link = synth.Link(start_us=t0)
        link.send(A, baud, data)
        edges = synth._waveform(link.sends)
        return [e[0] for e in edges], [e[1] for e in edges]

    def test_every_byte_value_at_both_rates(self):
        data = bytes(range(256))
        for baud in (9600, 38400, 115200):
            times, levels = self.wave(data, baud)
            got = va.uart_decode(times, levels, va.bit_us(baud))
            self.assertEqual(bytes(g[1] for g in got), data)
            self.assertFalse(any(g[2] for g in got))
            self.assertAlmostEqual(got[1][0] - got[0][0], 10 * va.bit_us(baud), places=6)

    def test_rate_is_found_from_pulse_widths(self):
        for baud in (9600, 19200, 38400, 57600, 115200):
            times, levels = self.wave(vf.ACK_PL, baud)
            pulses = [times[i + 1] - times[i] for i in range(len(times) - 1)]
            low = [pulses[i] for i in range(len(pulses)) if levels[i] == 0]
            self.assertEqual(va.pick_rate(pulses, low, None), baud)

    def test_a_lone_zero_byte_keeps_the_previous_rate(self):
        times, levels = self.wave(b"\x00", 38400)
        pulses = [times[1] - times[0]]
        self.assertEqual(va.pick_rate(pulses, pulses, 38400), 38400)
        self.assertEqual(va.pick_rate(pulses, pulses, None), 38400)


class PipelineTests(unittest.TestCase):
    def decode(self, link, **faults):
        cap = va.load(synth.render(link, **faults))
        return cap, va.decode(cap)

    def test_baud_switch_loses_nothing(self):
        link = synth.Link()
        link.send(A, 9600, SET_BAUD)
        link.wait(8)
        link.send(B, 9600, vf.ACK_PL)
        link.wait(250)
        switch_at = link.t
        link.send(A, 38400, STATUS_REQ)
        link.wait(6)
        link.send(B, 38400, vf.ACK_PL_PLUS1)
        link.wait(10)
        link.send(B, 38400, a5(4))
        cap, d = self.decode(link)
        self.assertEqual(frames_of(d, A), link.expected[A])
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertEqual(cap.losses, [])
        # The first frame at the new rate reached the tap's UART at the old rate. It is
        # recovered from the edges, and the garbage the UART made of it is thrown out.
        first_new = [f for f in d.frames if f.wire == A and f.baud == 38400][0]
        self.assertEqual(first_new.src, "edge")
        # Edge times sit on the tap clock with one constant offset: the shortest interrupt
        # latency seen (a few microseconds). Differences between edges do not carry it.
        self.assertAlmostEqual(first_new.t0, switch_at, delta=3.0)
        self.assertAlmostEqual(first_new.t1 - first_new.t0, 15 * 10 * va.bit_us(38400), delta=0.05)
        self.assertGreater(d.merge_stats[A]["superseded"], 0)
        switch = va.baud_switches(d, A)[0]
        self.assertEqual((switch[0].baud, switch[1].baud), (9600, 38400))
        follow = [ev for ev in cap.events if ev["code"] == fmt.EV_BAUD_BY_EDGES and ev["wire"] == A]
        self.assertEqual((follow[0]["a"], follow[0]["b"]), (9600, 38400))
        self.assertGreater(follow[0]["t_us"], first_new.t1)

    def test_a_wire_that_hops_between_rates(self):
        link = synth.Link()
        restore = vf.build(0xAB, bytes.fromhex("06000000000000000000"))
        for baud in (9600, 38400, 9600, 38400, 38400, 9600):
            link.send(A, baud, restore)
            link.wait(60)
        cap, d = self.decode(link)
        self.assertEqual(frames_of(d, A), link.expected[A])
        self.assertEqual([f.baud for f in d.frames], [9600, 38400, 9600, 38400, 38400, 9600])
        self.assertEqual(unframed_of(d), [])

    def test_edge_overflow_is_reported_and_filled_from_the_uart(self):
        link = synth.Link()
        link.send(B, 9600, a5(2))
        link.wait(50)
        t = link.t
        link.send(B, 9600, a5(4))
        link.wait(50)
        link.send(B, 9600, a5(6))
        cap, d = self.decode(link, drop_edges=[(t + 3000, t + 9000)])
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertTrue(any("dropped" in text and "edges" in text for text in cap.losses))
        hit = [f for f in d.frames if f.wire == B][1]
        self.assertEqual(hit.src, "uart")
        self.assertGreater(d.merge_stats[B]["uart_filled"], 0)

    def test_byte_overflow_is_reported_and_the_edges_still_have_it(self):
        link = synth.Link()
        t = link.t
        link.send(B, 9600, a5(4))
        cap, d = self.decode(link, drop_uart=[(t, t + 9000)])
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertTrue(any("dropped" in text and "UART bytes" in text for text in cap.losses))
        self.assertEqual(d.frames[0].src, "mixed")

    def test_a_silently_lost_edge_is_noticed(self):
        link = synth.Link()
        t = link.t
        link.send(B, 38400, a5(4))
        cap, d = self.decode(link, initial_baud=38400, lose_edge_after=[t + 700])
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertTrue(d.bursts[B][0].suspect)
        self.assertEqual(d.frames[0].src, "uart")

    def test_corrupted_records_are_counted_and_located(self):
        link = synth.Link()
        t = link.t
        link.send(B, 38400, a5(2))
        link.wait(400)
        t2 = link.t
        link.send(B, 38400, a5(4))
        link.wait(400)
        link.send(B, 38400, a5(6))
        cap, d = self.decode(link, initial_baud=38400, corrupt=[(fmt.REC_BYTES, t), (fmt.REC_EDGES, t2)])
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertGreaterEqual(cap.crc_errors, 2)
        self.assertEqual(len(cap.seq_gaps), 2)
        totals = va.transit_totals(cap)
        self.assertIn((B, "bytes"), totals)
        self.assertIn((B, "edges"), totals)
        self.assertNotIn((A, "bytes"), totals)
        # Each loss is pinned to the stretch between two heartbeats that holds it.
        lost_bytes = [x for x in cap.transit if x["path"] == "bytes"][0]
        self.assertLessEqual(lost_bytes["t0"], t + 2000)
        self.assertGreaterEqual(lost_bytes["t1"], t)
        self.assertLess(lost_bytes["t1"] - lost_bytes["t0"], 300000)

    def test_a_dropped_record_is_seen_in_the_sequence_numbers(self):
        link = synth.Link()
        t = link.t
        link.send(B, 38400, a5(2))
        cap, d = self.decode(link, initial_baud=38400, drop_records=[(fmt.REC_EDGES, t)])
        self.assertEqual(cap.crc_errors, 0)
        self.assertEqual(len(cap.seq_gaps), 1)
        self.assertEqual(frames_of(d, B), link.expected[B])

    def test_split_frame(self):
        link = synth.Link()
        frame = vf.build_b0(0x03, 0x24, bytes(range(0x40)))
        link.send(B, 38400, frame, pause_at=20, pause_us=7000)
        link.wait(30)
        link.send(B, 38400, a5(4))
        cap, d = self.decode(link, initial_baud=38400)
        self.assertEqual(frames_of(d, B), [frame, a5(4)])
        self.assertAlmostEqual(d.frames[0].gap_in, 7000.0, delta=1.0)
        self.assertEqual(len([b for b in d.bursts[B]]), 3)   # the pause splits the frame into two bursts

    def test_a_part_frame_that_goes_stale_is_reported(self):
        link = synth.Link()
        link.send(B, 38400, a5(4)[:9], expect=False)
        link.wait(2500)
        link.send(B, 38400, a5(6))
        cap, d = self.decode(link, initial_baud=38400)
        self.assertEqual(frames_of(d, B), [a5(6)])
        self.assertEqual(unframed_of(d, B), [a5(4)[:9]])

    def test_junk_and_garbage_between_frames_is_reported(self):
        link = synth.Link()
        link.send(B, 38400, a5(2))
        link.wait(20)
        link.send(B, 38400, bytes.fromhex("ff0d00aa55"), expect=False)
        link.wait(20)
        link.send(B, 38400, a5(4))
        cap, d = self.decode(link, initial_baud=38400)
        self.assertEqual(frames_of(d, B), [a5(2), a5(4)])
        self.assertEqual(b"".join(unframed_of(d, B)), bytes.fromhex("ff0d00aa55"))
        total = sum(len(f.raw) for f in d.frames)
        self.assertEqual(total, 15 + 5 + 15)   # every byte on the wire is in the output

    def test_no_edge_capture_falls_back_to_the_uart(self):
        link = synth.Link()
        for _ in range(2):
            link.send(B, 9600, a5(2))
            link.wait(100)
        for sub in (2, 4, 6, 2, 4):
            link.send(B, 38400, a5(sub))
            link.wait(100)
        cap, d = self.decode(link, edges_on=False)
        got = frames_of(d, B)
        # Without edges the tap needs two garbled bursts to notice the new rate. Those two
        # are lost as frames, and what the UART made of them is reported as unframed bytes.
        self.assertEqual(got, link.expected[B][:2] + link.expected[B][4:])
        self.assertTrue(unframed_of(d, B))
        self.assertEqual([ev["b"] for ev in cap.events if ev["code"] == fmt.EV_BAUD_BY_ERRORS], [38400])
        self.assertTrue(all(f.src == "uart" for f in d.frames))
        lines = decode.summary_lines(d)
        self.assertTrue(any(l.startswith("[timing.edges] no edge records") for l in lines))

    def test_a_wire_held_low_does_not_disturb_the_rest(self):
        # Wire A is dead (the module is unplugged), then comes back. Wire B carries on.
        link = synth.Link()
        link.send(B, 38400, a5(2))
        link.wait(50)
        start = link.t
        link.hold_low(A, 4000)
        link.t = start + 1000000.0
        link.send(B, 38400, a5(4))
        link.t = start + 4000000.0
        link.wait(200)
        link.send(A, 38400, STATUS_REQ)
        link.wait(8)
        link.send(B, 38400, vf.ACK_PL)
        cap, d = self.decode(link, initial_baud=38400)
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertEqual(frames_of(d, A), [STATUS_REQ])
        # What the UART made of the dead line is reported as bytes that fit no frame.
        self.assertEqual(unframed_of(d, A), [b"\x00"])
        self.assertEqual(d.unknown_bursts[A], 2)   # the fall and the rise: edges with no rate
        quiet = [s for s in va.silences(d, 2e6) if s[0] == "tx"]
        self.assertTrue(quiet and any(f.cls == "a5 04" for f in quiet[0][3]))

    def test_tap_restart_keeps_time_moving_forward(self):
        link = synth.Link()
        link.send(B, 38400, a5(2))
        link.wait(1500)
        link.send(B, 38400, a5(4))
        cap, d = self.decode(link, initial_baud=38400, restart_at=3000000.0)
        self.assertEqual(len(cap.restarts), 1)
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertGreater(d.frames[1].t0, d.frames[0].t1)
        self.assertTrue(any("restarted" in text for text in cap.losses))

    def test_swapped_wires_are_recognised(self):
        link = synth.Link()
        link.send(B, 38400, STATUS_REQ)    # the master's request on wire B
        link.wait(8)
        link.send(A, 38400, vf.ACK_PL)
        link.wait(10)
        link.send(A, 38400, a5(4))         # the panel's status on wire A
        cap, d = self.decode(link, initial_baud=38400)
        self.assertEqual(d.roles, ["panel", "master"])
        self.assertEqual([f.dir for f in d.frames], ["tx", "rx", "rx"])
        self.assertIn("SWAPPED", d.role_note)

    def test_ack_latency_and_reply_time(self):
        link = synth.Link()
        for _ in range(5):
            link.send(A, 38400, STATUS_REQ)
            link.wait(4.2)
            link.send(B, 38400, vf.ACK_PL)
            link.wait(31)
            link.send(B, 38400, a5(4))
            link.wait(2.5)
            link.send(A, 38400, vf.ACK_PL)
            link.wait(500)
        cap, d = self.decode(link, initial_baud=38400)
        acks = va.ack_latency(d)
        for value in acks[("tx", "a2")]["lat"]:
            self.assertAlmostEqual(value, 4200.0, delta=1.0)
        for value in acks[("rx", "a5 04")]["lat"]:
            self.assertAlmostEqual(value, 2500.0, delta=1.0)
        self.assertEqual(acks[("tx", "a2")]["unacked"], 0)
        replies = va.reply_times(d)[("tx", "a2", "a5 04")]
        self.assertEqual(len(replies), 5)
        self.assertAlmostEqual(replies[0], 4200.0 + 5 * 10 * va.bit_us(38400) + 31000.0, delta=1.0)
        self.assertEqual(len(va.cadence(d)[("tx", "a2")]), 4)

    def test_image_sequence(self):
        stream, link, facts = synth.selftest_stream()
        d = va.decode(va.load(stream))
        image = va.images(d)[0]
        self.assertTrue(image.complete)
        self.assertIs(image.crc_ok, True)
        self.assertEqual((image.zone, image.capture_id, image.image_id, image.last), (7, 0x0A, 1, True))
        self.assertEqual(len(image.data_frames), 3)
        self.assertAlmostEqual(image.ack07.t0 - image.data_frames[-1].t1, 130000.0, delta=1.0)
        self.assertAlmostEqual(image.panel_ack.t0 - image.ack07.t1, synth.ACK_DELAY_MS * 1000, delta=1.0)
        self.assertEqual(image.after10.cls, "f4 01")

    def test_full_selftest_stream(self):
        stream, link, facts = synth.selftest_stream()
        cap = va.load(stream)
        d = va.decode(cap)
        self.assertEqual(frames_of(d, A), link.expected[A])
        self.assertEqual(frames_of(d, B), link.expected[B])
        self.assertEqual(unframed_of(d), [facts["junk"]])
        self.assertIn(facts["odd_frame"], frames_of(d, B))
        self.assertEqual([m["label"] for m in cap.markers], [m[1] for m in link.markers])
        self.assertEqual(sum(d.merge_stats[w]["disagree"] for w in (A, B)), 0)
        self.assertEqual(va.overlaps(d), 1)

    def test_clean_capture_is_called_clean(self):
        link, _facts = synth.selftest_link()
        cap = va.load(synth.render(link))
        d = va.decode(cap)
        self.assertEqual(cap.losses, [])
        self.assertEqual(cap.transit, [])
        lines = decode.summary_lines(d, "clean")
        self.assertTrue(any(l.startswith("[integrity.verdict] CLEAN") for l in lines))
        # Edge times are exact, so the measured interrupt latency is the modelled one.
        self.assertLess(va.spread(d.edge_latency)["med"], 10.0)
        for baud, s in va.uart_lag(d).items():
            self.assertLess(abs(s["med"]), 10.0)

    def test_summary_tags_and_payload_switch(self):
        stream, link, facts = synth.selftest_stream()
        d = va.decode(va.load(stream))
        plain = decode.summary_lines(d, "x")
        self.assertTrue(all(l.startswith("[") and "] " in l for l in plain))
        tags = set(l[1 : l.index("]")] for l in plain)
        for want in ("integrity.verdict", "integrity.records", "wires", "baud.A", "baud.switch.A", "baud.command",
                     "frames.M>P", "frames.P>M", "unframed", "ack.M>P.a2", "ack.P>M.a5-04", "gap.M>P.turn",
                     "image.0", "image.ack07", "image.ack10", "silence.0", "marker.0", "q.b0-24", "q.first.M>P",
                     "timing.edges", "timing.uart.38400"):
            self.assertIn(want, tags)
        body = "\n".join(plain)
        self.assertNotIn(SET_BAUD.hex(), body)                       # no frame bytes unless asked for
        self.assertIn(SET_BAUD.hex(), "\n".join(decode.summary_lines(d, "x", payload=True)))

    def test_trace_is_flat_json_lines(self):
        stream, link, facts = synth.selftest_stream()
        d = va.decode(va.load(stream))
        lines = [json.loads(json.dumps(obj)) for obj in decode.trace_lines(d, "x")]
        self.assertEqual((lines[0]["schema"], lines[0]["kind"]), (1, "bench_trace"))
        for obj in lines:
            for value in obj.values():
                self.assertIsInstance(value, (str, int, bool))
        body = lines[1:]
        self.assertTrue(all(set(("t_ms", "ch", "dir", "hex")) <= set(obj) for obj in body))
        self.assertTrue(all(obj["ch"] in ("panel", "note") and obj["dir"] in ("tx", "rx") for obj in body))
        self.assertEqual([obj["t_us"] for obj in body], sorted(obj["t_us"] for obj in body))
        panel = [obj for obj in body if obj["ch"] == "panel"]
        self.assertEqual([bytes.fromhex(o["hex"]) for o in panel if o["wire"] == "A"], link.expected[A])
        self.assertEqual(len([o for o in body if o.get("note") == "marker"]), 4)
        self.assertEqual(len([o for o in body if o.get("note") == "unframed"]), 1)


class DocumentTests(unittest.TestCase):
    """The runbook and the question list point at summary tags. Those tags must exist."""

    FAMILIES = ("frames.M>P.", "frames.P>M.", "ack.M>P.", "ack.P>M.", "reply.M>P.", "reply.P>M.", "reply.b0.",
                "cadence.M>P.", "cadence.P>M.", "baud.switch.", "integrity.tap.", "timing.uart.", "integrity.")

    def test_every_tag_in_the_documents_is_one_the_decoder_prints(self):
        import re

        stream, _link, _facts = synth.selftest_stream()
        d = va.decode(va.load(stream))
        printed = set(l[1 : l.index("]")] for l in decode.summary_lines(d, "x", payload=True))
        missing = []
        for name in ("README.md", "QUESTIONS.md"):
            with open(os.path.join(BENCH, name)) as handle:
                text = handle.read()
            for tag in re.findall(r"`\[([a-zA-Z0-9.<>*\- ]+)\]`", text):
                probe = tag.replace("<N>", "0").replace("N", "0") if ".N" in tag or "<N>" in tag else tag
                probe = probe.replace(".*", ".").replace("*", "")
                family = next((f for f in self.FAMILIES if probe.startswith(f)), None)
                if "<class>" in probe or "<cmd>" in probe:
                    probe = probe[: probe.index("<")]
                    found = any(p.startswith(probe) for p in printed)
                elif probe in printed or any(p.startswith(probe) for p in printed):
                    found = True
                else:
                    found = family is not None and any(p.startswith(family) for p in printed)
                if not found:
                    missing.append("%s: [%s]" % (name, tag))
        self.assertEqual(missing, [])

    def test_no_long_dashes_in_the_kit(self):
        bad = []
        for root, dirs, files in os.walk(BENCH):
            dirs[:] = [x for x in dirs if x not in (".esphome", "__pycache__")]
            for name in files:
                if name.endswith((".py", ".md", ".h", ".cpp", ".yaml")):
                    with open(os.path.join(root, name), encoding="utf-8") as handle:
                        text = handle.read()
                    if "\u2014" in text or "\u2013" in text:
                        bad.append(name)
        self.assertEqual(bad, [])


class LoopbackTests(unittest.TestCase):
    def test_header_matches_the_script(self):
        with open(loopback_script.HEADER_PATH) as handle:
            self.assertEqual(handle.read(), loopback_script.render_header(),
                             "run: python3 bench/loopback_script.py --write-header")

    def test_script_frames_are_all_valid(self):
        for name, frames in loopback_script.expected_frames().items():
            for _step, _baud, frame in frames:
                status, length, _how = vf.scan(frame, complete=True)
                self.assertEqual((status, length), ("frame", len(frame)))

    def test_healthy_loopback_passes(self):
        ok, lines = decode.loopback_check(va.decode(va.load(synth.loopback_stream())))
        self.assertTrue(ok, "\n".join(lines))

    def test_broken_loopback_fails(self):
        for faults in ({"drop_edges": [(4000000, 4100000)], "drop_uart": [(4000000, 4100000)]},
                       {"edges_on": False},
                       {"corrupt": [(fmt.REC_BYTES, 4000000)]}):
            ok, lines = decode.loopback_check(va.decode(va.load(synth.loopback_stream(**faults))))
            self.assertFalse(ok, str(faults))
        # The capture build (no test transmitter) must not pass as a loopback capture.
        link, _facts = synth.selftest_link()
        ok, _lines = decode.loopback_check(va.decode(va.load(synth.render(link))))
        self.assertFalse(ok)


class RecorderTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="vtap-test-")
        self.now = 1000.0

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def recorder(self):
        return capture.Recorder(os.path.join(self.dir, "t.vtap"), "unit test", clock=lambda: self.now)

    def test_host_records_never_split_a_tap_record(self):
        stream, link, facts = synth.selftest_stream()
        rec = self.recorder()
        pos = 0
        k = 0
        while pos < len(stream):
            n = (13, 1, 250, 4, 77)[k % 5]
            rec.feed(stream[pos : pos + n])
            pos += n
            k += 1
            self.now += 0.05
            if k % 50 == 0:
                rec.marker("marker %d" % k)
            rec.tick()
        rec.close()
        with open(rec.path, "rb") as handle:
            data = handle.read()
        parser = fmt.StreamParser()
        records = parser.feed(data) + parser.finish()
        mine = [r for r in records if r.rtype in (fmt.HOST_START, fmt.HOST_CLOCK, fmt.HOST_END)
                or (r.rtype == fmt.HOST_MARKER and b"marker " in r.payload and r.payload[17:].startswith(b"marker "))]
        self.assertGreater(len([r for r in mine if r.rtype == fmt.HOST_MARKER]), 3)
        self.assertGreater(len([r for r in mine if r.rtype == fmt.HOST_CLOCK]), 1)
        stripped = bytearray(data)
        for r in sorted(mine, key=lambda r: -r.offset):
            del stripped[r.offset : r.offset + len(r.payload) + fmt.OVERHEAD]
        self.assertEqual(bytes(stripped), stream)
        # The same faults are found in the recorded file as in the stream itself.
        self.assertEqual(parser.crc_errors, va.load(stream).crc_errors)
        self.assertEqual(os.stat(rec.path).st_mode & 0o777, 0o600)

    def test_marker_times_follow_the_tap_clock(self):
        rec = self.recorder()
        writer = fmt.RecordWriter()
        rec.feed(writer.emit(fmt.REC_HEARTBEAT, fmt.pack_heartbeat({"t_us": 5000000, "wire": [{}, {}]})))
        self.now += 0.5
        rec.marker("half a second later")
        self.now += 10.0
        rec.marker("  tap silent  ")
        rec.marker("   ")
        rec.close()
        cap = va.load(rec.path)
        self.assertEqual([m["label"] for m in cap.markers], ["half a second later", "tap silent"])
        self.assertEqual(cap.markers[0]["dev_us"], 5500000)
        self.assertTrue(cap.markers[0]["dev_valid"])
        self.assertFalse(cap.markers[1]["dev_valid"])

    def test_status_line_shows_wires_rates_and_losses(self):
        rec = self.recorder()
        writer = fmt.RecordWriter()
        wires = [{"uart_baud": 9600, "bytes": 120, "flags": 1, "level": 0},
                 {"uart_baud": 38400, "bytes": 4500, "fifo_ovf": 2, "flags": 1, "level": 1}]
        rec.feed(writer.emit(fmt.REC_HELLO, fmt.pack_hello({"t_us": 1})))
        rec.feed(writer.emit(fmt.REC_HEARTBEAT, fmt.pack_heartbeat({"t_us": 2, "byte_ring_drops": 7, "wire": wires})))
        status = rec.status()
        self.assertIn("A 9600 baud 120 B LOW", status)
        self.assertIn("B 38400 baud 4500 B idle-hi", status)
        self.assertIn("byte-ring 7", status)
        self.assertIn("uart-fifo 2", status)
        self.now += 5
        self.assertIn("TAP SILENT", rec.status())
        rec.close()

    def test_live_transit_check(self):
        rec = self.recorder()
        writer = fmt.RecordWriter()
        builder = fmt.BytesBuilder(writer, 0)

        def heartbeat(sent):
            return writer.emit(fmt.REC_HEARTBEAT, fmt.pack_heartbeat({"t_us": sent, "wire": [{"sent_bytes": sent}, {}]}))

        rec.feed(heartbeat(0))
        for i in range(5):
            builder.add(1000 + i * 300, i, 0)
        builder.flush()
        rec.feed(bytes(writer.out[-(9 + 5 * 3 + fmt.OVERHEAD):]))
        rec.feed(heartbeat(5))
        self.assertEqual(rec.transit, 0)
        rec.feed(heartbeat(9))          # the tap sent four more bytes that never arrived
        self.assertEqual(rec.transit, 4)
        self.assertIn("lost-in-transit 4", rec.status())
        rec.close()

    def test_capture_name(self):
        name = capture.capture_name("Arm away / test!", when=0)
        self.assertTrue(name.startswith("vtap-") and name.endswith("-Arm-away---test.vtap"), name)
        self.assertTrue(capture.capture_name("", when=0).endswith(".vtap"))

    def test_list_devices_only_reads_names(self):
        open(os.path.join(self.dir, "cu.usbserial-0001"), "w").close()
        found = capture.list_devices((os.path.join(self.dir, "cu.usbserial*"), os.path.join(self.dir, "cu.usbmodem*")))
        self.assertEqual(found, [os.path.join(self.dir, "cu.usbserial-0001")])


class OutputFolderTests(unittest.TestCase):
    def fake_git(self, top, ignored):
        def git(args, cwd):
            if args[0] == "rev-parse":
                return (0, top) if top else (128, "")
            if args[0] == "check-ignore":
                return (0 if ignored else 1, "")
            return 1, ""
        return git

    def test_rules(self):
        base = tempfile.mkdtemp(prefix="vtap-paths-")
        try:
            self.assertTrue(vtap_paths.check_output_dir(os.path.join(base, "new"), self.fake_git(None, False))[0])
            self.assertTrue(vtap_paths.check_output_dir(base, self.fake_git(base, True))[0])
            allowed, reason = vtap_paths.check_output_dir(base, self.fake_git(base, False))
            self.assertFalse(allowed)
            self.assertIn("not git-ignored", reason)
            # No git program, but a .git entry above: cannot be verified, so refused.
            os.mkdir(os.path.join(base, ".git"))
            self.assertFalse(vtap_paths.check_output_dir(os.path.join(base, "sub"), lambda args, cwd: (None, ""))[0])
            self.assertFalse(vtap_paths.check_output_dir(os.path.join(base, "sub"), self.fake_git(None, False))[0])
        finally:
            shutil.rmtree(base, ignore_errors=True)

    def test_this_repo(self):
        repo = os.path.dirname(BENCH)
        if not os.path.exists(os.path.join(repo, ".git")) or shutil.which("git") is None:
            self.skipTest("not in the git work tree, or no git")
        self.assertFalse(vtap_paths.check_output_dir(BENCH)[0])
        self.assertFalse(vtap_paths.check_output_dir(os.path.join(repo, "docs"))[0])
        self.assertTrue(vtap_paths.check_output_dir(os.path.join(BENCH, "out", "captures"))[0])   # out/ is ignored
        with self.assertRaises(PermissionError):
            vtap_paths.require_output_dir(BENCH)

    def test_decode_refuses_to_write_beside_a_capture_in_the_repo(self):
        repo = os.path.dirname(BENCH)
        if not os.path.exists(os.path.join(repo, ".git")) or shutil.which("git") is None:
            self.skipTest("not in the git work tree, or no git")
        work = tempfile.mkdtemp(prefix="vtap-decode-")
        try:
            path = os.path.join(work, "x.vtap")
            link, _facts = synth.selftest_link()
            with open(path, "wb") as handle:
                handle.write(synth.render(link))
            out = io.StringIO()
            err = io.StringIO()
            old = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = out, err
            try:
                refused = decode.main([path, "--out", BENCH])
                written = decode.main([path])
            finally:
                sys.stdout, sys.stderr = old
            self.assertEqual(refused, 2)
            self.assertEqual(written, 0)
            self.assertTrue(os.path.exists(os.path.join(work, "x.summary.txt")))
            self.assertTrue(os.path.exists(os.path.join(work, "x.trace.jsonl")))
            self.assertFalse(os.path.exists(os.path.join(BENCH, "x.summary.txt")))
        finally:
            shutil.rmtree(work, ignore_errors=True)


class FirmwarePackerTests(unittest.TestCase):
    """Build the firmware's own packer on the Mac and compare it with the Python twin."""

    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.mkdtemp(prefix="vtap-host-")
        cls.binary = os.path.join(cls.work, "pack_test")
        compiler = shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
        source = os.path.join(BENCH, "firmware", "host_test", "pack_test.cpp")
        cls.built = False
        if compiler:
            done = subprocess.run([compiler, "-std=c++17", "-O1", "-o", cls.binary, source],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
            cls.built = done.returncode == 0
            cls.build_log = done.stderr.decode("utf-8", "replace")

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.work, ignore_errors=True)

    def setUp(self):
        if not self.built:
            self.skipTest("no C++ compiler, or the host build failed")

    def test_helper_checks(self):
        done = subprocess.run([self.binary, "--check"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        self.assertEqual(done.returncode, 0, done.stderr.decode())

    def test_stream_matches_python_twin(self):
        script = ["H", "K"]
        writer = fmt.RecordWriter()
        writer.emit(fmt.REC_HELLO, fmt.pack_hello({
            "flags": fmt.HELLO_FIRST | fmt.HELLO_EDGES, "t_us": 123456789, "uart_baud": (9600, 38400), "fw": "vtap host test"}))
        wires = []
        for i in (0, 1):
            wires.append({"uart_baud": 38400 if i else 9600, "bytes": 100 + i, "frame_errs": 2 + i, "breaks": 3 + i,
                          "fifo_ovf": 4 + i, "edges": 500 + i, "edge_missed": 6 + i, "storms": 7 + i,
                          "bit_ticks": 2083 + i, "sent_bytes": 90 + i, "sent_edges": 400 + i, "level": 1, "flags": 1 + i})
        writer.emit(fmt.REC_HEARTBEAT, fmt.pack_heartbeat({
            "t_us": 987654321, "records_sent": 11, "out_bytes": 2222, "byte_ring_drops": 3, "edge_ring_drops": 4,
            "byte_ring_high": 55, "edge_ring_high": 666, "out_stall_ms": 7, "free_heap_min": 88888, "wire": wires}))
        bytes_b = [fmt.BytesBuilder(writer, 0), fmt.BytesBuilder(writer, 1)]
        edges_b = [fmt.EdgesBuilder(writer, 0), fmt.EdgesBuilder(writer, 1)]

        def flush():
            script.append("F")
            for builder in bytes_b + edges_b:
                builder.flush()

        # A long, mixed run: both wires, flags, long gaps, a counter wrap, full records.
        x = 12345
        t = 4290000000          # near the 32-bit wrap of the microsecond clock
        cap_count = 0xFFFFF000  # near the wrap of the capture counter
        for i in range(3000):
            x = (x * 1103515245 + 12345) & 0x7FFFFFFF
            wire = (x >> 5) & 1
            step = (26, 104, 260, 1040, 5000, 150000, 70000000)[(x >> 8) % 7] if i % 97 else 90000000
            t += step
            cap_count = (cap_count + step * 80) & 0xFFFFFFFF
            if (x >> 3) & 1:
                value, flags = (x >> 12) & 0xFF, ((x >> 20) & 0x1F) if i % 11 == 0 else 0
                script.append("B %d %d %d %d" % (wire, t, value, flags))
                bytes_b[wire].add(t, value, flags)
            else:
                level = (x >> 13) & 1
                script.append("E %d %d %d %d" % (wire, t, cap_count, level))
                edges_b[wire].add(t, cap_count, level)
            if i % 40 == 39:
                flush()
            if i % 500 == 250:
                script.append("V %d %d %d %d %d %d" % (t, fmt.EV_BAUD_BY_EDGES, wire, 9600, 38400, 2083))
                writer.emit(fmt.REC_EVENT, fmt.pack_event(t, fmt.EV_BAUD_BY_EDGES, wire, 9600, 38400, 2083))
            if i % 700 == 350:
                script.append("T %d setup stage %d" % (t, i))
                writer.emit(fmt.REC_TEXT, fmt.pack_text(t, "setup stage %d" % i))
        flush()
        done = subprocess.run([self.binary], input=("\n".join(script) + "\n").encode(), stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, check=False)
        self.assertEqual(done.returncode, 0)
        self.assertEqual(len(done.stdout), len(writer.out))
        self.assertEqual(done.stdout, bytes(writer.out))
        # And the stream the firmware code wrote reads back as what went in.
        parser = fmt.StreamParser()
        records = parser.feed(done.stdout) + parser.finish()
        self.assertEqual((parser.crc_errors, parser.junk_bytes), (0, 0))
        self.assertEqual(fmt.parse_hello(records[0].payload)["fw"], "vtap host test")
        self.assertEqual(fmt.parse_heartbeat(records[1].payload)["wire"][1]["sent_edges"], 401)
        sent_bytes = [line for line in script if line.startswith("B ")]
        got_bytes = sum(len(fmt.parse_bytes(r.payload)[1]) for r in records if r.rtype == fmt.REC_BYTES)
        self.assertEqual(got_bytes, len(sent_bytes))


class CommandLineTests(unittest.TestCase):
    def run_tool(self, *args):
        return subprocess.run([sys.executable] + list(args), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False, timeout=120)

    def test_decode_selftest(self):
        done = self.run_tool(os.path.join(BENCH, "decode.py"), "--selftest")
        self.assertEqual(done.returncode, 0, done.stdout.decode())
        self.assertIn(b"SELFTEST: PASS", done.stdout)

    def test_capture_selftest(self):
        done = self.run_tool(os.path.join(BENCH, "capture.py"), "--selftest")
        self.assertEqual(done.returncode, 0, done.stdout.decode())
        self.assertIn(b"SELFTEST: PASS", done.stdout)

    def test_capture_refuses_a_tracked_folder_before_opening_anything(self):
        repo = os.path.dirname(BENCH)
        if not os.path.exists(os.path.join(repo, ".git")) or shutil.which("git") is None:
            self.skipTest("not in the git work tree, or no git")
        done = self.run_tool(os.path.join(BENCH, "capture.py"), "/dev/null", "--out", BENCH)
        self.assertEqual(done.returncode, 2)
        self.assertIn(b"refusing to write", done.stdout)


if __name__ == "__main__":
    unittest.main()
