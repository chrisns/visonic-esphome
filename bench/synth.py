"""A model of the tap firmware, for tests and the self-tests of the Mac tools.

``Link`` is a script of who sends which bytes when, on which wire, at which rate.
``render`` turns it into the record stream the real tap would produce for that traffic: UART
bytes (garbled when the tap's UART is at the wrong rate, as on the real thing), edges with
hardware-style time stamps, rate-change events, heartbeats and hellos. Faults can be added:
lost edges, lost bytes, damaged records, junk text, a tap restart.

Everything here is made up. No byte comes from a real panel.

Standard library only.
"""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import visonic_frames as vf  # noqa: E402
import vtap_format as fmt  # noqa: E402
from vtap_analysis import BURST_GAP_US, bit_us, uart_decode  # noqa: E402

TICK_HZ = 80000000
A, B = 0, 1


class Link:
    """A scripted conversation on the two wires. Times are microseconds on the tap's clock."""

    def __init__(self, start_us: float = 2000000.0) -> None:
        self.t = float(start_us)
        self.sends = []       # (t_us, wire, baud, bytes)
        self.lows = []        # (t_us, wire, duration): the wire is held low, as when its driver has no power
        self.markers = []     # (t_us, label)
        self.expected = {A: [], B: []}   # frames that a correct decode must return, in order

    def wait(self, ms: float) -> None:
        self.t += ms * 1000.0

    def send(self, wire: int, baud: int, data: bytes, expect=True, pause_at=None, pause_us: float = 0.0,
             advance: bool = True) -> float:
        """Send ``data`` starting now. Returns the time the last stop bit ends.

        ``pause_at`` inserts a pause of ``pause_us`` before the byte with that index, to model
        a sender that stalls in the middle of a frame.
        """
        t = self.t
        bit = bit_us(baud)
        if pause_at is None:
            self.sends.append((t, wire, baud, bytes(data)))
            end = t + len(data) * 10 * bit
        else:
            self.sends.append((t, wire, baud, bytes(data[:pause_at])))
            t2 = t + pause_at * 10 * bit + pause_us
            self.sends.append((t2, wire, baud, bytes(data[pause_at:])))
            end = t2 + (len(data) - pause_at) * 10 * bit
        if expect:
            self.expected[wire].append(bytes(data))
        if advance:
            self.t = end
        return end

    def hold_low(self, wire: int, ms: float) -> None:
        """Hold a wire low from now for ``ms``, then let it rest high again."""
        self.lows.append((self.t, wire, ms * 1000.0))
        self.t += ms * 1000.0

    def mark(self, label: str) -> None:
        self.markers.append((self.t, label))


def _waveform(sends, lows=()):
    """Edges of one wire: a list of (time in microseconds, level after the edge)."""
    edges = []
    level = 1
    for t, _wire, baud, data in sorted(sends, key=lambda s: s[0]):
        bit = bit_us(baud)
        for i, value in enumerate(data):
            t0 = t + i * 10 * bit
            bits = [0] + [(value >> k) & 1 for k in range(8)] + [1]
            for k, want in enumerate(bits):
                if want != level:
                    edges.append((t0 + k * bit, want))
                    level = want
    for t, _wire, duration in lows:
        edges.append((t, 0))
        edges.append((t + duration, 1))
    edges.sort(key=lambda e: e[0])
    return edges


def _bursts(edges):
    out = []
    start = 0
    for i in range(1, len(edges) + 1):
        if i == len(edges) or edges[i][0] - edges[i - 1][0] > BURST_GAP_US:
            out.append(edges[start:i])
            start = i
    return out


def _vote(burst):
    """The firmware's rate vote: the fastest standard rate with three one-bit pulses."""
    if len(burst) < 6:
        return 0
    for rate in (115200, 57600, 38400, 19200, 9600):
        bit_ticks = TICK_HZ // rate
        tol = bit_ticks // 8
        hits = 0
        for k in range(1, len(burst)):
            pulse = round((burst[k][0] - burst[k - 1][0]) * TICK_HZ / 1e6)
            if bit_ticks - tol <= pulse <= bit_ticks + tol:
                hits += 1
        if hits >= 3:
            return rate
    return 0


