"""Turn a raw vtap capture into bytes, frames and timing figures.

The tap records each wire twice: as bytes from a hardware UART (with a time stamp taken in
the interrupt) and as edges from a capture timer (latched by hardware). This module

1. reads the record stream and reports everything that is damaged or missing,
2. rebuilds the bytes of each wire from the edges, at whatever rate each burst was sent,
3. checks them against the UART bytes and falls back to the UART where edges were lost,
4. cuts the bytes into panel frames by the protocol's own length rules, and
5. works out the timing figures the port needs.

Nothing is thrown away quietly: bytes that fit no frame are returned as "unframed" runs, and
every loss the tap or the reader noticed ends up in ``Capture.losses``.

Standard library only.
"""

from __future__ import annotations

from collections import deque

import visonic_frames as vf
import vtap_format as fmt

STD_RATES = (115200, 57600, 38400, 19200, 9600)
BURST_GAP_US = 3000.0      # a pause this long ends a burst of edges
FRAME_STALE_US = 2000000   # a part frame older than this is given up (the reference master does the same)
GLITCH_US = 2.0            # a pulse shorter than this is noise, not a bit


def bit_us(baud: int) -> float:
    return 1e6 / baud


# ---------------------------------------------------------------------------------------
# Loading
# ---------------------------------------------------------------------------------------

class Capture:
    """Everything read from one capture file, with times made continuous across tap restarts."""

    def __init__(self) -> None:
        self.size = 0
        self.records = 0
        self.crc_errors = 0
        self.junk_bytes = 0
        self.junk_runs = []
        self.tail_bytes = 0
        self.record_counts = {}
        self.hello = None
        self.hellos = 0
        self.restarts = []        # device times (continuous) at which the tap came up again
        self.tick_hz = 80000000
        self.heartbeats = []
        self.events = []
        self.texts = []
        self.markers = []
        self.host_start = None
        self.host_end = None
        self.host_clocks = []
        self.uart = ([], [])      # per wire: (t_us, value, flags, boot)
        self.edge_recs = []       # (raw t_us, wire, [(count, level)], time offset, boot)
        self.seq_gaps = []        # (t_before, t_after, records missing)
        self.bad_payloads = 0
        self.transit = []         # stretches where the file holds fewer items than the tap sent
        self.t_first = None
        self.t_last = None
        self.losses = []          # plain sentences, one per kind of loss


def load(data) -> Capture:
    """Read a capture from bytes or from a file path."""
    if isinstance(data, str):
        with open(data, "rb") as handle:
            data = handle.read()
    cap = Capture()
    cap.size = len(data)
    parser = fmt.StreamParser()
    records = parser.feed(data)
    cap.tail_bytes = len(parser.pending)   # a record cut off at the end of the file, if any
    records += parser.finish()
    cap.records = parser.records
    cap.crc_errors = parser.crc_errors
    cap.junk_bytes = parser.junk_bytes
    cap.junk_runs = parser.junk_runs

    offset = 0          # added to device times so that a tap restart does not run time backwards
    boot = 0
    last_t = None
    last_seq = None
    have = [[0, 0], [0, 0]]   # per wire: UART bytes and edges read from the file so far
    mark = None               # the last heartbeat and the counts at that point

    def stamp(raw_t):
        nonlocal last_t
        t = raw_t + offset
        if last_t is None or t > last_t:
            last_t = t
        if cap.t_first is None:
            cap.t_first = t
        return t

    for rec in records:
        cap.record_counts[rec.rtype] = cap.record_counts.get(rec.rtype, 0) + 1
        try:
            if rec.is_host:
                if rec.rtype == fmt.HOST_MARKER:
                    m = fmt.parse_host_marker(rec.payload)
                    m["t_us"] = (m["dev_us"] + offset) if m["dev_valid"] else last_t
                    if m["t_us"] is None:
                        m["t_us"] = 0
                    cap.markers.append(m)
                elif rec.rtype == fmt.HOST_CLOCK:
                    c = fmt.parse_host_clock(rec.payload)
                    c["t_us"] = (c["dev_us"] + offset) if c["dev_valid"] else None
                    cap.host_clocks.append(c)
                elif rec.rtype == fmt.HOST_START:
                    cap.host_start = fmt.parse_host_text(rec.payload)
                elif rec.rtype == fmt.HOST_END:
                    cap.host_end = fmt.parse_host_text(rec.payload)
                continue

            raw_t = fmt.record_time(rec)
            # A restart of the tap: its clock begins again near zero.
            restarted = False
            if rec.rtype == fmt.REC_HELLO:
                hello = fmt.parse_hello(rec.payload)
                if hello["first"] and last_t is not None:
                    restarted = True
            if raw_t is not None and last_t is not None and raw_t + offset < last_t - 5000000:
                restarted = True
            if restarted:
                offset = last_t + 1000000 - raw_t
                boot += 1
                cap.restarts.append(raw_t + offset)
                last_seq = None
                mark = None

            if last_seq is not None:
                missing = (rec.seq - last_seq - 1) & 0xFFFF
                if missing:
                    cap.seq_gaps.append((last_t, raw_t + offset if raw_t is not None else last_t, missing))
            last_seq = rec.seq

            if rec.rtype == fmt.REC_HELLO:
                hello["t_us"] = stamp(hello["t_us"])
                hello["boot"] = boot
                cap.hellos += 1
                if cap.hello is None:
                    cap.hello = hello
                if hello["tick_hz"]:
                    cap.tick_hz = hello["tick_hz"]
                cap.events.append({"t_us": hello["t_us"], "code": 0, "wire": 0xFF, "a": 0, "b": 0, "c": 0,
                                   "name": "hello", "hello": hello})
            elif rec.rtype == fmt.REC_HEARTBEAT:
                hb = fmt.parse_heartbeat(rec.payload)
                hb["t_us"] = stamp(hb["t_us"])
                hb["boot"] = boot
                cap.heartbeats.append(hb)
                # The heartbeat says exactly how many items the tap has sent for each wire.
                # Between two heartbeats the file must hold just that many.
                if mark is not None:
                    for w in (0, 1):
                        for path, key in ((0, "sent_bytes"), (1, "sent_edges")):
                            sent = (hb["wire"][w][key] - mark[0]["wire"][w][key]) & 0xFFFFFFFF
                            got = have[w][path] - mark[1][w][path]
                            if sent != got:
                                cap.transit.append({"wire": w, "path": ("bytes", "edges")[path], "t0": mark[0]["t_us"],
                                                    "t1": hb["t_us"], "sent": sent, "have": got})
                mark = (hb, [list(have[0]), list(have[1])])
            elif rec.rtype == fmt.REC_BYTES:
                wire, items = fmt.parse_bytes(rec.payload)
                for t, value, flags in items:
                    cap.uart[wire & 1].append((stamp(t), value, flags, boot))
                have[wire & 1][0] += len(items)
            elif rec.rtype == fmt.REC_EDGES:
                wire, t_first, edges = fmt.parse_edges(rec.payload)
                stamp(t_first)
                cap.edge_recs.append((t_first, wire & 1, edges, offset, boot))
                have[wire & 1][1] += len(edges)
            elif rec.rtype == fmt.REC_EVENT:
                ev = fmt.parse_event(rec.payload)
                ev["t_us"] = stamp(ev["t_us"])
                cap.events.append(ev)
            elif rec.rtype == fmt.REC_TEXT:
                t, text = fmt.parse_text(rec.payload)
                cap.texts.append((stamp(t), text))
        except (ValueError, IndexError, Exception) as ex:  # a record with a good CRC and a bad body
            if isinstance(ex, (KeyboardInterrupt, SystemExit)):
                raise
            cap.bad_payloads += 1
    cap.t_last = last_t
    if cap.t_first is None:
        cap.t_first = 0
    if cap.t_last is None:
        cap.t_last = cap.t_first
    _collect_losses(cap)
    return cap


