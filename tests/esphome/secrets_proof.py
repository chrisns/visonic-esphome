#!/usr/bin/env python3
"""THE BUILD SECRETS DO NOT LEAK: an experiment on real ESPHome code generation.

The firmware is built with two alarm codes, a panel id, a key and a token (safety rule S6,
ruling R-03). They must reach C++ as data in one generated file, src/visonic_secrets.cpp,
and be nowhere else: not in the build output, not in main.cpp (ESPHome copies each
component's configuration into a comment there), not in a compiler flag, not in any other
file of the build directory.

For the host platform and for esp32dev this script generates the sources of one node
twice, with two different sets of made-up secrets (set A is the fixture set of
docs/design/INDEX.md section 12), and then requires:

  1. the two build directories differ in src/visonic_secrets.cpp and in no other file;
  2. the two build outputs are the same, line for line;
  3. no secret of either set, in any way of writing it (as text, as bytes, as a number),
     is in the build output or in any file other than src/visonic_secrets.cpp;
  4. inside src/visonic_secrets.cpp the values stand in initialisers only, never in a
     comment;
  5. THE CONTROL: the same checks on a copy with a code planted in a comment of main.cpp,
     and on a copy with a code planted in the build output, must each fail. If they do
     not, the checks above prove nothing.

Then set B is COMPILED, for host and for esp32dev, and everything the compile leaves is
searched (security review M7): every file of the build directory, objects, archives, the
host program, the ELF, the three .bin images and the map included, and the files ESPHome
keeps in .esphome/storage/. A binary file is searched for every secret of set B as bytes:
as ASCII and as UTF-16 text (upper and lower case hex for the codes, the id and the key),
the key also as its raw bytes and in base64. A text file gets the patterns of claim 3.

  6. a secret is found only in the generated source, its object, an archive that holds
     that object, and the linked images (the host program, firmware.elf and the .bin
     files). Anywhere else is a leak;
  7. where the linked image holds the secrets object, its symbols hold exactly the
     values of set B: a compiled-in code is recoverable by anyone who has the image.
     The script says so for each image, and says when the linker dropped the object
     (on esp32dev today nothing reads the codes yet);
  8. THE CONTROL: set B's token and key planted in a copy of another object, and its user
     code planted in a copy of the stored configuration, must each be reported.

A device build takes its secrets through `!secret` (rule R23). For esp32dev the values of
each set are written to a secrets file in build/secrets-proof/current/, beside one-line
fragments that the YAML includes. A host build takes literals (rule R18).

Only `esphome compile` runs, with esphome.sh: nothing is uploaded or contacted.
Usage: secrets_proof.py (from anywhere). Exit status 0 when every claim holds.
"""

from __future__ import annotations

import filecmp
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
WORK = HERE / "build" / "secrets-proof"
SECRETS_FILE = "src/visonic_secrets.cpp"

# Two sets of made-up values. Set A is the frozen fixture set. Set B is there to differ.
SETS = {
    "a": {
        "download_code": "5678", "user_code": "1234", "panel_id": "1A2B3C",
        "encryption_key": "000102030405060708090a0b0c0d0e0f", "token": "dummy-capture-token-0123456789",
    },
    "b": {
        "download_code": "9ACE", "user_code": "2468", "panel_id": "4D5E6F",
        "encryption_key": "f0e1d2c3b4a5968778695a4b3c2d1e0f", "token": "another-dummy-token-9876543210",
    },
}  # fmt: skip

VISONIC_BLOCK = """\
  panel:
{panel}
  cloud:
    enabled: true
    host: {cloud_host}
    port: 5001
    https_port: 8443
    tls_verify: none
{key}
    allow_arm: false
    allow_write: false
    allow_download: false
    allow_images: false
    allow_code_reads: false
    allow_mute: false
  captures:
    endpoint:
      enabled: {endpoint}
{token}
"""
# Where the device build finds the secrets of the set in use (rule R23: through !secret).
CURRENT = WORK / "current"
FRAGMENTS = {
    "panel": ("download_code", "user_code", "panel_id"),
    "key": ("encryption_key",),
    "token": ("token",),
}
INDENT = {"panel": "    ", "key": "    ", "token": "      "}


