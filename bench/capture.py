#!/usr/bin/env python3
"""capture.py: record the vtap stream from the tap's USB serial port.

    python3 capture.py --list
    python3 capture.py /dev/cu.usbserial-XXXX --out ../private/bench --label cold-start
    python3 capture.py /dev/cu.usbserial-XXXX --out ../private/bench --loopback-check
    python3 capture.py --selftest

What it does:

* opens the serial device (raw, 921600 baud unless --baud says otherwise) and only reads it;
* writes every byte the tap sends, unchanged, to a new file vtap-<date>-<time>-<label>.vtap
  in the --out folder;
* checks every record as it arrives and shows one status line: bytes per wire, the rate of
  each wire, and every kind of loss counter;
* lets you type a marker at any moment ("arm away pressed" then Enter). The marker is stored
  in the file as its own record, between two tap records;
* stops cleanly on Ctrl-C.

The --out folder must not be inside a git work tree, unless git ignores it. A capture can hold
alarm codes and pictures.

Standard library only. Runs on the system Python (3.9) and on Homebrew Python.
"""

from __future__ import annotations

import argparse
import fcntl
import glob
import os
import select
import signal
import struct
import sys
import termios
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import vtap_format as fmt  # noqa: E402
import vtap_paths  # noqa: E402

VERSION = "capture.py 1.0.0"
DEFAULT_BAUD = 921600
IOSSIOSPEED_64 = 0x80085402   # macOS: set any speed, 8-byte argument
IOSSIOSPEED_32 = 0x80045402   # macOS: set any speed, 4-byte argument
DEVICE_PATTERNS = ("/dev/cu.usbserial*", "/dev/cu.SLAB_USBtoUART*", "/dev/cu.wchusbserial*", "/dev/cu.usbmodem*",
                   "/dev/ttyUSB*", "/dev/ttyACM*")


def list_devices(patterns=DEVICE_PATTERNS):
    """Names of serial devices that could be the tap. Looks at names only, opens nothing."""
    found = []
    for pattern in patterns:
        found.extend(sorted(glob.glob(pattern)))
    return found


# ---------------------------------------------------------------------------------------
# Serial port (read only)
# ---------------------------------------------------------------------------------------

def open_serial(path: str, baud: int, strict: bool = True, settle: float = 0.15) -> int:
    """Open a serial device raw and return its file descriptor.

    Nothing is ever written to the device. With ``strict`` off, a device that refuses the
    speed (a pseudo-terminal in the self-test) is accepted as it is.

    Opening the port can restart a dev board through its modem lines. ``settle`` is a short
    wait before the input is emptied, so that a recording does not begin with a few records
    from before such a restart.
    """
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        try:
            fcntl.ioctl(fd, termios.TIOCEXCL)
        except OSError:
            pass
        attrs = termios.tcgetattr(fd)
        attrs[0] = 0                                            # no input translation
        attrs[1] = 0                                            # no output translation
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # 8 data bits, no modem lines, no hang-up on close
        attrs[3] = 0                                            # no echo, no line editing, no signals
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        std = getattr(termios, "B%d" % baud, None)
        attrs[4] = attrs[5] = std if std is not None else termios.B9600
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        if std is None:
            # A native USB port (the ESP32-S3) is not a real UART: its speed setting means
            # nothing, so a refusal there does not matter.
            native_usb = "usbmodem" in os.path.basename(path) or "ttyACM" in os.path.basename(path)
            _set_custom_speed(fd, baud, strict and not native_usb)
        # Rest the modem lines. On a dev board they reach the reset circuit: RTS first, then
        # DTR, is the order that does not pulse the reset pin.
        for line in (termios.TIOCM_RTS, termios.TIOCM_DTR):
            try:
                fcntl.ioctl(fd, termios.TIOCMBIC, struct.pack("I", line))
            except OSError:
                pass
        if settle > 0:
            time.sleep(settle)
        termios.tcflush(fd, termios.TCIFLUSH)
    except Exception:
        os.close(fd)
        raise
    return fd


def _set_custom_speed(fd: int, baud: int, strict: bool) -> None:
    if sys.platform == "darwin":
        for request, packed in ((IOSSIOSPEED_64, struct.pack("Q", baud)), (IOSSIOSPEED_32, struct.pack("I", baud))):
            try:
                fcntl.ioctl(fd, request, packed)
                return
            except OSError:
                continue
    if strict:
        raise OSError("this device does not accept %d baud" % baud)