def transit_totals(cap: Capture):
    """{(wire, "bytes" | "edges"): (items missing, number of stretches)} from ``cap.transit``."""
    out = {}
    for item in cap.transit:
        key = (item["wire"], item["path"])
        missing, count = out.get(key, (0, 0))
        out[key] = (missing + item["sent"] - item["have"], count + 1)
    return out


def _collect_losses(cap: Capture) -> None:
    out = cap.losses
    for (wire, what), (missing, count) in sorted(transit_totals(cap).items()):
        out.append("wire %s: %d %s that the tap sent did not reach the file (in %d stretch(es) between heartbeats)" % (
            fmt.WIRE_NAMES[wire], missing, "UART byte(s)" if what == "bytes" else "edge(s)", count))
    if cap.crc_errors:
        out.append("%d places where a record failed its CRC (damaged or look-alike bytes)" % cap.crc_errors)
    if cap.seq_gaps:
        out.append("%d records missing in %d gaps of the sequence numbers" % (sum(g[2] for g in cap.seq_gaps), len(cap.seq_gaps)))
    if cap.bad_payloads:
        out.append("%d records with a good CRC whose content could not be read" % cap.bad_payloads)
    if cap.tail_bytes:
        out.append("%d bytes of a cut-off record at the end of the file" % cap.tail_bytes)
    if cap.restarts:
        out.append("the tap restarted %d time(s): time is not continuous across a restart" % len(cap.restarts))
    totals = {}
    for ev in cap.events:
        if ev["code"] in (fmt.EV_BYTE_RING_DROP, fmt.EV_EDGE_RING_DROP):
            totals[ev["code"]] = totals.get(ev["code"], 0) + ev["a"]
        elif ev["code"] in (fmt.EV_FIFO_OVERFLOW, fmt.EV_STORM_BEGIN, fmt.EV_SETUP_ERROR):
            totals[ev["code"]] = totals.get(ev["code"], 0) + 1
    if totals.get(fmt.EV_BYTE_RING_DROP):
        out.append("the tap dropped %d UART bytes (byte ring full)" % totals[fmt.EV_BYTE_RING_DROP])
    if totals.get(fmt.EV_EDGE_RING_DROP):
        out.append("the tap dropped %d edges (edge ring full); UART bytes cover those moments" % totals[fmt.EV_EDGE_RING_DROP])
    if totals.get(fmt.EV_FIFO_OVERFLOW):
        out.append("a tap UART overflowed its hardware FIFO %d time(s)" % totals[fmt.EV_FIFO_OVERFLOW])
    if totals.get(fmt.EV_STORM_BEGIN):
        out.append("edge capture was paused %d time(s) by an edge storm (a floating or noisy input)" % totals[fmt.EV_STORM_BEGIN])
    if totals.get(fmt.EV_SETUP_ERROR):
        out.append("the tap reported %d start-up error(s): one capture path may be missing" % totals[fmt.EV_SETUP_ERROR])


