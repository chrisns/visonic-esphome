"""The camera of components/visonic_home: the stream a phone gets is the picture, to the bit.

  test_camera.py <fake_home binary>

The packets are checked and opened with another cipher (cryptography), and the H.264 is decoded
by FFmpeg, and on a Mac by Apple's own decoder as well: the one an iPhone uses.
"""

import asyncio
import base64
import os
import platform
import struct
import subprocess
import sys
import tempfile

from camera_client import Stream, untlv
from hap_client import controller, pair
from test_hap import CODE, Home

CAMERA = 106


def pattern(zone, drawing):
    return bytes(16 + (i * 7 + i // 320 * 13 + drawing * 31 + zone) % 220 for i in range(320 * 240 * 3 // 2))


# macOS prints this in a virtual machine, such as GitHub's: no picture scaler there. Decoding goes on.
NO_SCALER = "IOServiceMatchingfailed for: AppleM2ScalerParavirtDriver"


def complaints(stderr):
    return [line for line in stderr.decode(errors="replace").splitlines() if line.strip() and line.strip() != NO_SCALER]


def decode(h264, *how):
    r = subprocess.run(["ffmpeg", "-v", "error", *how, "-f", "h264", "-i", "-", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-fps_mode", "passthrough", "-"],
                       input=h264, capture_output=True, timeout=60, check=False)
    assert r.returncode == 0 and not complaints(r.stderr), (r.returncode, r.stderr.decode(errors="replace")[-1500:])
    size = 320 * 240 * 3 // 2
    assert len(r.stdout) % size == 0 and r.stdout
    return [r.stdout[i:i + size] for i in range(0, len(r.stdout), size)]


def off_by(frames, want):
    """The largest difference of any sample, and how many frames are the picture to the bit."""
    return max(max(abs(a - b) for a, b in zip(f, want)) for f in frames), sum(f == want for f in frames)


def virtual_mac():
    r = subprocess.run(["sysctl", "-n", "kern.hv_vmm_present"], capture_output=True, text=True, check=False)
    return r.stdout.strip() == "1"


def exact_here(how, want):
    """The control: the same picture from another encoder (x264, baseline). Decoding H.264 is exact by its
    standard, so a decoder that changes this stream too is not a judge of ours. Only a virtual Mac may be so."""
    r = subprocess.run(["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", "320x240", "-r", "4", "-i", "-",
                        "-c:v", "libx264", "-profile:v", "baseline", "-qp", "10", "-f", "h264", "-"],
                       input=want * 8, capture_output=True, timeout=60, check=True)
    plain, there = decode(r.stdout), decode(r.stdout, *how)
    same = plain == there
    worst = max(off_by([b], a)[0] for a, b in zip(plain, there))
    print(f"  the control through the same decoder: {len(there)} of {len(plain)} frames, off by at most {worst}")
    assert len(there) == len(plain) and (same or virtual_mac()), "a real Mac's decoder changed the control"
    return same


async def main(binary):
    home = await Home(binary, os.path.join(tempfile.mkdtemp(), "identity")).start()
    ctl = controller()
    p = await pair(ctl, home.id, home.port, CODE)
    listed = await p.list_accessories_and_characteristics()

    async def put(iid, value, response):
        body = {"aid": CAMERA, "iid": iid, "value": value, **({"r": True} if response else {})}
        got = await p.connection.put_json("/characteristics", {"characteristics": [body]})
        if not response:
            return None
        return got["characteristics"][0]["value"]

    async def status():
        got = await p.get_characteristics([(CAMERA, Stream.STATUS)])
        return untlv(base64.b64decode(got[(CAMERA, Stream.STATUS)]["value"]))[1][0]

    video = await p.get_characteristics([(CAMERA, 41), (CAMERA, 42), (CAMERA, 43)])
    config = untlv(base64.b64decode(video[(CAMERA, 41)]["value"]))[1]
    sizes = b"\0\0".join(b"\3\x0b" + struct.pack("<BBHBBHBBB", 1, 2, w, 2, 2, h, 3, 1, fps) for w, h, fps in (
        (1280, 720, 30), (640, 480, 30), (640, 360, 30), (320, 240, 30), (320, 240, 15), (320, 180, 30)))
    assert config.startswith(b"\1\1\0\2") and config.endswith(sizes), config.hex()
    assert base64.b64decode(video[(CAMERA, 43)]["value"]) == b"\2\1\0"

    # An iPhone takes the formats from the accessory list alone.
    camera = next(x for a in listed if a["aid"] == CAMERA for x in a["services"] if x["iid"] == 40)
    values = {c["iid"]: c.get("value") for c in camera["characteristics"]}
    for iid in (41, 42, 43):
        assert values[iid] and values[iid] == video[(CAMERA, iid)]["value"], (iid, values)
    assert untlv(base64.b64decode(values[Stream.STATUS]))[1] == b"\0"
    # And takes a camera only as Apple Home knows it: with a microphone, and an answer that is read.
    types = {x["type"][:8].lstrip("0") for a in listed if a["aid"] == CAMERA for x in a["services"]}
    assert "112" in types, types
    assert next(c for c in camera["characteristics"] if c["iid"] == Stream.SETUP)["perms"] == ["pr", "pw"]

    s = Stream(put)
    assert await s.setup() == 0 and await status() == 1
    await s.command(1)
    h264, wholes, frames, reports = await asyncio.to_thread(s.receive, 6)
    print(f"  {len(h264)} bytes, {wholes} whole pictures, {frames} frames, {reports} reports")
    assert wholes >= 2 and frames >= 20 and reports >= 8
    want = pattern(6, 1)
    decoders = [("FFmpeg", ())]
    if platform.system() == "Darwin":
        decoders.append(("Apple's", ("-hwaccel", "videotoolbox")))
    for name, how in decoders:
        got = decode(h264, *how)
        worst, exact = off_by(got, want)
        print(f"  {name} decoder: {len(got)} frames, {exact} of them the picture to the bit, off by at most {worst}", flush=True)
        assert len(got) >= frames - 1, f"{name}: {len(got)} of {frames} frames"
        if how and not exact_here(how, want):
            print(f"  {name} decoder: not judged, it changes the control too (a virtual Mac)")
            continue
        assert exact == len(got), f"{name}: {exact} of {len(got)} are the picture"

    # Home asks for a stream in one request and reads the answer in the next. The answer has the
    # phone's keys, so another phone's read gets nothing, and being told "in use" does not lose it.
    q = ctl.load_pairing("another", dict(p.pairing_data))
    await q.list_accessories_and_characteristics()

    async def answer(pairing):
        got = await pairing.get_characteristics([(CAMERA, Stream.SETUP)])
        return untlv(base64.b64decode(got[(CAMERA, Stream.SETUP)].get("value") or ""))

    async def put_q(iid, value, response):
        await q.connection.put_json("/characteristics", {"characteristics": [{"aid": CAMERA, "iid": iid, "value": value}]})
        return base64.b64encode(b"".join(bytes([t, len(v)]) + v for t, v in (await answer(q)).items())).decode()

    assert (await answer(p))[2] == b"\0" and (await answer(p))[1] == s.session
    assert await answer(q) == {}, "another phone read the keys"
    theirs = Stream(put_q)
    assert await theirs.setup() == 1
    assert (await answer(p))[1] == s.session and (await answer(q))[1] == theirs.session
    await q.close()

    # Somebody else asks meanwhile: in use. The first one ends it, and it can start again.
    other = Stream(put)
    assert await other.setup() == 1
    await s.command(0)
    assert await status() == 0
    assert await other.setup() == 0
    # An address that is not one, and one never used.
    bad = Stream(put)
    bad.address = "not.an.address"
    assert await bad.setup() == 2 and await status() == 0
    bad.address = "239.1.2.3"
    assert await bad.setup() == 2 and await status() == 0
    # The phone goes: so does its stream.
    last = Stream(put)
    assert await last.setup() == 0
    await last.command(1)
    await p.close()
    await asyncio.sleep(0.5)
    p = ctl.load_pairing("again", dict(p.pairing_data))
    await p.list_accessories_and_characteristics()
    assert await status() == 0
    await p.close()
    await home.stop()
    print("camera: ok")


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(main(sys.argv[1]), 60))