def visonic_block(platform: str, which: str) -> str:
    """The visonic block of one platform and set. Host: literals. esp32: !secret, from a
    secrets file written here for the set."""
    values = SETS[which]
    parts = {}
    if platform == "host":
        for part, names in FRAGMENTS.items():
            parts[part] = "\n".join(f'{INDENT[part]}{name}: "{values[name]}"' for name in names)
    else:
        CURRENT.mkdir(parents=True, exist_ok=True)
        tag = "!" + "secret"
        (CURRENT / "secrets.yaml").write_text(
            "# Written by secrets_proof.py for one run. Made-up values.\n"
            + "".join(f'proof_{name}: "{value}"\n' for name, value in values.items())
        )
        for part, names in FRAGMENTS.items():
            (CURRENT / f"{part}.yaml").write_text("".join(f"{name}: {tag} proof_{name}\n" for name in names))
            parts[part] = f"{INDENT[part]}<<: !include build/secrets-proof/current/{part}.yaml"
    return VISONIC_BLOCK.format(cloud_host=CLOUD_HOST[platform], endpoint=ENDPOINT[platform], **parts)


YAML = {
    "host": """\
# Written by secrets_proof.py for one run. Not committed. Dummy values only.
esphome:
  name: vcore-host-secrets
  friendly_name: Vcore host secrets

host:

external_components:
  - source:
      type: local
      path: ../../components

logger:
  level: DEBUG

time:
  - platform: host

visonic:
  host_serial:
    address: 127.0.0.1
    port: 6570
""",
    "esp32": """\
# Written by secrets_proof.py for one run. Not committed. Dummy values only.
packages:
  base: !include vcore-esp32.yaml

esphome:
  name: vcore-esp32-secrets

time:
  - platform: sntp
    servers: [192.0.2.123]

visonic:
  build_layout_probe: false
""",
}
# The endpoint needs `api:`, and a host build with `api:` is the contract test (it needs
# libraries this proof does not fetch). So the host keeps the token with the endpoint off,
# and the device build proves the endpoint that uses it.
ENDPOINT = {"host": "false", "esp32": "true"}
CLOUD_HOST = {"host": "127.0.0.1", "esp32": "cloud.invalid"}
# What a build directory holds besides sources: compiler output and downloaded parts.
SKIP_DIRS = {".pioenvs", ".piolibdeps", "build", "managed_components", ".pio", "__pycache__"}
# Files that carry the time of the build. They hold no option of the YAML.
SKIP_FILES = {"build_info_data.h", "build_info_data.cpp", "build_info.json"}


def ways_of_writing(name: str, value: str) -> list[str]:
    """Regular expressions for every form a leak of `value` could take."""
    edge_l, edge_r = r"(?<![0-9A-Za-z])", r"(?![0-9A-Za-z])"
    out = [edge_l + re.escape(value) + edge_r]
    if name in ("download_code", "user_code", "panel_id", "encryption_key"):
        pairs = [value[i : i + 2] for i in range(0, len(value), 2)]
        for sep in (r"\s", r"\s*[,:;-]\s*"):
            out.append(edge_l + sep.join(pairs) + edge_r)                                 # 56 78, 56:78, 56,78
        out.append(edge_l + r"0x" + value + edge_r)                                       # 0x5678
        out.append(r"\s*,\s*".join(r"0x" + pair for pair in pairs))                       # 0x56, 0x78
        out.append(r"\s*,\s*".join(str(int(pair, 16)) for pair in pairs) + edge_r if len(pairs) <= 3 else r"(?!x)x")
        if len(value) <= 6:
            out.append(edge_l + str(int(value, 16)) + edge_r)                             # the number, in decimal
            out.append(edge_l + str(int.from_bytes(bytes.fromhex(value), "little")) + edge_r)
    return out


def patterns(sets: list[str]) -> list[tuple[str, re.Pattern]]:
    found = []
    for which in sets:
        for name, value in SETS[which].items():
            for expr in ways_of_writing(name, value):
                found.append((f"{name} of set {which.upper()}", re.compile(expr, re.IGNORECASE)))
    return found


def text_files(root: Path):
    for path in sorted(root.rglob("*")):
        if path.is_file() and not (set(path.relative_to(root).parts[:-1]) & SKIP_DIRS) and path.name not in SKIP_FILES:
            yield path