# ---------------------------------------------------------------------------------------
# Edges to bytes
# ---------------------------------------------------------------------------------------

class Burst:
    """A run of edges on one wire with no pause longer than BURST_GAP_US."""

    __slots__ = ("wire", "t0", "t1", "rate", "bytes", "suspect", "edges", "why")

    def __init__(self, wire: int, t0: float, t1: float) -> None:
        self.wire = wire
        self.t0 = t0
        self.t1 = t1
        self.rate = None
        self.bytes = []     # (t_start_us, value, framing_error)
        self.suspect = False
        self.edges = 0
        self.why = ""


def edge_timelines(cap: Capture):
    """Place every edge on the tap's microsecond clock.

    The capture counter and the microsecond clock run from the same crystal, so they differ by
    a constant. Each EDGES record gives one pair (clock, counter) for its first edge. The clock
    part was read in an interrupt, so it is late by some latency, never early; the firmware
    already keeps the least late reading among the record's edges. The smallest difference
    seen over the records nearby is therefore the constant, and what is left over in each
    record says how far that record alone would have been off.

    Returns (per-wire lists of (t_us, level, first-of-record), list of those left-overs in microseconds).
    """
    tpu = cap.tick_hz / 1e6
    wrap = float(1 << 32)
    diffs = []     # per record: clock*tpu - unwrapped count
    wraps = []
    base = None
    base_boot = None
    for t_first, wire, edges, offset, boot in cap.edge_recs:
        est = t_first * tpu
        if base is None or boot != base_boot:
            base = est - edges[0][0]
            base_boot = boot
        n = round((est - edges[0][0] - base) / wrap)
        wraps.append(n)
        diffs.append(est - (edges[0][0] + n * wrap))

    # Sliding minimum over 256 records either side, restarted at each tap restart.
    window = 256
    mins = [0.0] * len(diffs)
    start = 0
    while start < len(diffs):
        end = start
        boot = cap.edge_recs[start][4]
        while end < len(diffs) and cap.edge_recs[end][4] == boot:
            end += 1
        dq = deque()
        right = start
        for k in range(start, end):
            while right < end and right <= k + window:
                while dq and diffs[dq[-1]] >= diffs[right]:
                    dq.pop()
                dq.append(right)
                right += 1
            while dq[0] < k - window:
                dq.popleft()
            mins[k] = diffs[dq[0]]
        start = end

    lines = ([], [])
    latencies = []
    for k, (t_first, wire, edges, offset, boot) in enumerate(cap.edge_recs):
        latencies.append((diffs[k] - mins[k]) / tpu)
        shift = wraps[k] * wrap + mins[k]
        first = True
        for count, level in edges:
            lines[wire].append(((count + shift) / tpu + offset, level, first))
            first = False
    return lines, latencies


def _clean_glitches(edges):
    """Remove pairs of edges closer than GLITCH_US. Returns (edges, number of pairs removed)."""
    out = []
    removed = 0
    for edge in edges:
        if out and edge[0] - out[-1][0] < GLITCH_US and not edge[2]:
            out.pop()
            removed += 1
            continue
        out.append(edge)
    return out, removed


def pick_rate(pulses, low_pulses, previous):
    """The serial rate of a burst, from its pulse widths in microseconds. None if unknown.

    Every pulse is a whole number of bit times. A frame that starts with 0D has three pulses
    of exactly one bit, so the fastest standard rate with three such pulses is the rate.
    With less to go on, the rate last seen on the wire is kept if the pulses fit it.
    """
    hits = {}
    for rate in STD_RATES:
        bit = bit_us(rate)
        hits[rate] = sum(1 for p in pulses if abs(p - bit) <= bit / 8.0)
    for rate in STD_RATES:
        if hits[rate] >= 3:
            return rate

    def fits(rate):
        bit = bit_us(rate)
        for p in low_pulses:
            k = round(p / bit)
            if k < 1 or k > 9 or abs(p - k * bit) > 0.2 * bit:
                return False
        return True

    if previous and fits(previous):
        return previous
    for rate in STD_RATES:
        if hits[rate] >= 1 and fits(rate):
            return rate
    for rate in STD_RATES:
        if low_pulses and fits(rate):
            return rate
    return None


def uart_decode(times, levels, bit: float):
    """Decode serial bytes (8 data bits, no parity, 1 stop bit) from edges.

    ``times`` and ``levels`` describe one burst: the line is high before the first edge and
    ``levels[i]`` is its level after edge i. Each bit is read in its middle, as a UART does.
    Returns a list of (start time, value, framing error).
    """
    out = []
    n = len(times)
    i = 0
    while i < n:
        if levels[i] != 0:
            i += 1
            continue
        t0 = times[i]
        j = i
        value = 0
        for b in range(8):
            ts = t0 + (1.5 + b) * bit
            while j + 1 < n and times[j + 1] <= ts:
                j += 1
            if levels[j]:
                value |= 1 << b
        ts = t0 + 9.5 * bit
        while j + 1 < n and times[j + 1] <= ts:
            j += 1
        out.append((t0, value, levels[j] == 0))
        i = j + 1
    return out