# ---------------------------------------------------------------------------------------
# Recorder
# ---------------------------------------------------------------------------------------

class Recorder:
    """Writes the tap's bytes to the capture file and keeps the live figures.

    Tap bytes go to the file exactly as received. The recorder's own records (start, marker,
    clock, end) are only ever written between two tap records, never inside one: the bytes of
    a tap record that is still arriving are held back until it is whole.
    """

    def __init__(self, path: str, info: str, clock=time.time) -> None:
        self.path = path
        self.clock = clock
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        self.file = os.fdopen(fd, "wb")
        self.parser = fmt.StreamParser()
        self.host_seq = 0
        self.started = clock()
        self.raw_bytes = 0
        self.file_bytes = 0
        self.written = 0            # how much of the tap stream is in the file
        self.pending = bytearray()  # tap bytes not yet written (part of a record)
        self.hello = None
        self.heartbeat = None
        self.last_dev_us = None
        self.last_dev_host = None
        self.last_record_host = None
        self.last_seq = None
        self.seq_gaps = 0
        self.records_lost = 0
        self.transit = 0
        self._have = [[0, 0], [0, 0]]
        self._mark = None
        self.events = {}
        self.setup_errors = 0
        self.restarts = 0
        self.markers = 0
        self.texts = []
        self.next_clock = self.started + 5.0
        self._host(fmt.HOST_START, fmt.pack_host_start(self._now_us(), info))

    def _now_us(self) -> int:
        return int(self.clock() * 1e6)

    def _host(self, rtype: int, payload: bytes) -> None:
        rec = fmt.pack_record(rtype, self.host_seq, payload)
        self.host_seq = (self.host_seq + 1) & 0xFFFF
        self.file.write(rec)
        self.file_bytes += len(rec)

    def feed(self, data: bytes) -> None:
        """Take bytes from the tap."""
        if not data:
            return
        self.raw_bytes += len(data)
        self.pending += data
        records = self.parser.feed(data)
        # Everything the parser is done with (whole records and junk) can go to the file.
        done = self.parser.consumed - self.written
        if done > 0:
            self.file.write(self.pending[:done])
            self.file_bytes += done
            del self.pending[:done]
            self.written += done
        now = self.clock()
        for rec in records:
            self._note(rec, now)

    def _note(self, rec, now: float) -> None:
        self.last_record_host = now
        if rec.is_host:
            return   # a tap never sends these; one in the stream is kept in the file but not trusted
        if self.last_seq is not None:
            missing = (rec.seq - self.last_seq - 1) & 0xFFFF
            if missing and not (rec.rtype == fmt.REC_HELLO and rec.payload[1:2] and rec.payload[1] & fmt.HELLO_FIRST):
                self.seq_gaps += 1
                self.records_lost += missing
        self.last_seq = rec.seq
        t = fmt.record_time(rec)
        if t is not None:
            self.last_dev_us = t
            self.last_dev_host = now
        try:
            if rec.rtype == fmt.REC_HELLO:
                hello = fmt.parse_hello(rec.payload)
                if hello["first"] and self.hello is not None:
                    self.restarts += 1
                    self._mark = None
                self.hello = hello
            elif rec.rtype == fmt.REC_HEARTBEAT:
                hb = fmt.parse_heartbeat(rec.payload)
                if self._mark is not None:
                    for w in (0, 1):
                        for path, key in ((0, "sent_bytes"), (1, "sent_edges")):
                            sent = (hb["wire"][w][key] - self._mark[0]["wire"][w][key]) & 0xFFFFFFFF
                            got = self._have[w][path] - self._mark[1][w][path]
                            if sent > got:
                                self.transit += sent - got
                self._mark = (hb, [list(self._have[0]), list(self._have[1])])
                self.heartbeat = hb
            elif rec.rtype == fmt.REC_BYTES:
                wire, items = fmt.parse_bytes(rec.payload)
                self._have[wire & 1][0] += len(items)
            elif rec.rtype == fmt.REC_EDGES:
                wire, _t, edges = fmt.parse_edges(rec.payload)
                self._have[wire & 1][1] += len(edges)
            elif rec.rtype == fmt.REC_EVENT:
                ev = fmt.parse_event(rec.payload)
                self.events[ev["name"]] = self.events.get(ev["name"], 0) + 1
                if ev["code"] == fmt.EV_SETUP_ERROR:
                    self.setup_errors += 1
            elif rec.rtype == fmt.REC_TEXT:
                self.texts.append(fmt.parse_text(rec.payload)[1])
        except Exception:   # a record with a good CRC and a body this tool cannot read
            self.events["unreadable-record"] = self.events.get("unreadable-record", 0) + 1

    def device_time(self):
        """(estimated tap time now in microseconds, whether the estimate is fresh)."""
        if self.last_dev_us is None:
            return 0, False
        age = self.clock() - self.last_dev_host
        return int(self.last_dev_us + age * 1e6), age < 2.0

    def marker(self, label: str) -> None:
        label = label.strip()
        if not label:
            return
        dev_us, fresh = self.device_time()
        self._host(fmt.HOST_MARKER, fmt.pack_host_marker(self._now_us(), dev_us, fresh, label))
        self.markers += 1
        self.file.flush()

    def tick(self) -> None:
        """Call often. Writes a clock record every five seconds."""
        now = self.clock()
        if now >= self.next_clock:
            dev_us, fresh = self.device_time()
            self._host(fmt.HOST_CLOCK, fmt.pack_host_clock(self._now_us(), dev_us, fresh))
            self.next_clock = now + 5.0
            self.file.flush()

    def problems(self) -> list:
        """Every kind of loss seen so far, as short labels with counts."""
        out = []
        hb = self.heartbeat
        if hb:
            fifo = hb["wire"][0]["fifo_ovf"] + hb["wire"][1]["fifo_ovf"]
            missed = hb["wire"][0]["edge_missed"] + hb["wire"][1]["edge_missed"]
            storms = hb["wire"][0]["storms"] + hb["wire"][1]["storms"]
            for label, value in (("byte-ring", hb["byte_ring_drops"]), ("edge-ring", hb["edge_ring_drops"]),
                                 ("uart-fifo", fifo), ("edge-missed", missed), ("storms", storms)):
                if value:
                    out.append("%s %d" % (label, value))
        for label, value in (("crc", self.parser.crc_errors), ("records-lost", self.records_lost),
                             ("lost-in-transit", self.transit), ("tap-restarts", self.restarts),
                             ("setup-errors", self.setup_errors)):
            if value:
                out.append("%s %d" % (label, value))
        return out

    def status(self) -> str:
        now = self.clock()
        elapsed = int(now - self.started)
        parts = ["%02d:%02d:%02d" % (elapsed // 3600, elapsed // 60 % 60, elapsed % 60)]
        hb = self.heartbeat
        if self.last_record_host is None:
            parts.append("NO RECORDS FROM THE TAP YET")
        elif now - self.last_record_host > 2.0:
            parts.append("TAP SILENT FOR %d s" % int(now - self.last_record_host))
        if hb:
            for w in (0, 1):
                s = hb["wire"][w]
                # "idle-hi" is a healthy serial line at rest. "LOW" means the wire is low right
                # now: mid-byte, not connected, or the far end has no power.
                parts.append("%s %d baud %d B %s" % (fmt.WIRE_NAMES[w], s["uart_baud"], s["bytes"],
                                                     "idle-hi" if s["level"] else "LOW"))
            if (self.hello or {}).get("edges") and hb["wire"][0]["bytes"] + hb["wire"][1]["bytes"] > 50 \
                    and hb["wire"][0]["edges"] + hb["wire"][1]["edges"] == 0:
                parts.append("NO EDGES (UART path only)")
        if (self.hello or {}).get("loopback"):
            parts.append("LOOPBACK TEST BUILD: NOT FOR THE PANEL")
        problems = self.problems()
        parts.append("LOSS: " + ", ".join(problems) if problems else "no loss")
        if self.parser.junk_bytes:
            parts.append("junk %d B" % self.parser.junk_bytes)
        parts.append("file %.1f kB" % (self.file_bytes / 1000.0))
        parts.append("markers %d" % self.markers)
        return " | ".join(parts)

    def close(self) -> None:
        if self.file.closed:
            return
        stats = "tap_bytes=%d records=%d crc_errors=%d junk_bytes=%d records_lost=%d lost_in_transit=%d markers=%d cut_tail=%d" % (
            self.raw_bytes, self.parser.records, self.parser.crc_errors, self.parser.junk_bytes, self.records_lost,
            self.transit, self.markers, len(self.pending))
        self._host(fmt.HOST_END, fmt.pack_host_start(self._now_us(), stats))
        if self.pending:
            # A record that was still arriving when we stopped. Kept, so the file holds every byte.
            self.file.write(self.pending)
            self.file_bytes += len(self.pending)
            self.written += len(self.pending)
            del self.pending[:]
        self.file.flush()
        os.fsync(self.file.fileno())
        self.file.close()


# ---------------------------------------------------------------------------------------
# Keyboard and status line
# ---------------------------------------------------------------------------------------

class Console:
    """One status line with a marker prompt at its end. Falls back to plain lines when not on a terminal."""

    def __init__(self, in_fd: int, out) -> None:
        self.in_fd = in_fd
        self.out = out
        self.tty = os.isatty(in_fd) and out.isatty()
        self.saved = None
        self.text = ""
        self.partial = b""
        self.eof = False
        if self.tty:
            self.saved = termios.tcgetattr(in_fd)
            attrs = termios.tcgetattr(in_fd)
            attrs[3] &= ~(termios.ICANON | termios.ECHO)   # key by key, no echo; Ctrl-C still works
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 0
            termios.tcsetattr(in_fd, termios.TCSANOW, attrs)

    def restore(self) -> None:
        if self.saved is not None:
            termios.tcsetattr(self.in_fd, termios.TCSANOW, self.saved)
            self.saved = None
            self.out.write("\n")
            self.out.flush()

    def read(self) -> tuple:
        """Returns (finished marker labels, whether the user asked to stop)."""
        labels = []
        stop = False
        try:
            data = os.read(self.in_fd, 1024)
        except (BlockingIOError, InterruptedError):
            return labels, stop
        except OSError:
            self.eof = True
            return labels, stop
        if not data:
            self.eof = True
            return labels, stop
        if not self.tty:
            self.partial += data
            while b"\n" in self.partial:
                line, self.partial = self.partial.split(b"\n", 1)
                labels.append(line.decode("utf-8", "replace"))
            return labels, stop
        for ch in data.decode("utf-8", "replace"):
            if ch in ("\r", "\n"):
                if self.text.strip():
                    labels.append(self.text)
                self.text = ""
            elif ch in ("\x7f", "\x08"):
                self.text = self.text[:-1]
            elif ch == "\x04" and not self.text:
                stop = True
            elif ch == "\x15":
                self.text = ""
            elif ch >= " ":
                self.text += ch
        return labels, stop

    def show(self, status: str) -> None:
        if self.tty:
            width = 0
            try:
                width = os.get_terminal_size(self.out.fileno()).columns
            except OSError:
                pass
            line = "%s | marker> %s" % (status, self.text)
            if width and len(line) > width - 1:
                keep = width - 1 - len(" | marker> " + self.text) - 3
                line = "%s... | marker> %s" % (status[: max(keep, 10)], self.text)
            self.out.write("\r\x1b[K" + line)
        else:
            self.out.write(status + "\n")
        self.out.flush()

    def note(self, text: str) -> None:
        """A line that stays on screen."""
        if self.tty:
            self.out.write("\r\x1b[K" + text + "\n")
        else:
            self.out.write(text + "\n")
        self.out.flush()


# ---------------------------------------------------------------------------------------
# Main loop
# ---------------------------------------------------------------------------------------

class _Stop(Exception):
    pass


def run(dev_fd: int, recorder: Recorder, console: Console, duration: float = 0.0, status_every: float = 0.5,
        clock=time.time) -> int:
    """Read the tap until told to stop. Returns 0, or 3 if the device went away."""
    def on_signal(_signum, _frame):
        raise _Stop()

    old = {}
    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            old[sig] = signal.signal(sig, on_signal)
        except ValueError:   # not the main thread (the self-test)
            pass
    result = 0
    next_status = 0.0
    deadline = clock() + duration if duration > 0 else None
    seen_text = 0
    try:
        while True:
            watch = [dev_fd]
            if not console.eof:
                watch.append(console.in_fd)
            ready, _, _ = select.select(watch, [], [], 0.1)
            if dev_fd in ready:
                try:
                    data = os.read(dev_fd, 65536)
                except (BlockingIOError, InterruptedError):
                    data = None
                except OSError:
                    data = b""
                if data == b"":
                    console.note("The tap's serial device went away (USB unplugged?). Stopping.")
                    result = 3
                    break
                if data:
                    recorder.feed(data)
            if console.in_fd in ready:
                labels, stop = console.read()
                for label in labels:
                    recorder.marker(label)
                    console.note("marker %d stored: %s" % (recorder.markers, label.strip()))
                if stop:
                    break
            recorder.tick()
            while seen_text < len(recorder.texts):
                console.note("tap says: " + recorder.texts[seen_text])
                seen_text += 1
            now = clock()
            if now >= next_status:
                console.show(recorder.status())
                next_status = now + status_every
            if deadline is not None and now >= deadline:
                break
    except (_Stop, KeyboardInterrupt):
        pass
    finally:
        for sig, handler in old.items():
            signal.signal(sig, handler)
    return result


def capture_name(label: str, when=None) -> str:
    stamp = time.strftime("%Y%m%d-%H%M%S", time.localtime(when))
    safe = "".join(ch if ch.isalnum() or ch in "-_" else "-" for ch in label.strip())[:40].strip("-")
    return "vtap-%s%s.vtap" % (stamp, ("-" + safe) if safe else "")


def final_report(recorder: Recorder) -> list:
    out = ["capture file: %s (%d bytes)" % (recorder.path, recorder.file_bytes),
           "tap bytes %d, good records %d, markers %d" % (recorder.raw_bytes, recorder.parser.records, recorder.markers)]
    problems = recorder.problems()
    if recorder.parser.records == 0:
        out.append("NOTHING VALID WAS RECEIVED. Check the device name, the baud rate and that the tap firmware is flashed.")
    elif problems:
        out.append("LOSS OR DAMAGE SEEN: " + ", ".join(problems))
    else:
        out.append("no loss seen")
    if (recorder.hello or {}).get("loopback"):
        out.append("The tap runs the LOOPBACK TEST build. Flash the capture build before wiring it to the panel.")
    out.append("next: python3 %s %s" % (os.path.join(os.path.dirname(os.path.abspath(__file__)), "decode.py"), recorder.path))
    return out


# ---------------------------------------------------------------------------------------
# Self-test (no device needed)
# ---------------------------------------------------------------------------------------

def selftest() -> bool:
    """Push a made-up stream through a pseudo-terminal and the whole recorder, and check the file."""
    import io
    import tempfile
    import threading

    import synth
    import vtap_analysis as va

    ok = True

    def check(passed, text):
        nonlocal ok
        print("%s  %s" % ("ok  " if passed else "FAIL", text))
        if not passed:
            ok = False

    stream, link, facts = synth.selftest_stream()
    out_dir = tempfile.mkdtemp(prefix="vtap-selftest-")
    allowed, reason = vtap_paths.check_output_dir(out_dir)
    check(allowed, "a folder outside any git work tree is accepted (%s)" % reason)
    here = os.path.dirname(os.path.abspath(__file__))
    allowed, reason = vtap_paths.check_output_dir(here)
    inside_repo = os.path.exists(os.path.join(os.path.dirname(here), ".git"))
    check((not allowed) or not inside_repo, "a tracked folder of the repo is refused (%s)" % reason)

    master, slave = os.openpty()
    marker_r, marker_w = os.pipe()
    path = os.path.join(out_dir, capture_name("selftest"))
    dev_fd = open_serial(os.ttyname(slave), DEFAULT_BAUD, strict=False, settle=0.0)
    recorder = Recorder(path, "selftest")
    console = Console(marker_r, io.StringIO())

    def feeder():
        # Odd-sized pieces, so records arrive split in every possible place.
        pos = 0
        sizes = (1, 7, 64, 3, 251, 1024, 5, 300)
        k = 0
        sent_markers = 0
        while pos < len(stream):
            n = sizes[k % len(sizes)]
            os.write(master, stream[pos : pos + n])
            pos += n
            k += 1
            if sent_markers < 2 and pos > (sent_markers + 1) * len(stream) // 3:
                os.write(marker_w, ("test marker %d\n" % sent_markers).encode())
                sent_markers += 1
            if k % 40 == 0:
                time.sleep(0.002)
        os.write(master, b"\xa5\x5a\x03\x40")   # the start of a record that never completes

    thread = threading.Thread(target=feeder)
    thread.start()
    run(dev_fd, recorder, console, duration=2.5, status_every=10.0)
    thread.join()
    status = recorder.status()
    recorder.close()
    os.close(dev_fd)
    for fd in (master, slave, marker_r, marker_w):
        os.close(fd)

    with open(path, "rb") as handle:
        data = handle.read()
    check(os.stat(path).st_mode & 0o777 == 0o600, "the capture file is readable by its owner only")
    parser = fmt.StreamParser()
    records = parser.feed(data) + parser.finish()
    # The recorder's own records. (The made-up stream holds marker records too: to the
    # recorder those are tap bytes like any other.)
    host = [r for r in records
            if (r.is_host and r.rtype != fmt.HOST_MARKER) or (r.rtype == fmt.HOST_MARKER and b"test marker" in r.payload)]
    # Take the recorder's own records back out: what is left must be the tap stream, byte for byte.
    stripped = bytearray(data)
    for rec in sorted(host, key=lambda r: -r.offset):
        del stripped[rec.offset : rec.offset + len(rec.payload) + fmt.OVERHEAD]
    check(bytes(stripped) == stream + b"\xa5\x5a\x03\x40", "the tap's bytes are in the file unchanged (%d bytes)" % len(stream))
    kinds = [r.rtype for r in host]
    check(kinds[:1] == [fmt.HOST_START] and fmt.HOST_END in kinds, "start and end records were written")
    check(kinds.count(fmt.HOST_MARKER) == 2, "two typed markers were stored as records")
    check(recorder.parser.crc_errors >= 2 and recorder.records_lost >= 2, "damaged and missing records were noticed while recording")
    check("LOSS:" in status and "A " in status and "B " in status, "the status line shows both wires and the losses: " + status)
    cap = va.load(data)
    d = va.decode(cap)
    good = all([f.raw for f in d.frames if f.wire == w and f.kind == "frame"] == link.expected[w] for w in (0, 1))
    check(good, "the recorded file decodes to the expected frames")
    check(len(cap.markers) == 2 + len(link.markers), "markers typed during the capture come out of the decoder")
    check(not os.path.exists(os.path.join(here, "vtap-probe.vtap")), "nothing was written into the repo")
    os.unlink(path)
    os.rmdir(out_dir)
    print("SELFTEST: %s" % ("PASS" if ok else "FAIL"))
    return ok


# ---------------------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------------------

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Record the vtap stream from the tap's USB serial port.")
    ap.add_argument("device", nargs="?", help="serial device of the tap, for example /dev/cu.usbserial-0001")
    ap.add_argument("--out", help="folder for the capture file (must be git-ignored or outside any repo)")
    ap.add_argument("--label", default="", help="short name for this session, used in the file name")
    ap.add_argument("--baud", type=int, default=DEFAULT_BAUD, help="serial speed of the tap's USB port (default %d)" % DEFAULT_BAUD)
    ap.add_argument("--duration", type=float, default=0.0, help="stop by itself after this many seconds")
    ap.add_argument("--loopback-check", action="store_true", help="record 20 s from the loopback test build and check it")
    ap.add_argument("--list", action="store_true", help="list serial devices that could be the tap and exit")
    ap.add_argument("--selftest", action="store_true", help="test this tool on made-up data, with no device, and exit")
    args = ap.parse_args(argv)

    if args.selftest:
        return 0 if selftest() else 1
    if args.list:
        devices = list_devices()
        print("\n".join(devices) if devices else "no USB serial device found")
        return 0
    if not args.device or not args.out:
        ap.error("give the serial device and --out FOLDER (or --list, or --selftest)")

    try:
        out_dir = vtap_paths.require_output_dir(args.out)
    except PermissionError as ex:
        print(str(ex), file=sys.stderr)
        return 2
    label = args.label or ("loopback" if args.loopback_check else "")
    path = os.path.join(out_dir, capture_name(label))
    duration = args.duration or (20.0 if args.loopback_check else 0.0)

    try:
        dev_fd = open_serial(args.device, args.baud)
    except OSError as ex:
        print("cannot open %s: %s" % (args.device, ex), file=sys.stderr)
        return 2
    info = "%s; python %s; baud %d; label %s" % (VERSION, sys.version.split()[0], args.baud, label or "-")
    recorder = Recorder(path, info)
    console = Console(sys.stdin.fileno(), sys.stderr)
    console.note("Recording to %s" % path)
    console.note("Type a marker and press Enter at any time. Ctrl-C stops the capture cleanly.")
    try:
        result = run(dev_fd, recorder, console, duration)
    finally:
        console.restore()
        recorder.close()
        os.close(dev_fd)
    for line in final_report(recorder):
        print(line, file=sys.stderr)
    if recorder.parser.records == 0:
        return 4
    if args.loopback_check:
        import decode
        import vtap_analysis as va
        ok, lines = decode.loopback_check(va.decode(va.load(path)))
        print("\n".join(lines))
        return 0 if ok else 1
    return result


if __name__ == "__main__":
    sys.exit(main())