def generate(platform: str, which: str, problems: list[str]) -> tuple[Path, Path]:
    """Generate the sources of one platform with one set. Returns (snapshot, build output)."""
    node = f"vcore-{platform}-secrets"
    yaml = HERE / f"{node}.yaml"
    yaml.write_text(YAML[platform] + visonic_block(platform, which))
    done = subprocess.run(
        [str(HERE / "esphome.sh"), "compile", "--only-generate", yaml.name], capture_output=True, text=True, check=False
    )
    out = WORK / platform / f"{which}.log"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(done.stdout + done.stderr)
    if done.returncode != 0:
        problems.append(f"{platform}, set {which.upper()}: code generation failed, see {out}")
    snapshot = WORK / platform / which
    shutil.rmtree(snapshot, ignore_errors=True)
    build_dir = HERE / ".esphome" / "build" / node
    for path in text_files(build_dir):
        target = snapshot / path.relative_to(build_dir)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    yaml.unlink()
    return snapshot, out


def without_clock(text: str) -> list[str]:
    """Build output with what changes from run to run taken out: colour codes and times."""
    text = re.sub(r"\x1b\[[0-9;]*m", "", text)
    text = re.sub(r"\b\d+(\.\d+)? ?(ms|s|seconds)\b", "<time>", text)
    text = re.sub(r"\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}( [+-]\d{4})?", "<when>", text)
    return text.splitlines()


def check(platform: str, dirs: dict[str, Path], logs: dict[str, Path]) -> list[str]:
    """Every way the claims can fail for one platform. Empty when they all hold."""
    problems = []
    a, b = dirs["a"], dirs["b"]
    files_a = {p.relative_to(a).as_posix() for p in text_files(a)}
    files_b = {p.relative_to(b).as_posix() for p in text_files(b)}
    if SECRETS_FILE not in files_a:
        return [f"{platform}: {SECRETS_FILE} was not generated"]
    for only in sorted(files_a ^ files_b):
        problems.append(f"{platform}: {only} is in one build and not in the other")
    # 1. Only the secrets file may differ.
    differing = [name for name in sorted(files_a & files_b) if not filecmp.cmp(a / name, b / name, shallow=False)]
    if SECRETS_FILE not in differing:
        problems.append(f"{platform}: {SECRETS_FILE} is the same for two sets of secrets, so it does not hold them")
    for name in differing:
        if name != SECRETS_FILE:
            problems.append(f"{platform}: {name} differs between the two builds. Something of a secret is in it")
    # 2. The build output must not depend on the secrets.
    if without_clock(logs["a"].read_text()) != without_clock(logs["b"].read_text()):
        problems.append(f"{platform}: the build output differs between the two builds")
    # 3. No secret, in any way of writing it, outside the secrets file.
    for which in ("a", "b"):
        wanted = patterns([which])
        places = [(logs[which], "the build output")]
        places += [(path, path.relative_to(dirs[which]).as_posix()) for path in text_files(dirs[which])]
        for path, shown in places:
            if shown == SECRETS_FILE:
                continue
            # The fixture codes are short, common numbers. ESPHome's own sources, copied
            # into every build, use 0x1234 as an example, and the settings table is
            # thousands of numbers. Both are the same in the two builds (claim 1), so they
            # cannot hold a secret, and the fixture set is not looked for there. The other
            # set, which is made to be unlike anything else, is looked for everywhere.
            if which == "a" and (shown.startswith("src/esphome/") or path.name.startswith("visonic_map_table.")):
                continue
            try:
                text = path.read_text(errors="replace")
            except OSError:
                continue
            for what, pattern in wanted:
                hit = pattern.search(text)
                if hit:
                    line = text.count("\n", 0, hit.start()) + 1
                    problems.append(f"{platform}: {what} is in {shown}, line {line}")
                    break
    # 4. Inside the secrets file: in initialisers only.
    for which in ("a", "b"):
        for number, line in enumerate((dirs[which] / SECRETS_FILE).read_text().splitlines(), 1):
            code = line.split("//", 1)
            comment = code[1] if len(code) > 1 else ""
            for what, pattern in patterns([which]):
                if comment and pattern.search(comment):
                    problems.append(f"{platform}: {what} is in a comment of {SECRETS_FILE}, line {number}")
                if not line.startswith("const ") and pattern.search(code[0]):
                    problems.append(f"{platform}: {what} is outside an initialiser in {SECRETS_FILE}, line {number}")
    return problems