def edge_bursts(cap: Capture, wire: int, edges, bad_spans):
    """Cut one wire's edges into bursts and decode each at its own rate."""
    edges, glitches = _clean_glitches(edges)
    bursts = []
    n = len(edges)
    i = 0
    previous = None
    while i < n:
        j = i + 1
        missed = False
        while j < n and edges[j][0] - edges[j - 1][0] <= BURST_GAP_US:
            if edges[j][1] == edges[j - 1][1]:
                missed = True   # two edges the same way: one between them was lost
            j += 1
        times = [e[0] for e in edges[i:j]]
        levels = [e[1] for e in edges[i:j]]
        burst = Burst(wire, times[0], times[-1])
        burst.edges = j - i
        if levels[0] != 0:
            # The line rests high, so a burst must open with a falling edge. If not, its
            # opening edge was lost.
            missed = True
        pulses = [times[k + 1] - times[k] for k in range(len(times) - 1)]
        low = [pulses[k] for k in range(len(pulses)) if levels[k] == 0]
        burst.rate = pick_rate(pulses, low, previous)
        if burst.rate:
            previous = burst.rate
            bit = bit_us(burst.rate)
            burst.bytes = uart_decode(times, levels, bit)
            if burst.bytes:
                burst.t1 = max(burst.t1, burst.bytes[-1][0] + 10 * bit)
        if missed:
            burst.suspect = True
            burst.why = "an edge is missing"
        for lo, hi, why in bad_spans:
            if burst.t0 <= hi and burst.t1 >= lo:
                burst.suspect = True
                burst.why = why
                break
        bursts.append(burst)
        i = j
    return bursts, glitches


def edge_bad_spans(cap: Capture):
    """Stretches of time in which edges may be missing, per wire: lists of (from, to, why)."""
    spans = ([], [])
    storm_open = {}
    for ev in cap.events:
        t = ev["t_us"]
        if ev["code"] == fmt.EV_EDGE_RING_DROP:
            for w in (0, 1):
                spans[w].append((t - 100000, t + 5000, "the tap dropped edges here"))
        elif ev["code"] == fmt.EV_STORM_BEGIN:
            storm_open[ev["wire"] & 1] = t
        elif ev["code"] == fmt.EV_STORM_END:
            w = ev["wire"] & 1
            spans[w].append((storm_open.pop(w, t) - 25000, t + 5000, "edge capture was paused by an edge storm"))
    for w, t in storm_open.items():
        spans[w].append((t - 25000, float("inf"), "edge capture was paused by an edge storm"))
    if cap.heartbeats:
        # The heartbeat counts say exactly which wire lost edge records, and between which
        # two heartbeats.
        for item in cap.transit:
            if item["path"] == "edges":
                spans[item["wire"]].append((item["t0"] - 2000, item["t1"] + 2000, "edge records were lost on the way"))
    else:
        for before, after, _missing in cap.seq_gaps:
            for w in (0, 1):
                spans[w].append(((before or 0) - 2000, (after or 0) + 2000, "records are missing here"))
    return spans


# ---------------------------------------------------------------------------------------
# UART bytes and the merge of the two paths
# ---------------------------------------------------------------------------------------

def uart_baud_timeline(cap: Capture, wire: int):
    """[(t_us, baud)] for the tap's own UART on this wire, from hello and rate-change events."""
    out = []
    for ev in cap.events:
        if ev["code"] == 0 and "hello" in ev:
            baud = ev["hello"]["uart_baud"][wire]
            if not out or out[-1][1] != baud:
                out.append((ev["t_us"], baud))
        elif ev["code"] in (fmt.EV_BAUD_BY_EDGES, fmt.EV_BAUD_BY_ERRORS) and (ev["wire"] & 1) == wire:
            if not out:
                out.append((cap.t_first, ev["a"]))
            out.append((ev["t_us"], ev["b"]))
    if not out:
        out.append((cap.t_first, 9600))
    return out


class MByte:
    """One byte of the final stream of a wire."""

    __slots__ = ("t0", "t1", "value", "src", "baud", "fe", "suspect")

    def __init__(self, t0, t1, value, src, baud, fe=False, suspect=False):
        self.t0 = t0
        self.t1 = t1
        self.value = value
        self.src = src        # "both", "edge" or "uart"
        self.baud = baud
        self.fe = fe
        self.suspect = suspect


