#!/usr/bin/env python3
"""decode.py: turn a raw vtap capture into a frame trace and a summary.

    python3 decode.py CAPTURE.vtap                 write CAPTURE.trace.jsonl and CAPTURE.summary.txt beside it
    python3 decode.py CAPTURE.vtap --payload       also show frame bytes in the summary (codes may be in there)
    python3 decode.py CAPTURE.vtap --loopback-check   check a loopback test capture against the test script
    python3 decode.py --selftest                   run the built-in check on made-up data

The trace is the repo's flat JSON Lines format (docs/design/README.md): one line per frame per
wire, microsecond times, raw bytes kept. The summary starts every line with a tag in square
brackets. bench/QUESTIONS.md says which tag answers which question.

Both outputs hold whatever was on the wires, which can include codes and pictures. They are
written next to the capture, and the tool refuses to write inside a git work tree unless the
path is git-ignored.

Standard library only. Runs on the system Python (3.9) and on Homebrew Python.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import visonic_frames as vf  # noqa: E402
import vtap_analysis as va  # noqa: E402
import vtap_format as fmt  # noqa: E402
import vtap_paths  # noqa: E402

DIR_NAMES = {"tx": "M>P", "rx": "P>M"}
DIR_WORDS = {"tx": "master to panel", "rx": "panel to master"}


def tag(cls: str) -> str:
    """A class label as part of a summary tag: "b0 03 24" becomes "b0-03-24", "02 (5)" becomes "02-5"."""
    return cls.replace(" (", "-").replace(")", "").replace(" ", "-")


def ms(us) -> str:
    """Microseconds as milliseconds with three decimals."""
    return "%.3f ms" % (us / 1000.0)


def sec(cap, t_us) -> str:
    """A device time as seconds since the start of the capture."""
    return "%.6f s" % ((t_us - cap.t_first) / 1e6)


def spread_text(values) -> str:
    s = va.spread(values)
    if s is None:
        return "none"
    return "n=%d min %s, median %s, 95%% %s, max %s" % (s["n"], ms(s["min"]), ms(s["med"]), ms(s["p95"]), ms(s["max"]))


# ---------------------------------------------------------------------------------------
# Trace
# ---------------------------------------------------------------------------------------

def trace_lines(d: va.Decoded, source: str = ""):
    """The capture as flat JSON objects, in time order. The first is the header."""
    cap = d.cap
    hello = cap.hello or {}
    yield {
        "schema": 1, "kind": "bench_trace", "oracle_tag": "none", "source": "vtap", "capture": source,
        "fw": hello.get("fw", ""), "tick_hz": cap.tick_hz, "t0_device_us": int(cap.t_first),
        "duration_ms": int((cap.t_last - cap.t_first) / 1000), "wire_a": d.roles[0], "wire_b": d.roles[1],
        "roles": d.role_note, "losses": len(cap.losses), "private": True,
    }
    items = []
    for f in d.frames:
        items.append((f.t0, 1, f))
    for m in cap.markers:
        items.append((m["t_us"], 0, m))
    for ev in cap.events:
        if ev["code"] != 0:
            items.append((ev["t_us"], 2, ev))
    items.sort(key=lambda x: (x[0], x[1]))
    for t, kind, item in items:
        rel = t - cap.t_first
        base = {"t_ms": int(rel // 1000), "t_us": int(rel)}
        if kind == 0:
            base.update({"ch": "note", "dir": "rx", "hex": "", "note": "marker", "text": item["label"],
                         "host_us": item["host_us"]})
        elif kind == 2:
            base.update({"ch": "note", "dir": "rx", "hex": "", "note": item["name"],
                         "wire": fmt.WIRE_NAMES[item["wire"]] if item["wire"] in (0, 1) else "",
                         "a": item["a"], "b": item["b"], "c": item["c"]})
        elif item.kind == "frame":
            base.update({"ch": "panel", "dir": item.dir, "hex": item.raw.hex(), "t_end_us": int(item.t1 - cap.t_first),
                         "wire": fmt.WIRE_NAMES[item.wire], "baud": item.baud, "cls": item.cls, "ck": item.ck,
                         "how": item.how, "src": item.src, "n": len(item.raw), "gap_in_us": int(item.gap_in),
                         "suspect": item.suspect})
        else:
            base.update({"ch": "note", "dir": item.dir, "hex": item.raw.hex(), "note": "unframed",
                         "t_end_us": int(item.t1 - cap.t_first), "wire": fmt.WIRE_NAMES[item.wire], "baud": item.baud,
                         "src": item.src, "n": len(item.raw)})
        yield base


# ---------------------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------------------

def first_of_each_class(frames, origin: float, limit: int = 24) -> str:
    """ "a5 02 +3.200 s, ab 0a +101.512 s": when each class first appears, in time order."""
    seen = []
    known = set()
    for f in frames:
        key = (f.dir, f.cls)
        if f.kind == "frame" and key not in known:
            known.add(key)
            seen.append("%s %s +%.3f s" % (DIR_NAMES.get(f.dir, "?"), f.cls, (f.t0 - origin) / 1e6))
    more = "" if len(seen) <= limit else " (and %d more classes)" % (len(seen) - limit)
    return ", ".join(seen[:limit]) + more


def summary_lines(d: va.Decoded, source: str = "", payload: bool = False, silence_s: float = 10.0,
                  marker_frames: int = 40):
    cap = d.cap
    out = []

    def line(tag, text):
        out.append("[%s] %s" % (tag, text))

    def show(frame):
        return (" " + frame.raw.hex()) if payload else ""

    hello = cap.hello or {}
    line("file", "%s, %d bytes, %.1f s of capture" % (source or "(memory)", cap.size, (cap.t_last - cap.t_first) / 1e6))
    if hello:
        line("tap", "%s, %s, capture clock %d Hz, tap pins A=GPIO%d B=GPIO%d, edge capture %s%s" % (
            hello["fw"], ("ESP32", "ESP32-S3")[hello["board"] & 1], cap.tick_hz if hello["edges"] else 0, hello["tap_pins"][0],
            hello["tap_pins"][1], "on" if hello["edges"] else "OFF", ", LOOPBACK TEST BUILD" if hello["loopback"] else ""))
    else:
        line("tap", "no hello record found: settings unknown")
    if cap.host_start:
        line("host", cap.host_start[1])
    for _t, text in cap.texts[:20]:
        line("tap.text", text)

    # Integrity.
    counts = ", ".join("%s %d" % (fmt.REC_NAMES.get(k, "type-%02x" % k), v) for k, v in sorted(cap.record_counts.items()))
    line("integrity.records", "%d good records (%s); %d CRC failures; %d bytes outside records; %d bytes of a cut-off record at the end" % (
        cap.records, counts, cap.crc_errors, cap.junk_bytes, cap.tail_bytes))
    for offset, junk in cap.junk_runs[:5]:
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in junk[:100])
        line("integrity.junk", "at file offset %d, %d bytes: %s" % (offset, len(junk), text))
    for before, after, missing in cap.seq_gaps[:20]:
        line("integrity.gap", "%d record(s) missing between %s and %s" % (missing, sec(cap, before or cap.t_first), sec(cap, after or cap.t_first)))
    if cap.heartbeats:
        hb = cap.heartbeats[-1]
        line("integrity.tap", "byte ring drops %d, edge ring drops %d, ring high-water %d/%d and %d/%d, output stalled %d ms, tap restarts %d" % (
            hb["byte_ring_drops"], hb["edge_ring_drops"], hb["byte_ring_high"], hello.get("byte_ring_items", 0),
            hb["edge_ring_high"], hello.get("edge_ring_items", 0), hb["out_stall_ms"], len(cap.restarts)))
        for w in (0, 1):
            s = hb["wire"][w]
            line("integrity.tap.%s" % fmt.WIRE_NAMES[w], "UART bytes %d, framing errors %d, breaks %d, FIFO overflows %d; edges %d, edges missed %d, storms %d" % (
                s["bytes"], s["frame_errs"], s["breaks"], s["fifo_ovf"], s["edges"], s["edge_missed"], s["storms"]))
    else:
        line("integrity.tap", "no heartbeat record found")
    for w in (0, 1):
        st = d.merge_stats[w]
        line("integrity.paths.%s" % fmt.WIRE_NAMES[w],
             "bytes from edges %d, from the UART %d; both agree on %d; edges only %d (UART at another rate: %d); "
             "UART only %d (of which %d filled a gap in the edges); UART bytes thrown out as wrong-rate noise %d; "
             "DISAGREEMENTS %d; bytes kept from doubtful edges %d; glitches removed %d; bursts at no known rate %d" % (
                 st["edge_bytes"], st["uart_bytes"], st["both"], st["edge_only_rate"] + st["edge_only_other"],
                 st["edge_only_rate"], st["uart_only"] + st["uart_filled"], st["uart_filled"], st["superseded"],
                 st["disagree"], st["suspect_bytes"], d.glitches[w], d.unknown_bursts[w]))
        for t, value, why in st["disagreements"][:5]:
            line("integrity.disagree.%s" % fmt.WIRE_NAMES[w], "at %s byte %02x: %s" % (sec(cap, t), value, why))
    disagree = sum(d.merge_stats[w]["disagree"] for w in (0, 1))
    if cap.losses or disagree:
        line("integrity.verdict", "LOSSES OR DAMAGE: %d kind(s), listed below. Frames near them may be incomplete" % (len(cap.losses) + (1 if disagree else 0)))
        for text in cap.losses:
            line("integrity.loss", text)
        if disagree:
            line("integrity.loss", "the two capture paths disagree on %d byte(s)" % disagree)
    else:
        line("integrity.verdict", "CLEAN: no record lost or damaged, no tap overflow, both capture paths agree")

    # Clock.
    lat = va.spread(d.edge_latency)
    if lat:
        line("timing.edges", "edge times are latched by hardware in %.1f ns steps. Placing them on the tap's microsecond clock: each record's own estimate differs from the best one nearby by median %.1f us, 99%% %.1f us, max %.1f us (n=%d records)" % (
            1e9 / cap.tick_hz, lat["med"], lat["p99"], lat["max"], lat["n"]))
    else:
        line("timing.edges", "no edge records: all times come from the UART interrupt and are about 9.5 bit times after each byte's start, plus interrupt latency")
    for baud, s in sorted(va.uart_lag(d).items()):
        line("timing.uart.%d" % baud, "UART interrupt after the 9.5 bit times a byte takes: median %.1f us, 99%% %.1f us, max %.1f us (n=%d)" % (
            s["med"], s["p99"], s["max"], s["n"]))

    for baud, s in sorted(va.uart_odd_lags(d).items()):
        line("timing.uart.odd.%d" % baud, "%d UART time stamps were NOT where expected: they came %.1f to %.1f bit times after the start edge (median %.1f; expected about 9.5)" % (
            s["n"], s["min"], s["max"], s["med"]))
    batched = sum(d.merge_stats[w]["batched"] for w in (0, 1))
    total_uart = sum(d.merge_stats[w]["uart_bytes"] for w in (0, 1))
    line("timing.uart.batched", "%d of %d UART bytes shared an interrupt with another byte, so their UART time stamp is late (edge times are not affected)" % (batched, total_uart))

    # Wires and rates.
    line("wires", "A = %s, B = %s (%s)" % (d.roles[0], d.roles[1], d.role_note))
    for w in (0, 1):
        tl = va.baud_timeline(d, w)
        line("baud.%s" % fmt.WIRE_NAMES[w], "; ".join("%s: %d" % (sec(cap, t), b) for t, b in tl[:40]) or "no traffic")
        for old, new in va.baud_switches(d, w)[:40]:
            line("baud.switch.%s" % fmt.WIRE_NAMES[w], "%d to %d: last frame at %d (%s) ended %s, first at %d (%s) began %s, %s apart" % (
                old.baud, new.baud, old.baud, old.cls or "unframed", sec(cap, old.t1), new.baud, new.cls or "unframed",
                sec(cap, new.t0), ms(new.t0 - old.t1)))
        tapline = va.uart_baud_timeline(cap, w)
        line("baud.tap.%s" % fmt.WIRE_NAMES[w], "the tap's own UART: " + "; ".join("%s: %d" % (sec(cap, t), b) for t, b in tapline[:40]))
    frames = va.real_frames(d)
    for i, f in enumerate(frames):
        if f.cls == "b0 00 41":
            ack = None
            for g in frames[i + 1 : i + 4]:
                if g.dir != f.dir and vf.is_ack(g.raw):
                    ack = g
                    break
            line("baud.command", "set-rate command (b0 00 41) %s at %s, %d baud%s%s" % (
                DIR_NAMES[f.dir], sec(cap, f.t0), f.baud,
                (", acknowledged after %s at %d baud" % (ms(ack.t0 - f.t1), ack.baud)) if ack else ", NOT acknowledged", show(f)))

    # Frame classes.
    counts = va.class_counts(d)
    for direction in ("tx", "rx"):
        total = sum(e["n"] for e in counts[direction].values())
        line("frames.%s" % DIR_NAMES[direction], "%d frames, %s" % (total, DIR_WORDS[direction]))
        for cls in sorted(counts[direction]):
            e = counts[direction][cls]
            forms = ", ".join("%s %d" % (k, v) for k, v in sorted(e["ck"].items()))
            hows = ", ".join("%s %d" % (k, v) for k, v in sorted(e["how"].items()) if k not in ("sum", "crc"))
            line("frames.%s.%s" % (DIR_NAMES[direction], tag(cls)), "%5d  %-34s checksum: %s%s" % (
                e["n"], vf.class_name(cls), forms, ("  framing: " + hows) if hows else ""))
    unframed = [f for f in d.frames if f.kind == "unframed"]
    line("unframed", "%d run(s), %d byte(s) that fit no frame" % (len(unframed), sum(len(f.raw) for f in unframed)))
    for f in unframed[:30]:
        line("unframed.%s" % fmt.WIRE_NAMES[f.wire], "%s, %d bytes at %d baud%s" % (
            sec(cap, f.t0), len(f.raw), f.baud, (": " + f.raw[:48].hex()) if payload else ""))
    gap_in = va.spread([f.gap_in for f in frames if len(f.raw) > 1])
    if gap_in:
        line("frames.inner-gap", "longest pause inside a frame: %s (95%%: %s)" % (ms(gap_in["max"]), ms(gap_in["p95"])))

    # Acknowledgements.
    for (direction, cls), e in sorted(va.ack_latency(d).items()):
        who = "panel" if direction == "tx" else "master"
        n = len(e["lat"]) + e["unacked"]
        line("ack.%s.%s" % (DIR_NAMES[direction], tag(cls)), "%s acknowledged %d of %d; latency %s" % (
            who, len(e["lat"]), n, spread_text(e["lat"])))

    # Replies.
    for (direction, cls, reply), values in sorted(va.reply_times(d).items()):
        line("reply.%s.%s" % (DIR_NAMES[direction], tag(cls)), "then %s %s: %s" % (
            DIR_NAMES["rx" if direction == "tx" else "tx"], reply, spread_text(values)))
    for cmd, values in sorted(va.b0_request_replies(d).items()):
        line("reply.b0.%s" % cmd, "request b0 01 %s to its b0 03 or b0 02 answer: %s" % (cmd, spread_text(values)))

    # Gaps.
    g = va.gaps(d)
    for direction in ("tx", "rx"):
        line("gap.%s.same" % DIR_NAMES[direction], "quiet time before a frame, since the same side's last frame: " + spread_text(g[direction]["same"]))
        line("gap.%s.turn" % DIR_NAMES[direction], "turnaround, since the other side's frame ended: " + spread_text(g[direction]["turn"]))
        for cls, values in sorted(g[direction]["turn_by_class"].items()):
            if len(values) >= 3:
                line("gap.%s.turn.%s" % (DIR_NAMES[direction], tag(cls)), spread_text(values))
    line("gap.overlap", "%d frame(s) began while the other side was still sending" % va.overlaps(d))
    for (direction, cls), values in sorted(va.cadence(d).items()):
        line("cadence.%s.%s" % (DIR_NAMES[direction], tag(cls)), "interval between frames of this class: " + spread_text(values))

    # Images.
    imgs = va.images(d)
    line("image", "%d camera file(s) seen" % len(imgs))
    to07, to_pack, to10, after10 = [], [], [], []
    for k, im in enumerate(imgs):
        last_data = im.data_frames[-1] if im.data_frames else im.header
        crc = {True: "CRC good", False: "CRC BAD", None: "CRC not checked"}[im.crc_ok]
        parts = ["zone %d capture %02x file %d%s" % (im.zone, im.capture_id, im.image_id, " (last)" if im.last else ""),
                 "header says %d bytes and %s files" % (im.size, "unknown" if im.total == 0xFF else str(im.total)),
                 "%d data frames, %d bytes, %s, %s" % (len(im.data_frames), len(im.data), "complete" if im.complete else "INCOMPLETE", crc)]
        if im.seq_errors:
            parts.append("%d sequence error(s)" % im.seq_errors)
        if im.resend_of is not None:
            parts.append("RESEND of file %d" % im.resend_of)
        if im.data_frames:
            pace = [b.t0 - a.t1 for a, b in zip([im.header] + im.data_frames[:-1], im.data_frames)]
            parts.append("gap between its frames median %s, max %s" % (ms(sorted(pace)[len(pace) // 2]), ms(max(pace))))
            parts.append("took %s" % ms(last_data.t1 - im.header.t0))
        if im.acks_during:
            parts.append("master sent %d plain acknowledgement(s) during the file" % im.acks_during)
        if im.ack07 is not None:
            to07.append(im.ack07.t0 - last_data.t1)
            parts.append("f4 07 (status %s) %s after the last data frame" % (im.ack07_status, ms(im.ack07.t0 - last_data.t1)))
            if im.panel_ack is not None:
                to_pack.append(im.panel_ack.t0 - im.ack07.t1)
                parts.append("panel acknowledged it after %s" % ms(im.panel_ack.t0 - im.ack07.t1))
            else:
                parts.append("panel did NOT acknowledge the f4 07 before the f4 10")
            if im.ack10 is not None:
                to10.append(im.ack10.t0 - im.ack07.t1)
                parts.append("f4 10 %s after the f4 07" % ms(im.ack10.t0 - im.ack07.t1))
                if im.panel_ack is not None:
                    parts.append("(%s after the panel's acknowledgement)" % ms(im.ack10.t0 - im.panel_ack.t1))
                if im.after10 is not None:
                    after10.append(im.after10.t0 - im.ack10.t1)
                    parts.append("panel then sent %s after %s" % (im.after10.cls, ms(im.after10.t0 - im.ack10.t1)))
            else:
                parts.append("NO f4 10 seen")
        else:
            parts.append("NO f4 07 seen: this file was never acknowledged")
        line("image.%d" % k, "%s: %s" % (sec(cap, im.header.t0), "; ".join(parts)))
    if imgs:
        line("image.ack07", "last data frame to f4 07: " + spread_text(to07))
        line("image.panel-ack", "f4 07 to the panel's acknowledgement: " + spread_text(to_pack))
        line("image.ack10", "f4 07 to f4 10: " + spread_text(to10))
        line("image.after10", "f4 10 to the panel's next frame: " + spread_text(after10))
        line("image.resends", "%d of %d files were sent again by the panel" % (sum(1 for im in imgs if im.resend_of is not None), len(imgs)))

    # Silences.
    quiet = va.silences(d, silence_s * 1e6)
    line("silence", "%d stretch(es) of %.0f s or more with one side silent" % (len(quiet), silence_s))
    for k, (direction, a, b, others) in enumerate(quiet[:30]):
        classes = {}
        for f in others:
            classes[f.cls] = classes.get(f.cls, 0) + 1
        said = ", ".join("%s x%d" % (c, n) for c, n in sorted(classes.items())) or "nothing"
        line("silence.%d" % k, "%s silent from %s for %.3f s; meanwhile the other side sent: %s" % (
            DIR_WORDS[direction].split(" to ")[0], sec(cap, a), (b - a) / 1e6, said))
        if others:
            line("silence.%d.first" % k, "first of each class: " + first_of_each_class(others, a))
        for f in others[:12]:
            line("silence.%d.frame" % k, "+%.3f s %s %s%s" % ((f.t0 - a) / 1e6, DIR_NAMES[f.dir], f.cls, show(f)))

    # Markers.
    line("marker", "%d marker(s)" % len(cap.markers))
    everything = [f for f in d.frames]
    for k, m in enumerate(cap.markers):
        line("marker.%d" % k, "%s \"%s\"%s" % (sec(cap, m["t_us"]), m["label"], "" if m["dev_valid"] else " (time is a guess: the tap was silent)"))
        limit = cap.markers[k + 1]["t_us"] if k + 1 < len(cap.markers) else float("inf")
        following = [f for f in everything if m["t_us"] <= f.t0 < limit]
        if following:
            classes = {}
            for f in following:
                key = "%s %s" % (DIR_NAMES.get(f.dir, "?"), f.cls or "(unframed bytes)")
                classes[key] = classes.get(key, 0) + 1
            line("marker.%d.classes" % k, "until the next marker: " + ", ".join("%s x%d" % kv for kv in sorted(classes.items())))
            line("marker.%d.first" % k, "first of each class: " + first_of_each_class(following, m["t_us"]))
        for f in following[:marker_frames]:
            line("marker.%d.frame" % k, "+%.3f s %s %s%s" % ((f.t0 - m["t_us"]) / 1e6, DIR_NAMES.get(f.dir, "?"), f.cls or "(unframed bytes)", show(f)))
        if len(following) > marker_frames:
            line("marker.%d.more" % k, "%d more frame(s) before the next marker: see the trace, or raise --marker-frames" % (len(following) - marker_frames))

    # Extracts for the open questions (bench/QUESTIONS.md).
    question_lines(d, line, show, payload)
    return out


def question_lines(d: va.Decoded, line, show, payload: bool) -> None:
    cap = d.cap
    frames = va.real_frames(d)
    panel = [f for f in frames if f.dir == "rx"]

    # Chunk lengths of b0 03 24, and what the panel lists in its "ask me" messages.
    lengths = {}
    ask = {}
    for f in panel:
        if f.cls == "b0 03 24":
            for _seq, _size, _index, length, _data in vf.b0_chunks(f.raw):
                lengths[length] = lengths.get(length, 0) + 1
        elif f.cls in ("b0 03 39", "b0 03 51"):
            for _seq, _size, _index, _length, data in vf.b0_chunks(f.raw):
                for sub in data:
                    ask.setdefault(f.cls, {})
                    ask[f.cls][sub] = ask[f.cls].get(sub, 0) + 1
    line("q.b0-24", "chunk lengths in b0 03 24: " + (", ".join("%d bytes x%d" % kv for kv in sorted(lengths.items())) or "none seen"))
    for cls in ("b0 03 39", "b0 03 51"):
        listed = ask.get(cls, {})
        line("q.ask-me.%s" % cls.split()[2], "subtypes the panel listed in %s: %s" % (
            cls, ", ".join("%02x x%d" % kv for kv in sorted(listed.items())) or "none seen"))

    # b0 03 13 (triggered zone): when it shows up.
    hits = [f for f in panel if f.cls == "b0 03 13"]
    line("q.b0-13", "%d b0 03 13 frame(s)%s" % (len(hits), (": " + ", ".join(sec(cap, f.t0) for f in hits[:20])) if hits else ""))

    # A paged reply: does the type 2 page come directly before its type 3 page?
    pages = together = 0
    for i, f in enumerate(panel):
        if f.cls.startswith("b0 02 "):
            pages += 1
            if i + 1 < len(panel) and panel[i + 1].cls in ("b0 03 " + f.cls.split()[2], f.cls):
                together += 1
    line("q.b0-pages", "%d b0 02 page(s), %d followed directly by the same subtype" % (pages, together))

    # a7: count ff or an event code of 00.
    a7 = [f for f in panel if f.cls == "a7"]
    odd = [f for f in a7 if f.raw[2] == 0xFF or (f.raw[2] not in (0, 0xFF) and 0 in f.raw[4 : 4 + 2 * min(f.raw[2], 4) : 2])]
    line("q.a7", "%d a7 frame(s), %d with count ff or an event code of 00%s" % (
        len(a7), len(odd), (": " + ", ".join(sec(cap, f.t0) for f in odd[:10])) if odd else ""))
    for f in a7[:60]:
        line("q.a7.frame", "%s count %02x%s" % (sec(cap, f.t0), f.raw[2], show(f)))

    # a5 04 (status with a device number): listed with its place in time, for the arm markers.
    a504 = [f for f in panel if f.cls == "a5 04"]
    line("q.a5-04", "%d a5 04 frame(s)%s" % (len(a504), "" if payload else " (run with --payload to see their bytes)"))
    if payload:
        for f in a504[:80]:
            line("q.a5-04.frame", "%s %s" % (sec(cap, f.t0), f.raw.hex()))

    # Arm, disarm and bypass commands.
    for cls, what in (("a1", "arm, disarm or mute"), ("aa", "bypass")):
        sent = [f for f in frames if f.dir == "tx" and f.cls == cls]
        line("q.cmd.%s" % cls, "%d %s command(s) from the master%s" % (len(sent), what, (": " + ", ".join(sec(cap, f.t0) for f in sent[:20])) if sent else ""))

    # EPROM reads: which addresses the master fetched.
    reads = [f for f in frames if f.dir == "tx" and f.cls == "3e" and len(f.raw) >= 6]
    blocks = [f for f in panel if f.cls == "3f" and len(f.raw) >= 5]
    spans = sorted((f.raw[2] | (f.raw[3] << 8), f.raw[4] | (f.raw[5] << 8)) for f in reads)
    covered = lambda addr: any(a <= addr < a + n for a, n in spans)  # noqa: E731
    line("q.eprom", "%d read request(s), %d data block(s); address 768 %s, address 785 %s" % (
        len(reads), len(blocks), "read" if covered(768) else "not read", "read" if covered(785) else "not read"))
    if payload:
        for f in blocks:
            addr = f.raw[2] | (f.raw[3] << 8)
            n = f.raw[4]
            for want in (768, 785):
                if addr <= want < addr + n:
                    line("q.eprom.%d" % want, "value %02x" % f.raw[5 + want - addr])

    # Start-up: the first frames of each side.
    for direction in ("tx", "rx"):
        first = [f for f in frames if f.dir == direction][:12]
        line("q.first.%s" % DIR_NAMES[direction], "first frames: " + (", ".join("%s %s@%d" % (sec(cap, f.t0), f.cls, f.baud) for f in first) or "none"))


# ---------------------------------------------------------------------------------------
# Loopback check
# ---------------------------------------------------------------------------------------

def loopback_check(d: va.Decoded):
    """Compare a capture made with the loopback build against the test script.

    Returns (passed, lines). Every complete cycle in the capture must hold every frame of the
    script, in order, on the right wire, at the right rate, and with no loss anywhere.
    """
    import loopback_script as ls

    cap = d.cap
    lines = []
    ok = True

    def check(passed, text):
        nonlocal ok
        lines.append("%s  %s" % ("ok  " if passed else "FAIL", text))
        if not passed:
            ok = False

    hello = cap.hello or {}
    check(bool(hello), "the tap sent a hello record")
    check(bool(hello.get("loopback")), "the firmware is the loopback test build")
    cycles = [ev for ev in cap.events if ev["code"] == fmt.EV_LOOP_CYCLE]
    check(len(cycles) >= 2, "at least one complete test cycle was captured (%d cycle marks)" % len(cycles))
    if cycles:
        check(cycles[0]["b"] == ls.script_id(), "the firmware's test script matches this tool (id %08x, tool %08x)" % (cycles[0]["b"], ls.script_id()))
    expected = ls.expected_frames()
    complete = 0
    for k in range(len(cycles) - 1):
        lo, hi = cycles[k]["t_us"], cycles[k + 1]["t_us"]
        good = True
        for w, name in ((0, "A"), (1, "B")):
            got = [f for f in d.frames if f.wire == w and lo <= f.t0 < hi]
            got_frames = [(f.baud, f.raw) for f in got if f.kind == "frame"]
            want = [(baud, frame) for _step, baud, frame in expected[name]]
            if got_frames != want or any(f.kind != "frame" for f in got):
                good = False
                for i in range(max(len(want), len(got_frames))):
                    g = got_frames[i] if i < len(got_frames) else None
                    e = want[i] if i < len(want) else None
                    if g != e:
                        lines.append("      cycle %d wire %s frame %d: expected %s, got %s" % (
                            k, name, i, ("%d baud %s" % (e[0], e[1][:16].hex())) if e else "nothing",
                            ("%d baud %s" % (g[0], g[1][:16].hex())) if g else "nothing"))
                        break
                extra = [f for f in got if f.kind != "frame"]
                if extra:
                    lines.append("      cycle %d wire %s: %d run(s) of bytes that fit no frame" % (k, name, len(extra)))
        if good:
            complete += 1
    check(len(cycles) >= 2 and complete == len(cycles) - 1, "every frame of every complete cycle was decoded exactly (%d of %d cycles)" % (complete, max(len(cycles) - 1, 0)))

    for w in (0, 1):
        st = d.merge_stats[w]
        name = fmt.WIRE_NAMES[w]
        check(st["edge_bytes"] > 0, "wire %s: the edge path delivered bytes (%d)" % (name, st["edge_bytes"]))
        check(st["uart_bytes"] > 0, "wire %s: the UART path delivered bytes (%d)" % (name, st["uart_bytes"]))
        check(st["both"] > 0.3 * st["edge_bytes"], "wire %s: the two paths agree byte for byte wherever the tap's UART was at the right rate (%d of %d bytes; the rest were sent while it was still at the other rate, which this test does on purpose)" % (name, st["both"], st["edge_bytes"]))
        check(st["disagree"] == 0, "wire %s: the two paths never disagree (%d)" % (name, st["disagree"]))
        check(d.unknown_bursts[w] == 0, "wire %s: every burst has a known rate" % name)
        rates = set(b for _t, b in va.baud_timeline(d, w))
        check(rates >= {9600, 38400}, "wire %s: both 9600 and 38400 were seen (%s)" % (name, sorted(rates)))
        follows = [ev for ev in cap.events if ev["code"] == fmt.EV_BAUD_BY_EDGES and (ev["wire"] & 1) == w]
        check(len(follows) >= 2, "wire %s: the tap moved its UART to follow the rate (%d times)" % (name, len(follows)))
    check(not cap.losses, "no loss or damage anywhere (%d kinds reported)" % len(cap.losses))
    for text in cap.losses:
        lines.append("      " + text)
    lat = va.spread(d.edge_latency)
    if lat:
        lines.append("info  edges are placed on the tap clock to within: median %.1f us, 99%% %.1f us, max %.1f us (spread between records)" % (lat["med"], lat["p99"], lat["max"]))
    for baud, s in sorted(va.uart_lag(d).items()):
        lines.append("info  UART time stamp at %d baud: 9.5 bit times after the start edge plus median %.1f us, 99%% %.1f us, max %.1f us" % (baud, s["med"], s["p99"], s["max"]))
        check(-0.6 * va.bit_us(baud) < s["med"] < 0.6 * va.bit_us(baud), "UART time stamps at %d baud land where expected" % baud)
    for baud, s in sorted(va.uart_odd_lags(d).items()):
        lines.append("note  %d UART time stamps at %d baud came %.1f to %.1f bit times after the start edge (median %.1f), not the expected 9.5. The bytes are right; report this figure" % (
            s["n"], baud, s["min"], s["max"], s["med"]))
    batched = sum(d.merge_stats[w]["batched"] for w in (0, 1))
    total_uart = sum(d.merge_stats[w]["uart_bytes"] for w in (0, 1))
    if total_uart and batched > 0.02 * total_uart:
        lines.append("note  %d of %d UART bytes shared an interrupt with another byte. The bytes are right and edge times are exact, but the UART path is not giving one interrupt per byte on this board; report this figure" % (batched, total_uart))
    # The script's quiet times are known. Measuring them shows that the time stamps are sound.
    # The test transmitter waits with a 1 ms tick, so a quiet time may come out up to 2 ms
    # long, never short.
    steps = ls.build_steps()
    worst_short = 0.0
    worst_long = 0.0
    measured = 0
    for k in range(len(cycles) - 1):
        lo, hi = cycles[k]["t_us"], cycles[k + 1]["t_us"]
        per_wire = {}
        for w, name in ((0, "A"), (1, "B")):
            per_wire[name] = [f for f in d.frames if f.wire == w and f.kind == "frame" and lo <= f.t0 < hi]
        index = {"A": 0, "B": 0}
        prev_end = None
        prev_gap = 0
        for s in steps:
            starts = []
            ends = []
            for name, key in (("A", "frames_a"), ("B", "frames_b")):
                count = len(s[key])
                got = per_wire[name][index[name] : index[name] + count]
                index[name] += count
                if len(got) == count and count:
                    starts.append(got[0].t0)
                    ends.append(got[-1].t1)
            if not starts:
                prev_end = None
                continue
            if prev_end is not None:
                error = (min(starts) - prev_end) - prev_gap * 1000.0
                worst_short = min(worst_short, error)
                worst_long = max(worst_long, error)
                measured += 1
            prev_end = max(ends)
            prev_gap = s["gap_ms"]
    if measured:
        lines.append("info  %d scripted quiet times measured: shortest came out %.0f us under, longest %.0f us over" % (measured, -worst_short, worst_long))
        check(worst_short > -300.0 and worst_long < 5000.0, "scripted quiet times are measured correctly (never short, at most a few ms long)")
    lines.append("RESULT: %s" % ("PASS" if ok else "FAIL"))
    return ok, lines


# ---------------------------------------------------------------------------------------
# Self-test
# ---------------------------------------------------------------------------------------

def selftest(verbose: bool = True) -> bool:
    """Decode a made-up, deliberately damaged capture and check the result."""
    import synth

    ok = True

    def check(passed, text):
        nonlocal ok
        if verbose or not passed:
            print("%s  %s" % ("ok  " if passed else "FAIL", text))
        if not passed:
            ok = False

    stream, link, facts = synth.selftest_stream()
    cap = va.load(stream)
    d = va.decode(cap)
    for w, name in ((0, "A"), (1, "B")):
        got = [f.raw for f in d.frames if f.wire == w and f.kind == "frame"]
        check(got == link.expected[w], "wire %s: all %d frames recovered in order, through a rate switch, lost edges, lost bytes and damaged records" % (name, len(link.expected[w])))
    junk = [f.raw for f in d.frames if f.kind == "unframed"]
    check(junk == [facts["junk"]], "bytes that fit no frame are reported, not dropped")
    check(d.roles == ["master", "panel"], "the wires are told apart by what is said on them")
    check(cap.crc_errors >= 2 and len(cap.seq_gaps) == 2, "damaged records are counted (%d CRC failures, %d sequence gaps)" % (cap.crc_errors, len(cap.seq_gaps)))
    check(cap.junk_bytes > 80, "text between records is skipped and counted (%d bytes)" % cap.junk_bytes)
    check(any("dropped" in text and "edges" in text for text in cap.losses), "an edge overflow in the tap is reported")
    check(any("dropped" in text and "UART bytes" in text for text in cap.losses), "a byte overflow in the tap is reported")
    switches = va.baud_switches(d, 0)
    first = switches[0] if switches else None
    check(first is not None and first[0].baud == 9600 and first[1].baud == 38400
          and abs(first[1].t0 - facts["first_38400_start"]) < 3.0, "the rate switch is found to within a few microseconds")
    acks = va.ack_latency(d)
    lat = acks.get(("tx", "a2"), {"lat": []})["lat"]
    check(bool(lat) and all(abs(x - synth.ACK_DELAY_MS * 1000) < 2.0 for x in lat), "acknowledgement latency is measured to the microsecond (%s)" % spread_text(lat))
    imgs = va.images(d)
    check(len(imgs) == 1 and imgs[0].complete and imgs[0].crc_ok is True and imgs[0].ack07 is not None
          and imgs[0].ack10 is not None and imgs[0].panel_ack is not None, "the camera file and its two acknowledgements are followed")
    quiet = [s for s in va.silences(d, 10e6) if s[0] == "tx"]
    check(bool(quiet) and len(quiet[-1][3]) == 4, "the master's silence and what the panel did in it are found")
    check(len(cap.markers) == 4, "markers are kept (%d)" % len(cap.markers))
    lines = list(summary_lines(d, "selftest"))
    check(any(l.startswith("[integrity.verdict] LOSSES") for l in lines), "the summary says plainly that this capture has losses")
    trace = list(trace_lines(d, "selftest"))
    flat = all(isinstance(v, (str, int, bool)) for obj in trace for v in obj.values())
    check(flat and trace[0]["schema"] == 1, "the trace is flat JSON Lines with a header (%d lines)" % len(trace))

    # A clean capture must be called clean.
    clean_link, _facts = synth.selftest_link()
    clean = va.decode(va.load(synth.render(clean_link)))
    clean_lines = list(summary_lines(clean, "clean"))
    check(any(l.startswith("[integrity.verdict] CLEAN") for l in clean_lines), "a capture with no faults is reported as clean")
    print("SELFTEST: %s" % ("PASS" if ok else "FAIL"))
    return ok


# ---------------------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------------------

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Decode a raw vtap capture into a frame trace and a summary.")
    ap.add_argument("capture", nargs="?", help="the .vtap file written by capture.py")
    ap.add_argument("--out", help="folder for the trace and summary (default: beside the capture)")
    ap.add_argument("--payload", action="store_true", help="show frame bytes in the summary (they can hold codes)")
    ap.add_argument("--silence", type=float, default=10.0, help="seconds of quiet that count as a silence (default 10)")
    ap.add_argument("--marker-frames", type=int, default=40, help="how many frames to list after each marker (default 40)")
    ap.add_argument("--wire-a", choices=("master", "panel"), help="say which side wire A carries, in place of working it out")
    ap.add_argument("--no-files", action="store_true", help="print the summary only, write nothing")
    ap.add_argument("--images", action="store_true", help="also write each complete camera file (picture or sound) beside the trace")
    ap.add_argument("--loopback-check", action="store_true", help="check a loopback test capture against the test script")
    ap.add_argument("--selftest", action="store_true", help="run the built-in check on made-up data and exit")
    args = ap.parse_args(argv)

    if args.selftest:
        return 0 if selftest() else 1
    if not args.capture:
        ap.error("give a capture file, or --selftest")

    cap = va.load(args.capture)
    roles = None
    if args.wire_a:
        roles = [args.wire_a, "panel" if args.wire_a == "master" else "master"]
    d = va.decode(cap, roles)

    if args.loopback_check:
        ok, lines = loopback_check(d)
        print("\n".join(lines))
        return 0 if ok else 1

    name = os.path.basename(args.capture)
    lines = summary_lines(d, name, args.payload, args.silence, args.marker_frames)
    text = "\n".join(lines) + "\n"
    sys.stdout.write(text)
    if args.no_files:
        return 0
    out_dir = args.out or os.path.dirname(os.path.abspath(args.capture))
    try:
        out_dir = vtap_paths.require_output_dir(out_dir)
    except PermissionError as ex:
        print("\n" + str(ex), file=sys.stderr)
        return 2
    stem = os.path.join(out_dir, name[:-5] if name.endswith(".vtap") else name)
    for path, body in ((stem + ".summary.txt", text),
                       (stem + ".trace.jsonl", "".join(json.dumps(obj, separators=(",", ":")) + "\n" for obj in trace_lines(d, name)))):
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w") as handle:
            handle.write(body)
        print("wrote " + path, file=sys.stderr)
    if args.images:
        for k, image in enumerate(va.images(d)):
            if not image.complete:
                continue
            data = bytes(image.data)
            ext = "jpg" if data[:2] == b"\xff\xd8" else "wav" if data[:4] == b"RIFF" else "bin"
            path = "%s.file%02d-zone%d.%s" % (stem, k, image.zone, ext)
            fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "wb") as handle:
                handle.write(data)
            print("wrote " + path, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