def control(platform: str, dirs: dict[str, Path], logs: dict[str, Path]) -> list[str]:
    """Plant a leak of each kind in a copy. The checks must report each one."""
    problems = []
    planted = WORK / platform / "planted"
    shutil.rmtree(planted, ignore_errors=True)
    shutil.copytree(dirs["b"], planted)
    main = planted / "src" / "main.cpp"
    main.write_text(main.read_text() + "\n//     user_code: '2468'\n")
    found = check(platform, {"a": dirs["a"], "b": planted}, logs)
    if not any("src/main.cpp" in line and "user_code of set B" in line for line in found):
        problems.append(f"{platform}: CONTROL: a user code planted in a comment of main.cpp was not reported")
    if not any("src/main.cpp differs" in line for line in found):
        problems.append(f"{platform}: CONTROL: a main.cpp that depends on the secret was not reported")
    noisy = WORK / platform / "planted.log"
    noisy.write_text(logs["a"].read_text() + "INFO download code bytes 0x56, 0x78\n")
    found = check(platform, dirs, {"a": noisy, "b": logs["b"]})
    if not any("the build output" in line and "download_code of set A" in line for line in found):
        problems.append(f"{platform}: CONTROL: a download code planted in the build output was not reported")
    return problems


# ---------------------------------------------------------------- the compiled outputs

LLVM = Path(os.environ.get("LLVM") or os.path.dirname(shutil.which("clang++") or "/usr/bin/clang++"))
# The generated source and what is made from it. Each of these may hold the secrets.
SECRETS_OBJECT = re.compile(r"(^|/)visonic_secrets\.cpp(\.o|\.obj)?$")
LINKED = {"program", "firmware.elf", "firmware.bin", "firmware.factory.bin", "firmware.ota.bin"}
# The symbols of the generated source and the value of set B each must hold.
SYMBOLS = {"DOWNLOAD_CODE": "download_code", "USER_CODE": "user_code", "PANEL_ID": "panel_id"}


def byte_needles(which: str) -> list[tuple[str, bytes]]:
    """Every secret of a set as the bytes a binary file could hold it in.

    The codes and the panel id are two and three bytes. As raw bytes they are found by
    chance in any large file, so they are looked for here as text only, and as raw bytes
    through the symbols of the linked image (claim 7)."""
    import base64

    found = []
    for name, value in SETS[which].items():
        forms = {value, value.upper(), value.lower()}
        for form in forms:
            found.append((f"{name} of set {which.upper()} as text", form.encode()))
            found.append((f"{name} of set {which.upper()} as UTF-16 text", form.encode("utf-16-le")))
        if name == "encryption_key":
            raw = bytes.fromhex(value)
            found.append((f"{name} of set {which.upper()} as raw bytes", raw))
            found.append((f"{name} of set {which.upper()} in base64", base64.b64encode(raw).rstrip(b"=")))
    return found


def is_text(data: bytes) -> bool:
    if b"\0" in data[:65536]:
        return False
    try:
        data.decode("utf-8")
    except UnicodeDecodeError:
        return False
    return True


def holds_secrets_object(archive: Path) -> bool:
    done = subprocess.run([str(LLVM / "llvm-ar"), "t", str(archive)], capture_output=True, text=True, check=False)
    return done.returncode == 0 and any(SECRETS_OBJECT.search(line) for line in done.stdout.split())


def allowed(path: Path, shown: str) -> bool:
    """May this file hold a secret? The generated source, its object, an archive with that
    object in it, and the linked images."""
    if SECRETS_OBJECT.search(shown) or path.name in LINKED:
        return True
    # ESPHome also copies the image and the ELF to build/<node>.bin and build/<node>.elf.
    # They are the linked image under another name. Before the capture endpoint read the
    # token, the linker dropped the secrets object on esp32dev and no image held anything.
    if re.fullmatch(r"build/vcore-[a-z0-9-]+\.(bin|elf)", shown):
        return True
    return path.suffix == ".a" and holds_secrets_object(path)