def merge_wire(cap: Capture, wire: int, bursts):
    """Combine edge-decoded bytes and UART bytes of one wire into one byte stream.

    A clean burst of edges is the authority: it is right at any rate and its times are exact.
    The UART bytes confirm it byte by byte. Where the edges are in doubt (the tap said it lost
    some), the UART bytes are used instead, if the UART was at the right rate. UART bytes with
    no edges at all near them are kept as they are.
    """
    timeline = uart_baud_timeline(cap, wire)
    stats = {"edge_bytes": 0, "uart_bytes": len(cap.uart[wire]), "both": 0, "edge_only_rate": 0,
             "edge_only_other": 0, "uart_only": 0, "uart_filled": 0, "superseded": 0, "disagree": 0,
             "suspect_bytes": 0, "lags": {}, "odd_lags": {}, "disagreements": [],
             "batched": sum(1 for u in cap.uart[wire] if u[2] & fmt.BF_BATCHED)}

    # Give every UART byte the rate its UART was set to at that moment.
    ubytes = []
    k = 0
    for t, value, flags, _boot in cap.uart[wire]:
        while k + 1 < len(timeline) and timeline[k + 1][0] <= t:
            k += 1
        ubytes.append((t, value, flags, timeline[k][1]))

    # Hand each UART byte to the burst it came from: the latest burst that had been running
    # long enough for this UART to finish a byte.
    owned = [[] for _ in bursts]
    orphans = []
    b = 0
    for u in ubytes:
        t, _value, flags, ubaud = u
        need = 9.0 * bit_us(ubaud) - 30.0
        while b + 1 < len(bursts) and bursts[b + 1].t0 + need <= t:
            b += 1
        placed = False
        if bursts and bursts[b].t0 + need <= t:
            burst = bursts[b]
            slow = max(bit_us(ubaud), bit_us(burst.rate) if burst.rate else bit_us(ubaud))
            margin = 12.0 * slow + (20000.0 if flags & fmt.BF_BATCHED else 3000.0)
            if t <= burst.t1 + margin:
                owned[b].append(u)
                placed = True
        if not placed:
            orphans.append(u)

    out = []
    for burst, ulist in zip(bursts, owned):
        same = [u for u in ulist if u[3] == burst.rate]
        stats["superseded"] += len(ulist) - len(same) if burst.rate else 0
        stats["edge_bytes"] += len(burst.bytes)
        if burst.rate is None:
            # Edges that fit no rate. Keep what the UART made of them.
            for t, value, flags, ubaud in ulist:
                bit = bit_us(ubaud)
                out.append(MByte(t - 9.5 * bit, t + 0.5 * bit, value, "uart", ubaud, bool(flags & fmt.BF_FRAME_ERR), True))
                stats["uart_only"] += 1
            continue
        bit = bit_us(burst.rate)
        if burst.suspect:
            # Something was lost near this burst, and the tap cannot always say from which
            # path. A loss leaves that path with fewer bytes, so the fuller one is taken.
            if same and len(same) >= len(burst.bytes):
                for t, value, flags, ubaud in same:
                    out.append(MByte(t - 9.5 * bit, t + 0.5 * bit, value, "uart", ubaud, bool(flags & fmt.BF_FRAME_ERR)))
                stats["uart_filled"] += len(same)
            else:
                doubt = burst.why == "an edge is missing"
                for t0, value, fe in burst.bytes:
                    out.append(MByte(t0, t0 + 10 * bit, value, "edge", burst.rate, fe, doubt))
                if doubt:
                    stats["suspect_bytes"] += len(burst.bytes)
                else:
                    stats["edge_only_other"] += len(burst.bytes)
            continue
        j = 0
        lags = stats["lags"].setdefault(burst.rate, [])
        odd = stats["odd_lags"].setdefault(burst.rate, [])
        for t0, value, fe in burst.bytes:
            # The UART byte for this edge byte: same value, next in order, and stamped after
            # the byte was on the wire. The window is wide on purpose. Where the stamp falls
            # inside it is reported, not assumed.
            found = None
            for k in range(j, min(j + 3, len(same))):
                ut, uvalue, uflags, _ubaud = same[k]
                lag = ut - t0
                if uvalue == value and 8.0 * bit <= lag <= 10.5 * bit + 20000.0:
                    found = k
                    break
            if found is None:
                out.append(MByte(t0, t0 + 10 * bit, value, "edge", burst.rate, fe))
                if ulist and not same:
                    stats["edge_only_rate"] += 1
                else:
                    stats["edge_only_other"] += 1
                continue
            for extra in same[j:found]:
                stats["disagree"] += 1
                if len(stats["disagreements"]) < 20:
                    stats["disagreements"].append((extra[0], extra[1], "the UART has a byte the edges do not"))
            ut, _uvalue, uflags, _ubaud = same[found]
            if not uflags & fmt.BF_BATCHED:
                lag = ut - t0
                if 9.0 * bit - 30.0 <= lag <= 10.5 * bit + 200.0:
                    lags.append(lag)
                else:
                    odd.append(lag)
            j = found + 1
            out.append(MByte(t0, t0 + 10 * bit, value, "both", burst.rate, fe))
            stats["both"] += 1
        for extra in same[j:]:
            stats["disagree"] += 1
            if len(stats["disagreements"]) < 20:
                stats["disagreements"].append((extra[0], extra[1], "the UART has a byte the edges do not"))

    for t, value, flags, ubaud in orphans:
        bit = bit_us(ubaud)
        out.append(MByte(t - 9.5 * bit, t + 0.5 * bit, value, "uart", ubaud, bool(flags & fmt.BF_FRAME_ERR)))
        stats["uart_only"] += 1
    out.sort(key=lambda m: m.t0)
    return out, stats


# ---------------------------------------------------------------------------------------
# Bytes to frames
# ---------------------------------------------------------------------------------------

