#!/usr/bin/env python3
"""Zone sub-devices keep their identity when the component declares them itself.

Home Assistant knows a sub-device by the 32-bit FNV-1a hash of its ESPHome id, and an
entity on it by (MAC, that hash, domain, name). Before this component declared the
`visonic_zone_NN_device` devices, a YAML with `zones.sub_devices: true` had to list them
under `esphome: devices:`. This test generates the C++ of vcore-esp32-ha.yaml (36 slots,
plus per-device settings on zone 5) with `zones.sub_devices: true` in four shapes:

  seeded     the old way: every zone device listed under `esphome: devices:`
  unseeded   the new way: no list
  partial    a list that names three of the zone devices (a half-migrated YAML)
  unrelated  a list with one device of the user's own

and checks that every device id, device hash, device name, entity-to-device link and the
device count are the same in each, and the same as in subdevices.golden. The golden file
was written from the seeded shape by the code before the change (`--write-golden`), so it
is what existing installs run today. The hashes are also recomputed here, independently of
ESPHome. `esphome compile --only-generate` only writes source code: nothing is compiled.
"""

from __future__ import annotations

import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
GOLDEN = HERE / "subdevices.golden"
WORK = HERE / "build" / "subdevices"
# ESPHome 2026.12 requires it in a list written by hand. "via" is what every release before did.
RELATION = "      relation: via\n"
SLOTS = 36
NODE = "vcore-esp32-ha"


def fnv1a_32(text: str) -> int:
    value = 0x811C9DC5
    for byte in text.encode():
        value = ((value ^ byte) * 0x01000193) & 0xFFFFFFFF
    return value


def zone_seed(slots) -> str:
    return "".join(f"    - id: visonic_zone_{n:02d}_device\n      name: Zone {n:02d}\n{RELATION}" for n in slots)


def variant(seed: str) -> str:
    text = (HERE / "vcore-esp32-ha.yaml").read_text()
    text = text.replace("path: ../../components", "path: ../../../../components")
    text = text.replace("!include build/secrets/", "!include ../secrets/")
    text = text.replace("  zones:\n    slots: 36\n", "  zones:\n    slots: 36\n    sub_devices: true\n")
    text = text.replace("    allow_enrol: true\n", "    allow_enrol: true\n    zone_entities:\n      5: [reed_switch]\n")
    if seed:
        text = text.replace("  friendly_name: Vcore esp32 HA\n", "  friendly_name: Vcore esp32 HA\n  devices:\n" + seed)
    assert "sub_devices: true" in text and "zone_entities" in text and "../../../../components" in text
    return text


def generate(name: str, seed: str) -> list[str]:
    yaml = WORK / f"{name}.yaml"
    yaml.write_text(variant(seed))
    run = subprocess.run(
        [str(HERE / "esphome.sh"), "compile", "--only-generate", str(yaml.relative_to(HERE))],
        cwd=HERE,
        capture_output=True,
        text=True,
    )
    if run.returncode != 0:
        sys.stderr.write(run.stdout[-3000:] + run.stderr[-3000:])
        raise SystemExit(f"subdevices: generating the {name} shape failed")
    build = WORK / ".esphome" / "build" / NODE
    main = (build / "src" / "main.cpp").read_text()
    defines = (build / "src" / "esphome" / "core" / "defines.h").read_text()
    lines = [ln.strip() for ln in main.splitlines() if not ln.lstrip().startswith("//") and re.search(r"_device\b|register_device|set_device_id", ln)]
    lines += [ln.strip() for ln in defines.splitlines() if re.search(r"\b(USE_DEVICES|ESPHOME_DEVICE_COUNT)\b", ln)]
    return comparable(lines)


def comparable(lines: list[str]) -> list[str]:
    # ESPHome 2026.12 registers the devices in a generated table and no longer line by line.
    # ESPHOME_DEVICE_COUNT, compared below, still says how many there are. The restart button's
    # own call only looks like a device.
    return [ln for ln in lines if not ln.startswith(("App.register_device(", "restart::"))]


def check_hashes(lines: list[str]) -> None:
    ids = {}
    for ln in lines:
        m = re.match(r"(\w+)->set_device_id\((\d+)U?L?\);", ln)
        if m:
            ids[m.group(1)] = int(m.group(2))
    want = {f"visonic_zone_{n:02d}_device" for n in range(1, SLOTS + 1)}
    zone_ids = {k: v for k, v in ids.items() if k.startswith("visonic_zone_")}
    if set(zone_ids) != want:
        raise SystemExit(f"subdevices: the zone devices are {sorted(zone_ids)}, not visonic_zone_01_device to _{SLOTS:02d}_device")
    for key, value in ids.items():
        if fnv1a_32(key) != value:
            raise SystemExit(f"subdevices: {key} has device hash {value}, FNV-1a of its id is {fnv1a_32(key)}")
    linked = {m.group(1) for ln in lines for m in [re.search(r"set_device_\((\w+)\)", ln)] if m}
    if linked != want:
        raise SystemExit(f"subdevices: entities are linked to {sorted(linked)}, not to every zone device")


def main() -> int:
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    try:
        seeded = generate("seeded", zone_seed(range(1, SLOTS + 1)))
        check_hashes(seeded)
        if "--write-golden" in sys.argv:
            GOLDEN.write_text(
                "# Written by subdevices_proof.py --write-golden from the seeded shape, before the component\n"
                "# declared its zone devices. Device ids, hashes and links of existing installs.\n"
                + "\n".join(seeded)
                + "\n"
            )
            print(f"subdevices: wrote {GOLDEN.name} ({len(seeded)} lines)")
            return 0
        golden = comparable([ln for ln in GOLDEN.read_text().splitlines() if ln and not ln.startswith("# ")])
        fail = False

        def same(name: str, got: list[str], want: list[str]) -> None:
            nonlocal fail
            if sorted(got) != sorted(want):
                fail = True
                extra = sorted(set(got) - set(want))[:8]
                missing = sorted(set(want) - set(got))[:8]
                print(f"subdevices: the {name} shape differs from the golden file. Extra: {extra} Missing: {missing}", file=sys.stderr)

        same("seeded", seeded, golden)
        unseeded = generate("unseeded", "")
        check_hashes(unseeded)
        same("unseeded", unseeded, golden)
        partial = generate("partial", zone_seed(range(1, 4)))
        check_hashes(partial)
        same("partial", partial, golden)
        unrelated = generate("unrelated", "    - id: user_shed_device\n      name: Shed\n" + RELATION)
        check_hashes(unrelated)
        count = f"#define ESPHOME_DEVICE_COUNT {SLOTS + 1}"
        expect = [ln for ln in golden if "ESPHOME_DEVICE_COUNT" not in ln] + [count]
        same("unrelated", [ln for ln in unrelated if "user_shed_device" not in ln], expect)
        if not any("user_shed_device->set_device_id" in ln for ln in unrelated):
            fail = True
            print("subdevices: the user's own device is missing from the unrelated shape", file=sys.stderr)
        if fail:
            return 1
        print(
            f"subdevices: {SLOTS} zone devices with the same ids, hashes, names and entity links whether the "
            "YAML lists them, lists some, lists none or lists its own device, and as before the change"
        )
        return 0
    finally:
        shutil.rmtree(WORK, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