def find_hits(places: list[tuple[Path, str]], which: str) -> dict[str, set[str]]:
    """Every secret of a set found in each file of `places`, by the name shown for it."""
    needles = byte_needles(which)
    text_patterns = patterns([which])
    found: dict[str, set[str]] = {}
    for path, shown in places:
        try:
            data = path.read_bytes()
        except OSError:
            continue
        hits = {what for what, needle in needles if needle in data}
        if is_text(data):
            text = data.decode("utf-8")
            hits |= {what for what, pattern in text_patterns if pattern.search(text)}
        if hits:
            found[shown] = hits
    return found


def scan_compiled(
    platform: str, places: list[tuple[Path, str]], which: str, baseline: dict[str, set[str]] | None = None
) -> tuple[list[str], dict[str, list[str]]]:
    """Search every file of `places` for every secret of a set. Returns the problems, and
    for each file that may hold secrets what it was found to hold.

    `baseline` is what the same search found in the build of the OTHER set, file by file.
    A short value (a code of four digits) is found by chance in a large map, archive or
    downloaded source. Found in the same file of a build that was not given it, it did
    not come from the secret, and it is not a problem."""
    problems: list[str] = []
    holders: dict[str, list[str]] = {}
    paths = dict((shown, path) for path, shown in places)
    for shown, hits in find_hits(places, which).items():
        left = sorted(hits - (baseline or {}).get(shown, set()))
        if not left:
            continue
        if allowed(paths[shown], shown):
            holders[shown] = left
        else:
            problems.append(f"{platform}: {shown} holds {', '.join(left)}")
    return problems, holders


def symbol_values(image: Path) -> dict[str, bytes] | None:
    """The bytes the linked image holds for the secrets symbols, or None when it has none.
    Sizes come from the generated declarations: Mach-O records none."""
    listed = subprocess.run([str(LLVM / "llvm-nm"), "--defined-only", str(image)], capture_output=True, text=True, check=False)
    where = {}
    for line in listed.stdout.splitlines():
        fields = line.split()
        for symbol in SYMBOLS:
            if len(fields) == 3 and fields[2].endswith(f"visonic_generated{len(symbol)}{symbol}E"):
                where[symbol] = int(fields[0], 16)
    if not where:
        return None
    sizes = {symbol: len(bytes.fromhex(SETS["a"][name])) for symbol, name in SYMBOLS.items()}
    wanted = {address + i for symbol, address in where.items() for i in range(sizes[symbol])}
    memory: dict[int, int] = {}
    dump = subprocess.run([str(LLVM / "llvm-objdump"), "-s", str(image)], capture_output=True, text=True, check=False)
    row = re.compile(r"^ ([0-9a-f]+) ((?:[0-9a-f]{2,8} ){0,3}[0-9a-f]{2,8})")
    for line in dump.stdout.splitlines():
        match = row.match(line)
        if match is None:
            continue
        address = int(match.group(1), 16)
        if address > max(wanted) or address + 16 <= min(wanted):
            continue
        for offset, byte in enumerate(bytes.fromhex(match.group(2).replace(" ", ""))):
            if address + offset in wanted:
                memory[address + offset] = byte
    values = {}
    for symbol, address in where.items():
        span = [address + i for i in range(sizes[symbol])]
        values[symbol] = bytes(memory[a] for a in span) if all(a in memory for a in span) else b""
    return values


def compile_set(platform: str, which: str) -> tuple[list[tuple[Path, str]], str]:
    """Compile one set for one platform. Returns every file the compile left (with the
    name to show), or an empty list and why."""
    node = f"vcore-{platform}-secrets"
    yaml = HERE / f"{node}.yaml"
    yaml.write_text(YAML[platform] + visonic_block(platform, which))
    done = subprocess.run([str(HERE / "esphome.sh"), "compile", yaml.name], capture_output=True, text=True, check=False)
    log = WORK / platform / f"compiled-{which}.log"
    log.write_text(done.stdout + done.stderr)
    yaml.unlink()
    if done.returncode != 0:
        return [], f"{platform}, set {which.upper()}: the compile failed, see {log}"
    build_dir = HERE / ".esphome" / "build" / node
    places = [(path, path.relative_to(build_dir).as_posix()) for path in sorted(build_dir.rglob("*")) if path.is_file()]
    storage = HERE / ".esphome" / "storage"
    places += [(path, f".esphome/storage/{path.name}") for path in sorted(storage.glob(f"{node}.yaml*"))]
    places.append((log, "the compile output"))
    return places, ""