class Frame:
    """One reassembled frame, or one run of bytes that fits no frame (``kind == "unframed"``)."""

    __slots__ = ("wire", "t0", "t1", "raw", "kind", "how", "cls", "ck", "baud", "src", "gap_in", "suspect", "dir")

    def __init__(self, wire, mbytes, kind, how=""):
        self.wire = wire
        self.t0 = mbytes[0].t0
        self.t1 = mbytes[-1].t1
        self.raw = bytes(m.value for m in mbytes)
        self.kind = kind
        self.how = how
        self.baud = mbytes[0].baud
        srcs = set(m.src for m in mbytes)
        self.src = srcs.pop() if len(srcs) == 1 else "mixed"
        self.gap_in = max([mbytes[i + 1].t0 - mbytes[i].t1 for i in range(len(mbytes) - 1)] or [0.0])
        self.suspect = any(m.suspect for m in mbytes)
        self.dir = ""
        if kind == "frame":
            self.cls = vf.frame_class(self.raw)
            if self.raw[1] == 0xF4:
                self.ck = "crc" if how == "crc" else "crc-bad"
            else:
                self.ck = vf.checksum_form(self.raw)
        else:
            self.cls = ""
            self.ck = ""


def frame_wire(wire: int, mbytes):
    """Cut one wire's byte stream into frames. Returns a time-ordered list of Frame.

    Lengths come from the frame type wherever the protocol fixes them (visonic_frames.scan).
    Bytes that do not belong to a frame are returned too, as "unframed" runs.
    """
    out = []
    junk = []
    buf = []

    def end_junk():
        if junk:
            out.append(Frame(wire, list(junk), "unframed"))
            del junk[:]

    def drain(complete: bool):
        while buf:
            if buf[0].value != vf.START:
                if junk and buf[0].t0 - junk[-1].t1 > 50000:
                    end_junk()
                junk.append(buf.pop(0))
                continue
            status, length, how = vf.scan(bytes(m.value for m in buf), complete)
            if status == "need":
                return
            if status == "bad":
                if junk and buf[0].t0 - junk[-1].t1 > 50000:
                    end_junk()
                junk.append(buf.pop(0))
                continue
            end_junk()
            out.append(Frame(wire, buf[:length], "frame", how))
            del buf[:length]

    for m in mbytes:
        if buf and (m.t0 - buf[-1].t1 > FRAME_STALE_US or m.baud != buf[-1].baud):
            drain(True)   # the part frame is stale, or the rate changed under it
        buf.append(m)
        drain(False)
    drain(True)
    end_junk()
    out.sort(key=lambda f: f.t0)
    return out


# ---------------------------------------------------------------------------------------
# The whole pipeline
# ---------------------------------------------------------------------------------------

class Decoded:
    def __init__(self) -> None:
        self.cap = None
        self.bursts = ([], [])
        self.merge_stats = [None, None]
        self.mbytes = ([], [])
        self.frames = []          # both wires, time-ordered, kinds "frame" and "unframed"
        self.roles = ["?", "?"]   # per wire: "master" or "panel"
        self.role_note = ""
        self.edge_latency = []    # microseconds, one per EDGES record
        self.glitches = [0, 0]
        self.unknown_bursts = [0, 0]


def decode(cap: Capture, roles=None) -> Decoded:
    d = Decoded()
    d.cap = cap
    lines, d.edge_latency = edge_timelines(cap)
    spans = edge_bad_spans(cap)
    for wire in (0, 1):
        bursts, glitches = edge_bursts(cap, wire, lines[wire], spans[wire])
        d.bursts[wire].extend(bursts)
        d.glitches[wire] = glitches
        d.unknown_bursts[wire] = sum(1 for b in bursts if b.rate is None)
        mbytes, stats = merge_wire(cap, wire, bursts)
        d.mbytes[wire].extend(mbytes)
        d.merge_stats[wire] = stats
        d.frames.extend(frame_wire(wire, mbytes))
    d.frames.sort(key=lambda f: (f.t0, f.wire))
    _assign_roles(d, roles)
    return d


def _assign_roles(d: Decoded, forced) -> None:
    """Work out which wire carries the master and which the panel, from what was said on them."""
    score = [0, 0]   # positive: looks like the master's wire
    for f in d.frames:
        if f.kind != "frame":
            continue
        side = vf.class_side(f.cls)
        if side == "m":
            score[f.wire] += 1
        elif side == "p":
            score[f.wire] -= 1
    if forced:
        d.roles = list(forced)
        d.role_note = "set on the command line"
    elif score[0] == score[1]:
        d.roles = ["master", "panel"]
        d.role_note = "assumed from the wiring table (nothing on the wires told them apart)"
    elif score[0] > score[1]:
        d.roles = ["master", "panel"]
        d.role_note = "worked out from the frame classes (score A %+d, B %+d)" % (score[0], score[1])
    else:
        d.roles = ["panel", "master"]
        d.role_note = "worked out from the frame classes (score A %+d, B %+d): THE WIRES ARE SWAPPED against the wiring table, which is harmless" % (score[0], score[1])
    for f in d.frames:
        f.dir = "tx" if d.roles[f.wire] == "master" else "rx"


# ---------------------------------------------------------------------------------------
# Figures
# ---------------------------------------------------------------------------------------

