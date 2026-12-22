# Building and testing

Everything goes through `make`. `make help` lists the everyday targets and the tool paths in
use. Nothing in the Makefile uploads, flashes or talks to a device: tests use mocks on
127.0.0.1, and the emulator runs under QEMU.

## What you need

| Tool | For | macOS | Debian or Ubuntu |
|---|---|---|---|
| ESPHome 2026.10.2 | every firmware build | `brew install esphome` or `pip install esphome==2026.10.2` | `pip install esphome==2026.10.2` |
| LLVM 22 (clang, clang-tidy, llvm-nm, sanitizer runtimes) | the native suites | `brew install llvm@22` | `sudo bash llvm.sh 22 all` from apt.llvm.org |
| riscv32-esp-elf GCC 14.2 | the bare-metal suite under QEMU | installed by ESPHome for riscv targets, or Espressif's crosstool-NG release | Espressif's crosstool-NG release |
| qemu-system-riscv32 | the bare-metal suite | `brew install qemu` | `apt install qemu-system-riscv` (`qemu-system-misc` on 24.04) |
| Espressif QEMU (qemu-system-xtensa) | `make emu`, `make emu-full` | Espressif's QEMU release | Espressif's QEMU release |
| Python 3.14 | the instruments and tools | `brew install python@3.14` | setup-python or deadsnakes |

Each path can be set on the command line or in the environment: `LLVM`, `HOST_CXX`,
`RISCV_BIN`, `XTENSA_BIN`, `ESPHOME`, `ESPHOME_ESP_IDF_PREFIX`, `VCORE_QEMU`, `ORACLE_PYTHON`,
`HA6_PY`, `VISONIC_ORACLE_TREE`, `VISONIC_ORACLE_PYTHON`. The defaults look in the usual Homebrew and apt places and in
ESPHome's own ESP-IDF cache.

## Everyday targets

| Target | What it does |
|---|---|
| `make test` | the native suites of the portable core in every configuration: AddressSanitizer and UBSan, the ESPHome host build's flags, observer mode, the lean settings table, riscv32 GCC under QEMU, the no-heap check, must-not-compile probes and clang-tidy |
| `make ci` | what CI's native job runs: `make test`, the Home Assistant surface (`ha6`), the 60-day soak, the instruments that need no reference tree, the leak guard's own tests, and a config check of every example |
| `make examples` | compiles every panel build in `examples/panels/` for esp32dev, then the size gate on each |
| `make examples-config` | validates every example YAML in a few seconds, without compiling |
| `make compile CONFIG=<yaml>` / `make size-gate CONFIG=<yaml>` | one YAML, and the size gate on its build |
| `make emu` | the esp32dev image under Espressif's QEMU against the mock panel: heap, stack and loop gates |
| `make emu-full` | the full emulated scenario: PowerLink, arm home, disarm, a capture and the cloud uplink |
| `make leak` | the leak guard's tests, the public leak scan, and the private denylist scan when one exists |
| `make check` | everything, including live host runs and planted mutants. It needs the reference tree |
| `make clean`, `make clean-esphome` | remove native build output, or ESPHome build output (hundreds of MB each) |

## Downloads

Builds through `tests/esphome/esphome.sh` and `tools/examples.sh` run with every download
route pointed at a dead local port, so a build cannot fetch anything behind your back. The
first build on a machine has to fetch ESP-IDF and its toolchains: run it once with
`VCORE_ALLOW_FETCH=1`, as CI does on a cold cache.

## The reference tree

A few checks compare this firmware with the reference Python code (the visonic integration
with my cloud uplink and panel config, chrisns/visonic) at a pinned commit (`third_party/visonic-maps/README.md` names it).
Without that checkout `make test` skips one check and says so, and `make check` refuses to run.
Point `VISONIC_ORACLE_TREE` at a checkout of that commit.

Or let `tools/with_oracle.sh make check` make the checkout and remove it afterwards. It needs a clone of that repo with the
`esphome-port-oracle-1` tag, beside this one or named in `VISONIC_ORACLE_REPO`.

## Continuous integration

`.github/workflows/ci.yml` runs five jobs, each a make target above:

* **hygiene**: `make leak-selftest`, `make leak-public`, the fixture format and the map checksums
* **native**: `make ci-native` on Ubuntu with LLVM 22 from apt.llvm.org and Espressif's riscv32 GCC
* **examples**: a matrix with one job per panel build, `make compile` then `make size-gate`
* **qemu**: `make emu` under Espressif's QEMU; `make emu-full` nightly and on request
* **host**: `make ci-host`, the live host runs against the mocks, on macOS (the socket fence
  that keeps those runs on loopback uses Mach-O interposing)