def compile_and_scan(platform: str, which: str) -> tuple[list[str], list[str]]:
    """Compile the other set, then `which`, for one platform, and search what the second
    compile left for the secrets of `which`. Returns the problems and the lines to print."""
    other = "a" if which == "b" else "b"
    places, why = compile_set(platform, other)
    if why:
        return [why], []
    baseline = find_hits(places, which)
    places, why = compile_set(platform, which)
    if why:
        return [why], []
    problems, holders = scan_compiled(platform, places, which, baseline)
    lines = [f"  {platform:5} compiled: {len(places)} files searched (objects, archives, images, map, stored configuration)"]
    for shown, hits in sorted(holders.items()):
        lines.append(f"        {shown}: {', '.join(hits)}")
    images = [path for path, shown in places if path.name in ("program", "firmware.elf")]
    if not images:
        problems.append(f"{platform}: the compile left no linked image to look at")
    for image in images:
        values = symbol_values(image)
        if values is None:
            lines.append(f"        {image.name}: no secrets symbol. The linker dropped the object: nothing in this build reads the codes yet")
            continue
        for symbol, name in SYMBOLS.items():
            want = bytes.fromhex(SETS[which][name])
            if values.get(symbol) != want:
                problems.append(f"{platform}: {image.name} has the symbol {symbol}, and it does not read back as set {which.upper()}")
        if not problems:
            lines.append(f"        {image.name}: the symbols DOWNLOAD_CODE, USER_CODE and PANEL_ID read back as the values of the YAML. "
                         "Anyone with this image has the codes")  # fmt: skip
    # The control: a leak planted where none may be must be reported.
    planted = WORK / platform / "planted-compiled"
    shutil.rmtree(planted, ignore_errors=True)
    planted.mkdir(parents=True)
    other = next((path for path, shown in places if path.suffix in (".o", ".obj") and not SECRETS_OBJECT.search(shown)), None)
    stored = next((path for path, shown in places if shown.endswith(".validated.json")), None)
    if other is None or stored is None:
        problems.append(f"{platform}: CONTROL: no other object or no stored configuration to plant a leak in")
    else:
        fake_object = planted / other.name
        fake_object.write_bytes(other.read_bytes() + SETS[which]["token"].encode() + bytes.fromhex(SETS[which]["encryption_key"]))
        fake_store = planted / stored.name
        fake_store.write_text(stored.read_text() + f'\n"user_code": "{SETS[which]["user_code"]}"\n')
        found, _ = scan_compiled(platform, [(fake_object, f"planted/{other.name}"), (fake_store, f"planted/{stored.name}")], which)
        for what, where in (("token", other.name), ("encryption_key", other.name), ("user_code", stored.name)):
            if not any(what in line and where in line for line in found):
                problems.append(f"{platform}: CONTROL: the {what} planted in a copy of {where} was not reported")
    return problems, lines


def main() -> int:
    os.chdir(HERE)
    shutil.rmtree(WORK, ignore_errors=True)
    problems: list[str] = []
    for platform in ("host", "esp32"):
        dirs, logs = {}, {}
        # Once before the two that count: the first generation of a node prints a line
        # about a new build directory that the later ones do not.
        generate(platform, "b", problems)
        for which in ("a", "b"):
            dirs[which], logs[which] = generate(platform, which, problems)
        if problems:
            break
        found = check(platform, dirs, logs)
        problems += found
        files = sum(1 for _ in text_files(dirs["a"]))
        print(f"  {platform:5} {files} files compared: only {SECRETS_FILE} differs; build output identical; "
              f"{len(patterns(['a', 'b']))} ways of writing a secret looked for, none found" if not found else f"  {platform}: FAILED")
        problems += control(platform, dirs, logs)
    if not problems:
        for platform in ("host", "esp32"):
            found, lines = compile_and_scan(platform, "b")
            print("\n".join(lines))
            problems += found
    for line in problems:
        print(f"secrets-proof: FAIL: {line}", file=sys.stderr)
    if problems:
        return 1
    print("secrets-proof: the build secrets are in one generated file, its object and the linked images, and nowhere "
          "else code generation or the compiler writes. A planted leak is found at each stage")
    return 0


if __name__ == "__main__":
    sys.exit(main())