def spread(values):
    """n, min, median, 95th percentile and max of a list, or None if it is empty."""
    if not values:
        return None
    s = sorted(values)
    n = len(s)

    def at(q):
        return s[min(n - 1, int(q * n))]

    return {"n": n, "min": s[0], "med": s[n // 2], "p95": at(0.95), "p99": at(0.99), "max": s[-1]}


def real_frames(d: Decoded, direction=None):
    return [f for f in d.frames if f.kind == "frame" and (direction is None or f.dir == direction)]


def ack_latency(d: Decoded):
    """How quickly each side acknowledges the other.

    For every frame that is not itself an acknowledgement, look at the next frame from the
    other side. If that is an acknowledgement, and it starts before the sender says anything
    else, it belongs to this frame. Returns {(direction of the frame, class): {"lat": [...],
    "unacked": n}} with latencies in microseconds from the end of the frame to the start of
    the acknowledgement.
    """
    frames = real_frames(d)
    out = {}
    for i, f in enumerate(frames):
        if vf.is_ack(f.raw):
            continue
        entry = out.setdefault((f.dir, f.cls), {"lat": [], "unacked": 0})
        found = None
        for g in frames[i + 1 :]:
            if g.t0 - f.t1 > 2000000:
                break
            if g.dir == f.dir:
                break               # the sender moved on first
            if vf.is_ack(g.raw):
                found = g
            break
        if found is None:
            entry["unacked"] += 1
        else:
            entry["lat"].append(found.t0 - f.t1)
    return out


def reply_times(d: Decoded):
    """Time from a request to the first frame of the other side that is not an acknowledgement.

    Returns {(direction of request, request class, reply class): [microseconds]}, measured
    from the end of the request to the start of the reply. A request is skipped if its sender
    speaks again before any reply.
    """
    frames = real_frames(d)
    out = {}
    for i, f in enumerate(frames):
        if vf.is_ack(f.raw):
            continue
        for g in frames[i + 1 :]:
            if g.t0 - f.t1 > 5000000:
                break
            if vf.is_ack(g.raw):
                continue
            if g.dir != f.dir and g.t0 >= f.t1:
                out.setdefault((f.dir, f.cls, g.cls), []).append(g.t0 - f.t1)
            break
    return out


def b0_request_replies(d: Decoded):
    """Master ``b0 01 xx`` request to the panel's ``b0 03 xx`` (or first ``b0 02 xx`` page) for the same xx."""
    frames = real_frames(d)
    out = {}
    for i, f in enumerate(frames):
        if f.dir != "tx" or not f.cls.startswith("b0 01 "):
            continue
        cmd = f.cls.split()[2]
        for g in frames[i + 1 :]:
            if g.t0 - f.t1 > 5000000:
                break
            if g.dir == "rx" and g.cls in ("b0 03 " + cmd, "b0 02 " + cmd):
                out.setdefault(cmd, []).append(g.t0 - f.t1)
                break
    return out


def gaps(d: Decoded):
    """Quiet time before each frame. Returns per direction: {"same": [...], "turn": [...], "turn_by_class": {...}}.

    "same" is the gap since the previous frame from the same side. "turn" is the gap since
    the end of the other side's frame, when that frame was the last thing on the link.
    """
    frames = real_frames(d)
    out = {"tx": {"same": [], "turn": [], "turn_by_class": {}}, "rx": {"same": [], "turn": [], "turn_by_class": {}}}
    last = {"tx": None, "rx": None}
    prev = None
    for f in frames:
        if last[f.dir] is not None:
            out[f.dir]["same"].append(f.t0 - last[f.dir].t1)
        if prev is not None and prev.dir != f.dir and f.t0 >= prev.t1:
            out[f.dir]["turn"].append(f.t0 - prev.t1)
            out[f.dir]["turn_by_class"].setdefault(f.cls, []).append(f.t0 - prev.t1)
        last[f.dir] = f
        prev = f
    return out


def overlaps(d: Decoded) -> int:
    """Number of frames that began while the other side was still sending."""
    frames = real_frames(d)
    count = 0
    busy_until = {"tx": -1.0, "rx": -1.0}
    for f in frames:
        other = "rx" if f.dir == "tx" else "tx"
        if f.t0 < busy_until[other]:
            count += 1
        busy_until[f.dir] = max(busy_until[f.dir], f.t1)
    return count


def cadence(d: Decoded):
    """For classes seen at least three times: the intervals between them. {(dir, class): [us]}."""
    last = {}
    out = {}
    for f in real_frames(d):
        key = (f.dir, f.cls)
        if key in last:
            out.setdefault(key, []).append(f.t0 - last[key])
        last[key] = f.t0
    return dict((k, v) for k, v in out.items() if len(v) >= 2)


def baud_timeline(d: Decoded, wire: int):
    """[(t_us, baud)]: the rate of the traffic on a wire each time it changes."""
    out = []
    for burst in d.bursts[wire]:
        if burst.rate and burst.bytes and (not out or out[-1][1] != burst.rate):
            out.append((burst.t0, burst.rate))
    if not out:
        for m in d.mbytes[wire]:
            if not out or out[-1][1] != m.baud:
                out.append((m.t0, m.baud))
    return out


def baud_switches(d: Decoded, wire: int):
    """Each change of rate on a wire: (last frame at the old rate, first frame at the new rate)."""
    out = []
    prev = None
    for f in d.frames:
        if f.wire != wire:
            continue
        if prev is not None and f.baud != prev.baud:
            out.append((prev, f))
        prev = f
    return out


def bcd(value: int) -> int:
    return 10 * (value >> 4) + (value & 0x0F)


class Image:
    def __init__(self, header: Frame) -> None:
        raw = header.raw
        self.header = header
        self.seq = raw[4]
        self.zone = bcd(raw[7]) if len(raw) > 7 else 0
        self.capture_id = raw[8] if len(raw) > 8 else 0
        self.image_id = raw[9] if len(raw) > 9 else 0
        self.last = len(raw) > 13 and raw[13] == 1
        self.size = raw[14] | (raw[15] << 8) if len(raw) > 15 else 0
        self.total = raw[16] if len(raw) > 16 else 0
        self.crc = (raw[17], raw[18]) if len(raw) > 18 else None
        self.data = bytearray()
        self.data_frames = []
        self.seq_errors = 0
        self.ack07 = None
        self.ack07_status = None
        self.panel_ack = None
        self.ack10 = None
        self.after10 = None
        self.acks_during = 0
        self.resend_of = None

    @property
    def complete(self) -> bool:
        return self.size > 0 and len(self.data) == self.size

    @property
    def crc_ok(self):
        if not self.complete or self.crc is None:
            return None
        return vf.f4_crc(self.data) == self.crc


def images(d: Decoded):
    """Follow each camera file: header, data frames, the master's two acknowledgements and what follows."""
    out = []
    current = None
    seen = {}
    frames = real_frames(d)
    for i, f in enumerate(frames):
        if f.dir == "rx" and f.cls == "f4 03":
            current = Image(f)
            key = (current.zone, current.capture_id, current.image_id)
            if key in seen:
                current.resend_of = seen[key]
            seen[key] = len(out)
            out.append(current)
            continue
        if current is None:
            continue
        if f.dir == "rx" and f.cls == "f4 05":
            want = (current.seq + 0x10 * (len(current.data_frames) + 1)) & 0xFF
            if f.raw[4] != want:
                current.seq_errors += 1
            current.data_frames.append(f)
            current.data += f.raw[6 : 6 + f.raw[5]]
        elif f.dir == "tx" and vf.is_ack(f.raw) and current.ack07 is None:
            current.acks_during += 1
        elif f.dir == "tx" and f.cls == "f4 07" and current.ack07 is None:
            current.ack07 = f
            current.ack07_status = f.raw[9] if len(f.raw) > 9 else None
        elif f.dir == "rx" and vf.is_ack(f.raw) and current.ack07 is not None and current.panel_ack is None and current.ack10 is None:
            current.panel_ack = f
        elif f.dir == "tx" and f.cls == "f4 10" and current.ack07 is not None and current.ack10 is None:
            current.ack10 = f
        elif f.dir == "rx" and current.ack10 is not None and current.after10 is None:
            current.after10 = f
    return out


def silences(d: Decoded, threshold_us: float):
    """Stretches in which one side said nothing for at least ``threshold_us``.

    Returns a list of (direction that was silent, from, to, [frames of the other side in between]).
    """
    frames = real_frames(d)
    out = []
    end = d.cap.t_last
    for direction in ("tx", "rx"):
        mine = [f for f in frames if f.dir == direction]
        other = [f for f in frames if f.dir != direction]
        edges = [d.cap.t_first] + [f.t1 for f in mine]
        starts = [f.t0 for f in mine] + [end]
        for a, b in zip(edges, starts):
            if b - a >= threshold_us:
                out.append((direction, a, b, [f for f in other if a <= f.t0 < b]))
    out.sort(key=lambda s: s[1])
    return out


def class_counts(d: Decoded):
    """{direction: {class: {"n": count, "ck": {form: count}, "bytes": total}}}"""
    out = {"tx": {}, "rx": {}}
    for f in real_frames(d):
        entry = out[f.dir].setdefault(f.cls, {"n": 0, "ck": {}, "bytes": 0, "how": {}})
        entry["n"] += 1
        entry["bytes"] += len(f.raw)
        entry["ck"][f.ck] = entry["ck"].get(f.ck, 0) + 1
        entry["how"][f.how] = entry["how"].get(f.how, 0) + 1
    return out


def uart_lag(d: Decoded):
    """How long after the start edge of a byte the UART interrupt took its time stamp.

    Returns {baud: spread of (lag - 9.5 bit times) in microseconds}. A UART hands a byte over
    in the middle of its stop bit, 9.5 bit times after the start edge, so what is left is the
    interrupt latency.
    """
    out = {}
    for wire in (0, 1):
        stats = d.merge_stats[wire]
        if not stats:
            continue
        for baud, lags in stats["lags"].items():
            out.setdefault(baud, []).extend(lag - 9.5 * bit_us(baud) for lag in lags)
    return dict((baud, spread(v)) for baud, v in out.items() if v)


def uart_odd_lags(d: Decoded):
    """UART time stamps that fell outside the expected window, in bit times after the start edge.

    The expected place is 9.5 bit times after the start edge plus a short interrupt latency.
    Returns {baud: spread of lag in bit times}. Empty when every stamp was where it should be.
    """
    out = {}
    for wire in (0, 1):
        stats = d.merge_stats[wire]
        if not stats:
            continue
        for baud, lags in stats["odd_lags"].items():
            out.setdefault(baud, []).extend(lag / bit_us(baud) for lag in lags)
    return dict((baud, spread(v)) for baud, v in out.items() if v)