class _Latency:
    """A repeatable stand-in for interrupt latency: mostly a few microseconds, now and then more."""

    def __init__(self, seed: int) -> None:
        self.x = seed or 1

    def next(self) -> float:
        self.x = (self.x * 1103515245 + 12345) & 0x7FFFFFFF
        r = (self.x >> 8) % 1000
        if r < 900:
            return 2.0 + (r % 7)
        if r < 990:
            return 10.0 + (r % 30)
        return 60.0 + (r % 80)


def render(link: Link, initial_baud: int = 9600, edges_on: bool = True, junk_prefix: bytes = b"",
           drop_edges=(), drop_uart=(), lose_edge_after=(), corrupt=(), drop_records=(), junk_at=(),
           restart_at=None, duration_ms: float = 0.0, cap_offset: int = 0xFFF00000, seed: int = 7,
           hello_flags: int = 0, loop_events=()) -> bytes:
    """Produce the record stream for ``link``.

    drop_edges, drop_uart   lists of (from_us, to_us): items the tap lost because a ring was full
    lose_edge_after         list of times: the first edge after each is lost without notice
    corrupt                 list of (record type, time): flip a byte in the first such record at or after the time
    drop_records            list of (record type, time): remove that record from the stream entirely
    junk_at                 list of (time, bytes): text written into the stream between records
    restart_at              time at which the tap restarts (its clock and sequence start again)
    """
    lat = _Latency(seed)
    byte_items = []    # (t_us int, wire, value, flags)
    edge_items = []    # (t_us_isr, wire, cap, level)
    events = []        # (t_us, code, wire, a, b, c)
    uart_baud = [initial_baud, initial_baud]
    counters = [{"bytes": 0, "frame_errs": 0, "edges": 0, "bit_ticks": 0} for _ in range(2)]

    # Work through both wires' bursts in time order, as the tap meets them.
    all_bursts = []
    for wire in (A, B):
        wave = _waveform([s for s in link.sends if s[1] == wire], [x for x in link.lows if x[1] == wire])
        for burst in _bursts(wave):
            all_bursts.append((burst[0][0], wire, burst))
    all_bursts.sort(key=lambda b: (b[0], b[1]))
    last_isr = [0, 0, 0, 0]   # interrupts run in order, so their time stamps never go backwards
    bad_run = [0, 0]
    for _t0, wire, burst in all_bursts:
        times = [e[0] for e in burst]
        levels = [e[1] for e in burst]
        bit = bit_us(uart_baud[wire])
        got = uart_decode(times, levels, bit)
        for t0, value, fe in got:
            t_isr = max(int(t0 + 9.5 * bit + lat.next()), last_isr[wire])
            last_isr[wire] = t_isr
            byte_items.append((t_isr, wire, value, fmt.BF_FRAME_ERR if fe else 0))
        if not edges_on and got:
            # The firmware's fallback when it has no edges: two bursts in a row that do not
            # look like frames (0D first, 0A last, no framing error) make it try the other rate.
            good = got[0][1] == 0x0D and got[-1][1] == 0x0A and not any(g[2] for g in got)
            bad_run[wire] = 0 if good else bad_run[wire] + 1
            if bad_run[wire] >= 2:
                bad_run[wire] = 0
                new_baud = 38400 if uart_baud[wire] == 9600 else 9600
                events.append((int(last_isr[wire] + 20500), fmt.EV_BAUD_BY_ERRORS, wire, uart_baud[wire], new_baud, 0))
                uart_baud[wire] = new_baud
        if edges_on:
            for t, level in burst:
                cap = (int(round(t * TICK_HZ / 1e6)) + cap_offset) & 0xFFFFFFFF
                t_isr = max(int(t + lat.next()), last_isr[2 + wire])
                last_isr[2 + wire] = t_isr
                edge_items.append((t_isr, wire, cap, level))
            vote = _vote(burst)
            if vote:
                counters[wire]["bit_ticks"] = TICK_HZ // vote
            if vote and vote != uart_baud[wire]:
                t_ev = int(times[-1] + BURST_GAP_US + 700)
                events.append((t_ev, fmt.EV_BAUD_BY_EDGES, wire, uart_baud[wire], vote, TICK_HZ // vote))
                uart_baud[wire] = vote

    # Faults at the item level.
    for lo, hi in drop_edges:
        before = len(edge_items)
        edge_items = [e for e in edge_items if not lo <= e[0] <= hi]
        events.append((int(hi + 500), fmt.EV_EDGE_RING_DROP, 0xFF, before - len(edge_items), before - len(edge_items), 0))
    for lo, hi in drop_uart:
        before = len(byte_items)
        byte_items = [b for b in byte_items if not lo <= b[0] <= hi]
        events.append((int(hi + 500), fmt.EV_BYTE_RING_DROP, 0xFF, before - len(byte_items), before - len(byte_items), 0))
    for t in lose_edge_after:
        for i, e in enumerate(edge_items):
            if e[0] >= t:
                del edge_items[i]
                break
    for ev in loop_events:
        events.append(ev)

    byte_items.sort(key=lambda b: b[0])   # stable: each wire keeps its own order
    edge_items.sort(key=lambda e: e[0])
    events.sort(key=lambda e: e[0])
    markers = sorted(link.markers)

    end_us = max([link.t] + [b[0] for b in byte_items] + [e[0] for e in edge_items]) + 500000.0
    end_us = max(end_us, duration_ms * 1000.0)

    # Emit records the way the writer task does: once a millisecond, bytes first.
    records = []       # (device time, record type, record bytes)
    writer = fmt.RecordWriter()
    time_shift = 0     # subtracted from times after a restart

    def emit(t_us, rtype, payload):
        records.append((t_us, rtype, writer.emit(rtype, payload)))

    def hello(t_us, first):
        flags = hello_flags | (fmt.HELLO_FIRST if first else 0) | (fmt.HELLO_EDGES if edges_on else 0)
        emit(t_us, fmt.REC_HELLO, fmt.pack_hello({
            "flags": flags, "t_us": int(t_us - time_shift), "tick_hz": TICK_HZ if edges_on else 0,
            "uart_baud": tuple(seen_baud), "fw": "vtap synthetic"}))

    seen_baud = [initial_baud, initial_baud]
    bi = ei = evi = mi = 0
    bytes_b = [fmt.BytesBuilder(writer, 0), fmt.BytesBuilder(writer, 1)]
    edges_b = [fmt.EdgesBuilder(writer, 0), fmt.EdgesBuilder(writer, 1)]
    next_hello = 0.0
    next_hb = 0.0
    first = True
    restarted = False
    since = [0.0, 0.0, 0.0, 0.0]
    poll = 1000.0
    while poll <= end_us:
        if restart_at is not None and not restarted and poll >= restart_at:
            restarted = True
            writer.seq = 0
            time_shift = poll - 1000.0
            first = True
            next_hello = poll
            next_hb = poll
        if poll >= next_hello:
            hello(poll, first)
            first = False
            next_hello = poll + 5000000.0
        mark = len(writer.out)
        while bi < len(byte_items) and byte_items[bi][0] <= poll:
            t, wire, value, flags = byte_items[bi]
            bytes_b[wire].add(int(t - time_shift), value, flags)
            counters[wire]["bytes"] += 1
            if flags & fmt.BF_FRAME_ERR:
                counters[wire]["frame_errs"] += 1
            bi += 1
        while ei < len(edge_items) and edge_items[ei][0] <= poll:
            t, wire, cap, level = edge_items[ei]
            edges_b[wire].add(int(t - time_shift), cap, level)
            counters[wire]["edges"] += 1
            ei += 1
        # As in the firmware: a record goes out when it is full, when it is 10 ms old, or
        # just before a heartbeat.
        for k, builder in enumerate(bytes_b + edges_b):
            if not builder.buf:
                since[k] = 0.0
            elif since[k] == 0.0:
                since[k] = poll
            elif poll - since[k] >= 10000.0 or poll >= next_hb:
                builder.flush()
                since[k] = 0.0
        if poll >= next_hb:
            for k, builder in enumerate(bytes_b + edges_b):
                builder.flush()
                since[k] = 0.0
        # The builders wrote straight to the writer: pick those records up with this poll's time.
        _collect(writer, mark, poll, records)
        while evi < len(events) and events[evi][0] <= poll:
            t, code, wire, a, b, c = events[evi]
            emit(poll, fmt.REC_EVENT, fmt.pack_event(int(t - time_shift), code, wire, a, b, c))
            if code in (fmt.EV_BAUD_BY_EDGES, fmt.EV_BAUD_BY_ERRORS):
                seen_baud[wire] = b
            evi += 1
        if poll >= next_hb:
            emit(poll, fmt.REC_HEARTBEAT, fmt.pack_heartbeat({
                "t_us": int(poll - time_shift), "records_sent": len(records), "out_bytes": len(writer.out),
                "wire": [{"uart_baud": seen_baud[w], "bytes": counters[w]["bytes"],
                          "frame_errs": counters[w]["frame_errs"], "edges": counters[w]["edges"],
                          "bit_ticks": counters[w]["bit_ticks"], "sent_bytes": counters[w]["bytes"],
                          "sent_edges": counters[w]["edges"], "level": 1, "flags": 1 if edges_on else 0}
                         for w in (0, 1)]}))
            next_hb = poll + 250000.0
        while mi < len(markers) and markers[mi][0] <= poll:
            t, label = markers[mi]
            records.append((poll, fmt.HOST_MARKER, fmt.pack_record(
                fmt.HOST_MARKER, mi, fmt.pack_host_marker(1700000000000000 + int(t), int(t - time_shift), True, label))))
            mi += 1
        poll += 1000.0

    # Faults at the record level.
    out = bytearray(junk_prefix)
    corrupt = list(corrupt)
    drop_records = list(drop_records)
    junk_at = sorted(junk_at)
    for t_us, rtype, rec in records:
        while junk_at and junk_at[0][0] <= t_us:
            out += junk_at.pop(0)[1]
        hit = None
        for k, (want_type, want_t) in enumerate(drop_records):
            if rtype == want_type and t_us >= want_t:
                hit = k
                break
        if hit is not None:
            del drop_records[hit]
            continue
        for k, (want_type, want_t) in enumerate(corrupt):
            if rtype == want_type and t_us >= want_t:
                damaged = bytearray(rec)
                damaged[len(damaged) // 2] ^= 0x5A
                rec = bytes(damaged)
                del corrupt[k]
                break
        out += rec
    return bytes(out)


def _collect(writer, mark, poll, records):
    """Split what the builders appended to the writer since ``mark`` back into records."""
    data = bytes(writer.out[mark:])
    pos = 0
    while pos < len(data):
        total = data[pos + 3] + fmt.OVERHEAD
        records.append((poll, data[pos + 2], data[pos : pos + total]))
        pos += total


# ---------------------------------------------------------------------------------------
# The self-test conversation
# ---------------------------------------------------------------------------------------

ACK_DELAY_MS = 7.5       # how long the made-up panel takes to acknowledge
MASTER_ACK_MS = 3.25     # how long the made-up master takes to acknowledge


def selftest_link() -> tuple:
    """A made-up session that touches every case the decoder must handle.

    Returns (link, facts) where ``facts`` names the times and frames the tests look for.
    """
    link = Link()
    facts = {}
    enrol = vf.build(0xAB, bytes.fromhex("0a0000aaaa0000000000"))
    enrol_reply = vf.build(0xAB, bytes.fromhex("0a000100000000000000"), plus_one=True)
    set_baud = vf.build_b0(0x00, 0x41, bytes.fromhex("aaaa01ff280c050100bbbb0005"))
    status_req = vf.build(0xA2, bytes.fromhex("00003f00000000000000"))
    alive = vf.build(0xAB, bytes.fromhex("03000000000000000000"))
    restore = vf.build(0xAB, bytes.fromhex("06000000000000000000"))

    def a5(sub, plus_one=False):
        return vf.build(0xA5, bytes([0x00, sub, 0x20 + sub, 0, 0, 0, 0, 0, 0, 0]), plus_one=plus_one)

    def panel_ack(baud, frame=vf.ACK_PL):
        link.wait(ACK_DELAY_MS)
        link.send(B, baud, frame)

    def master_ack(baud, frame=vf.ACK_PL):
        link.wait(MASTER_ACK_MS)
        link.send(A, baud, frame)

    # Cold start at 9600: the master asks to enrol, the panel answers.
    link.mark("panel power on")
    for _ in range(3):
        link.send(A, 9600, enrol)
        panel_ack(9600)
        link.wait(20)
        link.send(B, 9600, enrol_reply)
        master_ack(9600, vf.ACK)
        link.wait(180)

    # The move to 38400.
    facts["set_baud_t"] = link.t
    link.send(A, 9600, set_baud)
    panel_ack(9600)
    facts["last_9600_end"] = link.t
    link.wait(300)
    facts["first_38400_start"] = link.t
    link.mark("after baud switch")
    for sub in (2, 4, 6):
        link.send(A, 38400, status_req)
        panel_ack(38400, vf.ACK_PL_PLUS1)
        link.wait(12)
        link.send(B, 38400, a5(sub, plus_one=(sub == 4)))
        master_ack(38400)
        link.wait(150)

    # The master hops between rates, as when it probes for a panel that does not answer.
    link.wait(200)
    for baud in (9600, 38400, 9600, 38400):
        link.send(A, baud, restore)
        link.wait(120)

    # Keep-alives at a steady 1 s pace.
    for _ in range(4):
        link.send(A, 38400, alive)
        panel_ack(38400)
        link.wait(1000 - ACK_DELAY_MS)

    # A status change from the panel.
    link.send(B, 38400, vf.build(0xA7, bytes.fromhex("01000051000000000000"), plus_one=True))
    master_ack(38400)
    link.wait(200)

    # A picture of three data frames. The capture id is 0A.
    link.mark("camera trigger")
    chunks = [bytes(((i * 37 + k * 11) & 0xFF) if k not in (5, 9) else (0x0A if k == 5 else 0x0D) for k in range(0x60))
              for i in range(3)]
    image = b"".join(chunks)
    lo, hi = vf.f4_crc(image)
    header = bytes([0x00, 0x07, 0x0A, 0x01, 0, 0, 0, 0x01, len(image) & 0xFF, len(image) >> 8, 0x01, lo, hi])
    link.send(B, 38400, vf.build_f4(0x03, 0x00, 0x00, header))
    for i, chunk in enumerate(chunks):
        link.wait(4)
        link.send(B, 38400, vf.build_f4(0x05, 0x00, 0x10 * (i + 1), chunk))
    link.wait(130)
    link.send(A, 38400, vf.build_f4(0x07, 0x00, 0x01, bytes([0x07, 0x0A, 0x01, 0x00])))
    panel_ack(38400)
    link.wait(200)
    link.send(A, 38400, vf.build_f4(0x10, 0x00, 0x01, bytes([0x00, 0x07, 0x0A, 0x01])))
    link.wait(9)
    link.send(B, 38400, vf.build_f4(0x01, 0x00, 0x00, b""))
    link.wait(300)

    # A request, and a reply whose sender stalls for 6 ms in the middle.
    link.send(A, 38400, vf.build_b0(0x01, 0x24, bytes.fromhex("02ff08ff00")))
    panel_ack(38400)
    link.wait(25)
    split = vf.build_b0(0x03, 0x24, bytes.fromhex("ff08ff150102030405060708090a0b0c0d0e0f1011121314150d"))
    facts["split_frame"] = split
    link.send(B, 38400, split, pause_at=11, pause_us=6000)
    master_ack(38400)
    link.wait(300)

    # The tap loses edges during this burst (edge ring full): the UART bytes must fill in.
    facts["edge_drop"] = (link.t + 1000, link.t + 2500)
    link.send(B, 38400, a5(2))
    master_ack(38400)
    link.wait(300)

    # The tap loses UART bytes during this one (byte ring full): the edges still have it.
    facts["uart_drop"] = (link.t - 500, link.t + 4200)
    link.send(B, 38400, a5(4))
    master_ack(38400)
    link.wait(300)

    # A BYTES record is damaged on its way to the Mac.
    facts["corrupt_bytes_t"] = link.t
    link.send(B, 38400, a5(6))
    master_ack(38400)
    link.wait(300)

    # An EDGES record is damaged on its way to the Mac.
    facts["corrupt_edges_t"] = link.t
    link.send(B, 38400, a5(2, plus_one=True))
    master_ack(38400)
    link.wait(300)

    # One edge is lost with no report at all.
    facts["lose_edge_t"] = link.t + 300
    link.send(B, 38400, a5(4))
    master_ack(38400)
    link.wait(300)

    # Bytes that are no frame, and a type nobody knows whose checksum is right.
    link.send(B, 38400, bytes.fromhex("556677"), expect=False)
    facts["junk"] = bytes.fromhex("556677")
    link.wait(100)
    odd = vf.build(0x77, bytes.fromhex("0102030405"))   # five body bytes: fits no length rule
    facts["odd_frame"] = odd
    link.send(B, 38400, odd)
    link.wait(100)

    # Both sides at the same moment.
    link.send(A, 38400, status_req, advance=False)
    link.send(B, 38400, a5(6))
    link.wait(300)

    # The master goes quiet. The panel keeps asking.
    link.mark("module unplugged")
    facts["silence_from"] = link.t
    for _ in range(4):
        link.wait(3000)
        link.send(B, 38400, vf.build(0xAB, bytes.fromhex("03000000000000000000"), plus_one=True))
    link.wait(500)
    return link, facts


def selftest_stream() -> tuple:
    """The self-test conversation as a damaged record stream. Returns (stream, link, facts)."""
    link, facts = selftest_link()
    stream = render(
        link,
        junk_prefix=b"ets Jul 29 2019 12:21:46\r\n\r\nrst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\r\n",
        drop_edges=[facts["edge_drop"]],
        drop_uart=[facts["uart_drop"]],
        lose_edge_after=[facts["lose_edge_t"]],
        corrupt=[(fmt.REC_BYTES, facts["corrupt_bytes_t"]), (fmt.REC_EDGES, facts["corrupt_edges_t"])],
        junk_at=[(facts["set_baud_t"], b"\xa5\x5a spurious text with a sync look-alike \xa5")],
    )
    return stream, link, facts


def loopback_link(cycles: int = 3):
    """What the loopback test build sends, as a Link. Returns (link, cycle marker events)."""
    import loopback_script as ls

    link = Link(start_us=3000000.0)
    events = []
    steps = ls.build_steps()
    for cycle in range(cycles):
        events.append((int(link.t), fmt.EV_LOOP_CYCLE, 0xFF, cycle, ls.script_id(steps), len(steps)))
        link.wait(ls.LEAD_MS)
        for step in steps:
            end = link.t
            if step["a"]:
                end = max(end, link.send(A, step["baud"], step["a"], expect=False, advance=False))
            if step["b"]:
                end = max(end, link.send(B, step["baud"], step["b"], expect=False, advance=False))
            link.t = end
            link.wait(step["gap_ms"] + 0.4)   # the real transmitter waits in whole ticks, so a little long
        link.wait(ls.PAUSE_MS)
    return link, events


def loopback_stream(cycles: int = 3, **faults) -> bytes:
    """The record stream a healthy tap would produce with the loopback build and the two jumpers fitted."""
    link, events = loopback_link(cycles)
    return render(link, hello_flags=fmt.HELLO_LOOPBACK, loop_events=events, **faults)
