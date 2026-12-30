# Build and test entry points for the portable core and its ESPHome adapter.
# Run `make help` for the everyday targets. The rest of this file and mk/*.mk hold the
# individual checks those targets are made of (tests/native/README.md, components/README.md).
#
# Nothing here uploads, flashes or talks to a device. Sockets are 127.0.0.1 only.
# Every tool path below can be overridden on the command line or from the environment;
# the defaults work on macOS (Homebrew) and on Debian or Ubuntu (apt.llvm.org).

.DEFAULT_GOAL := help

SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c
# The make that macOS ships (3.81) does not know .SHELLFLAGS, so the line above does
# nothing there and a pipeline would end with the status of its last command. Every recipe
# that pipes a suite through tee and grep therefore sets pipefail itself: a failed check
# must fail the target.
PIPEFAIL := set -o pipefail;

UNAME := $(shell uname -s)
# LLVM 22 (clang++, llvm-nm, clang-tidy, the sanitizer runtimes): Homebrew's llvm@22, then
# apt.llvm.org's /usr/lib/llvm-22, then whatever llvm-config-22 says.
LLVM ?= $(firstword $(wildcard /opt/homebrew/opt/llvm@22/bin /usr/local/opt/llvm@22/bin /usr/lib/llvm-22/bin) \
  $(shell llvm-config-22 --bindir 2>/dev/null))
# What ESPHome's host build calls g++: Apple clang on macOS, GCC on Linux.
ifeq ($(UNAME),Darwin)
HOST_CXX ?= /usr/bin/g++
else
HOST_CXX ?= g++
endif
# Where ESPHome keeps ESP-IDF and its toolchains (ESPHOME_ESP_IDF_PREFIX overrides it).
ESPHOME_IDF ?= $(shell tools/idf_dir.sh)
# The riscv32 GCC 14.2 of ESP-IDF (bare-metal suite) and the xtensa binutils (layout proofs).
# ESPHome installs riscv32 only for riscv targets: CI fetches Espressif's crosstool-NG release.
RISCV_BIN ?= $(lastword $(wildcard $(ESPHOME_IDF)/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin))
XTENSA_BIN ?= $(lastword $(wildcard $(ESPHOME_IDF)/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin))
export LLVM XTENSA_BIN
ESPHOME ?= esphome

CORE := components/visonic_core
NT := tests/native
ET := tests/esphome
B := $(NT)/build

# Python that imports the reference tree (tests only) must leave no bytecode in it.
PY ?= python3
PYRUN := PYTHONDONTWRITEBYTECODE=1 $(PY) -B

# The settings table of the native builds, made by the same generator that ESPHome codegen
# calls. Two maps: the PowerMaster-30 one, and one of the seven that do not list the
# download code, so that the gate's constant is tested where it is the only protection.
MAPGEN := tools/mapgen
NATIVE_MAPS := pmax_8_63 pmax_7_5
GEN := $(B)/gen
MAPGEN_DEP := $(wildcard $(MAPGEN)/*.py) third_party/visonic-maps/SHA256SUMS
GEN_FULL := $(GEN)/full/visonic_map_table.cpp
GEN_LEAN := $(GEN)/lean/visonic_map_table.cpp
# What the reference integration says about every row of those maps. Written at test
# time from the reference tree (tools/mapgen/reference.py says where that is).
MAP_EXPECT := $(GEN)/map_expect.jsonl
# The reference tree is not part of this repo. With it, `make test` checks every row of
# the settings table against the reference. Without it that one check is skipped, every
# other test still runs, and `make test` says so in one line. `make check` refuses to run
# without the tree: on a machine that has it, nothing is ever skipped.
# The default is a checkout named visonic-pr-uplink beside this repo; VISONIC_ORACLE_TREE overrides it.
ORACLE_TREE ?= $(if $(VISONIC_ORACLE_TREE),$(VISONIC_ORACLE_TREE),$(abspath $(CURDIR)/../visonic-pr-uplink))
export VISONIC_ORACLE_TREE := $(ORACLE_TREE)
HAVE_REFERENCE := $(shell test -e "$(ORACLE_TREE)/.git" && echo yes)
ifeq ($(HAVE_REFERENCE),yes)
REFERENCE := VT_REFERENCE=required
else
REFERENCE := VT_REFERENCE=absent
endif
SKIP_LINE := make test: SKIPPED one check: every row of the settings table against the reference integration (the_reference_agrees_on_every_row_of_the_baked_maps). There is no reference tree at $(ORACLE_TREE). Every other test ran. Set VISONIC_ORACLE_TREE to the tree to run it.
# What a suite prints for each test that passed, or that was skipped for the reason above.
QUIET := grep -v -E '^(ok|skip)  '

CORE_SRC := $(sort $(wildcard $(CORE)/*.cpp))
CORE_HDR := $(wildcard $(CORE)/*.h)
TEST_SRC := $(sort $(wildcard $(NT)/*.cpp))
TEST_HDR := $(wildcard $(NT)/*.h)
ALL_SRC := $(CORE_SRC) $(TEST_SRC)
ALL_DEP := $(ALL_SRC) $(CORE_HDR) $(TEST_HDR) Makefile

INC := -I$(CORE) -I$(NT) -I$(GEN)/full
INC_LEAN := -I$(CORE) -I$(NT) -I$(GEN)/lean
# The firmware's language flags, and the warnings every core file must pass.
STD := -std=gnu++20 -fno-exceptions -fno-rtti
WARN := -Wall -Wextra -Wconversion -Wswitch-enum -Werror
# What the ESPHome host build passes (2026.10.2, build.ninja of a host build): no -O, RTTI on.
HOSTLIKE := -std=gnu++20 -DUSE_HOST -Wno-sign-compare -Wno-unused-but-set-variable -Wno-unused-function \
  -Wno-unused-variable -fno-exceptions
RISCV_ARCH := -march=rv32imac_zicsr_zifencei -mabi=ilp32 -mcmodel=medany

.PHONY: test test-san test-hostlike test-riscv test-observer test-lean noheap map-rodata negcompile tidy mutants \
  observer-builds host host-build stall-host validate layout-proof esp32 size check clean mapgen-test tsan \
  maps-proof panel-link map-expect require-reference tcp-link secrets-proof e2e e2e-tests stall-gate make-selftest \
  must-fail unguarded-pipeline instruments instrument-inventory inst-mock-panel inst-oracle inst-mock-cloud inst-exporter \
  inst-bench inst-leak inst-fixtures inst-planted

test: test-san test-hostlike test-observer test-lean test-riscv noheap map-rodata negcompile tidy
ifneq ($(HAVE_REFERENCE),yes)
	@echo "$(SKIP_LINE)"
endif
	@echo "make test: all native configurations passed"

# ---------------------------------------------------------------------------- generated inputs

# The generator writes a file only when its content changed, so an unchanged table does
# not rebuild the suites.
$(GEN)/%/visonic_map_table.cpp: $(MAPGEN_DEP)
	@mkdir -p $(@D)
	$(PY) -B $(MAPGEN)/mapgen.py $(NATIVE_MAPS) --variant $* --out-dir $(GEN)/$*

$(MAP_EXPECT): $(MAPGEN_DEP)
	@mkdir -p $(@D)
	$(PYRUN) $(MAPGEN)/expect.py $(NATIVE_MAPS) --out $@

# What the suites depend on: the expectations when the reference tree is here to write
# them, and nothing when it is not. A file left over from another day is removed then, so
# that a skipped check cannot pass as a run one.
ifeq ($(HAVE_REFERENCE),yes)
map-expect: $(MAP_EXPECT)
else
map-expect:
	@rm -f $(MAP_EXPECT)
endif

require-reference:
ifneq ($(HAVE_REFERENCE),yes)
	@echo "make check: there is no reference tree at $(ORACLE_TREE). make check skips nothing, so it needs it (set VISONIC_ORACLE_TREE). make test runs without it." >&2; exit 1
endif

# ---------------------------------------------------------------------------- native suites

# 1. LLVM 22 with AddressSanitizer, UBSan and LeakSanitizer.
# nonnull-attribute is off: glibc marks memcpy's pointers never-null even for a length of
# zero, and the code copies empty views whose pointer is null. That copy does nothing, C2y
# defines it, and macOS's headers never flagged it.
$(B)/san/suite: $(ALL_DEP) $(GEN_FULL)
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize=nonnull-attribute -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer $(INC) $(ALL_SRC) $(GEN_FULL) -o $@

test-san: $(B)/san/suite map-expect
	$(PIPEFAIL) $(REFERENCE) ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 $< | tee $(B)/san/out.txt | $(QUIET)

# 2. The flags of the ESPHome host build, with the machine's g++. Coroutine frames are
#    largest here, which is what sets the 64-bit block size.
$(B)/hostlike/suite: $(ALL_DEP) $(GEN_FULL)
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOSTLIKE) $(INC) $(ALL_SRC) $(GEN_FULL) -o $@

test-hostlike: $(B)/hostlike/suite map-expect
	$(PIPEFAIL) $(REFERENCE) $< | tee $(B)/hostlike/out.txt | $(QUIET)

# 3. Observer mode: the transmit function does not exist. Built -Os, so this is also the
#    run that shows frame sizes as an optimising compiler lays them out.
$(B)/observer/suite: $(ALL_DEP) $(GEN_FULL)
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -Os -DVCORE_OBSERVER=1 $(INC) $(ALL_SRC) $(GEN_FULL) -o $@

test-observer: $(B)/observer/suite map-expect
	$(PIPEFAIL) $(REFERENCE) $< | tee $(B)/observer/out.txt | $(QUIET)
	@# The symbol table goes to a file first: `nm | grep -q` under pipefail reads a present symbol
	@# as absent when grep leaves at the first match and nm dies of SIGPIPE.
	@$(LLVM)/llvm-nm -C $< > $(B)/observer/symbols.txt
	@[ -s $(B)/observer/symbols.txt ] || { echo "observer: llvm-nm printed nothing" >&2; exit 1; }
	@if grep -q 'transmit' $(B)/observer/symbols.txt; then echo "observer build contains a transmit symbol" >&2; exit 1; fi
	@# The positive control: the build that does transmit has the symbol, so the search can find it.
	@$(LLVM)/llvm-nm -C $(B)/san/suite 2>/dev/null > $(B)/observer/symbols-san.txt || true
	@if [ -s $(B)/observer/symbols-san.txt ] && ! grep -q 'transmit' $(B)/observer/symbols-san.txt; then \
	  echo "observer: the search finds no transmit symbol in the build that has one" >&2; exit 1; fi
	@echo "observer: no transmit symbol in the binary"

# 3b. The lean variant of the table (no display text): the same suite, the same
#     expectations from the reference, under the sanitizers.
$(B)/lean/suite: $(ALL_DEP) $(GEN_LEAN)
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize=nonnull-attribute -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer $(INC_LEAN) $(ALL_SRC) $(GEN_LEAN) -o $@

test-lean: $(B)/lean/suite map-expect
	$(PIPEFAIL) $(REFERENCE) ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 $< | tee $(B)/lean/out.txt | $(QUIET)

# 4. The embedded GCC 14.2 (riscv32, same release and C++ front end as the firmware's
#    xtensa compiler), bare-metal under QEMU. The only run-time check of GCC's coroutine
#    code before hardware.
RISCV_OBJ := $(patsubst %.cpp,$(B)/riscv/%.o,$(notdir $(ALL_SRC) $(GEN_FULL)))
vpath %.cpp $(CORE) $(NT) $(GEN)/full

define riscv-compile
	@mkdir -p $(@D)
	$(RISCV_BIN)/riscv32-esp-elf-g++ $(RISCV_ARCH) $(STD) $(WARN) -Os -ffunction-sections -fdata-sections \
	  -DVT_BAREMETAL=1 $(INC) -c $< -o $@
endef
$(B)/riscv/%.o: %.cpp $(CORE_HDR) $(TEST_HDR) $(GEN_FULL) Makefile
	$(riscv-compile)
# The generated table by its own path: vpath cannot find it on a clean tree, where its
# directory does not exist until its rule has run (tools/checkperf/test_fresh_tree.py).
$(B)/riscv/%.o: $(GEN)/full/%.cpp $(CORE_HDR) $(TEST_HDR) Makefile
	$(riscv-compile)

$(B)/riscv/suite.elf: $(RISCV_OBJ) $(NT)/riscv/start.S $(NT)/riscv/board.c $(NT)/riscv/link.ld
	$(RISCV_BIN)/riscv32-esp-elf-gcc $(RISCV_ARCH) -Os -c $(NT)/riscv/start.S -o $(B)/riscv/start.o
	$(RISCV_BIN)/riscv32-esp-elf-gcc $(RISCV_ARCH) -Os -Wall -c $(NT)/riscv/board.c -o $(B)/riscv/board.o
	$(RISCV_BIN)/riscv32-esp-elf-g++ $(RISCV_ARCH) -nostartfiles -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
	  -T $(NT)/riscv/link.ld $(RISCV_OBJ) $(B)/riscv/start.o $(B)/riscv/board.o -o $@

test-riscv: $(B)/riscv/suite.elf
	QEMU=$(QEMU_RISCV) $(NT)/riscv/run_qemu.sh $< $(B)/riscv/out.txt

# ---------------------------------------------------------------------------- mechanical guards

# The core may not allocate, throw or use RTTI. Look at what its objects ask the linker for.
define noheap-compile
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -Os -I$(CORE) -I$(GEN)/full -c $< -o $@
endef
$(B)/noheap/%.o: %.cpp $(CORE_HDR) $(GEN_FULL) Makefile
	$(noheap-compile)
$(B)/noheap/%.o: $(GEN)/full/%.cpp $(CORE_HDR) Makefile
	$(noheap-compile)

NOHEAP_RE := _Zn[wa]|_Zd[la]|malloc|calloc|realloc|free$$|__cxa_(throw|allocate|begin_catch)|_ZTI|_ZTS|__dynamic_cast

noheap: $(patsubst %.cpp,$(B)/noheap/%.o,$(notdir $(CORE_SRC) $(GEN_FULL)))
	@# nm writes to a file and must succeed: a dead nm is not "no allocator symbol".
	@$(LLVM)/llvm-nm -u $^ > $(B)/noheap/undefined.txt
	@bad=$$(grep -E '$(NOHEAP_RE)' $(B)/noheap/undefined.txt || true); \
	if [ -n "$$bad" ]; then echo "the core refers to heap, exception or RTTI symbols:" >&2; echo "$$bad" >&2; exit 1; fi
	@# The positive control: an object that allocates is found by the same search.
	@printf '#include <cstdlib>\nvoid *vt_planted(unsigned long n) { return std::malloc(n); }\n' > $(B)/noheap/planted.cpp
	@$(LLVM)/clang++ $(STD) -c $(B)/noheap/planted.cpp -o $(B)/noheap/planted.obj
	@$(LLVM)/llvm-nm -u $(B)/noheap/planted.obj > $(B)/noheap/planted.txt
	@grep -q -E '$(NOHEAP_RE)' $(B)/noheap/planted.txt || { echo "noheap: the search misses malloc in an object that calls it" >&2; exit 1; }
	@echo "noheap: $(words $^) core objects ask for no allocator, exception or RTTI symbol"

# The settings table is read-only data and the lookup keeps no state: as the embedded
# compiler builds them, neither object has a byte of .data or .bss, nor code that runs
# before main, and the table object has no code at all.
map-rodata: $(B)/riscv/visonic_map_table.o $(B)/riscv/vc_map.o
	@$(RISCV_BIN)/riscv32-esp-elf-size -A $^ > $(B)/riscv/map-sections.txt
	@bad=$$(awk '$$1 ~ /^\.(s?data|s?bss|init_array|ctors|tdata|tbss)/ && $$2 > 0 {print}' $(B)/riscv/map-sections.txt); \
	if [ -n "$$bad" ]; then echo "the settings table or its lookup has writable data or start-up code:" >&2; echo "$$bad" >&2; exit 1; fi
	@code=$$($(RISCV_BIN)/riscv32-esp-elf-size -A $(B)/riscv/visonic_map_table.o | awk '$$1 ~ /^\.text/ {n += $$2} END {print n + 0}'); \
	if [ "$$code" != "0" ]; then echo "the settings table object holds $$code bytes of code" >&2; exit 1; fi
	@ro=$$($(RISCV_BIN)/riscv32-esp-elf-size -A $(B)/riscv/visonic_map_table.o | awk '$$1 ~ /^\.s?rodata/ {n += $$2} END {print n + 0}'); \
	want=$$(sed -n 's/.*"rodata_bytes": \([0-9]*\).*/\1/p' $(GEN)/full/visonic_map_table.size.json); \
	echo "map-rodata: table object: $$ro bytes of read-only data (the generator counted $$want), no code, no .data, no .bss; lookup: no .data, no .bss"; \
	[ "$$ro" -ge "$$want" ] && [ "$$ro" -le $$((want + 64)) ] || { echo "the table object's read-only data is not what the generator reported" >&2; exit 1; }

# Things that must NOT compile, each with the reason the compiler has to give.
negcompile: $(GEN_FULL)
	CXX="$(LLVM)/clang++" GXX="$(RISCV_BIN)/riscv32-esp-elf-g++ $(RISCV_ARCH)" FLAGS="$(STD) $(INC)" \
	  $(NT)/negcompile/run.sh

# clang-tidy's two coroutine checks, on everything, plus proof that the checks still bite.
tidy: $(GEN_FULL)
	LLVM="$(LLVM)" FLAGS="$(STD) $(INC)" $(NT)/tidy/run.sh $(ALL_SRC)

# ---------------------------------------------------------------------------- ESPHome builds

host-build:
	$(ET)/esphome.sh compile vcore-host.yaml
	$(ET)/esphome.sh compile vcore-host-guard.yaml

stall-host: host-build
	$(ET)/run_host.sh

host: stall-host

validate:
	$(PYRUN) $(ET)/zone_aliases_match.py
	$(ET)/validate.sh
	$(PYRUN) $(ET)/subdevices_proof.py

layout-proof:
	$(ET)/layout_proof.sh

esp32:
	$(ET)/esphome.sh compile vcore-esp32.yaml

size: esp32
	python3 tools/size_gate.py $(ET)/.esphome/build/vcore-esp32
	@# The gate must be able to fail: the same build against limits it cannot meet, and a directory that is no build.
	@rc=0; python3 tools/size_gate.py $(ET)/.esphome/build/vcore-esp32 --max-static 1000 > /dev/null 2>&1 || rc=$$?; \
	  [ $$rc -eq 1 ] || { echo "size gate did not exit 1 on a static RAM breach" >&2; exit 1; }
	@rc=0; python3 tools/size_gate.py $(ET)/.esphome/build/vcore-esp32 --max-slot-percent 10 > /dev/null 2>&1 || rc=$$?; \
	  [ $$rc -eq 1 ] || { echo "size gate did not exit 1 on an image breach" >&2; exit 1; }
	@rc=0; python3 tools/size_gate.py $(ET)/validate > /dev/null 2>&1 || rc=$$?; \
	  [ $$rc -eq 2 ] || { echo "size gate did not exit 2 on a directory that is not a build" >&2; exit 1; }
	@echo "size gate: exits 1 on each breach and 2 on an unreadable build, as it must"

# `mode: observer` through the real builds: no transmit function may be left in them.
observer-builds: host-build esp32
	$(ET)/observer_builds.sh

# The generator's own tests. test_generator needs nothing outside this repo. test_reference
# compares the pinned maps, the resolver and the pinned facts with the reference
# integration, over all 286 maps, and fails when that tree is not on this machine.
mapgen-test:
	$(PYRUN) $(MAPGEN)/tests/test_generator.py
	$(PYRUN) $(MAPGEN)/tests/test_reference.py

# The HTTPS worker hand-off (worker thread, its queue of one, delivery on the loop thread)
# under ThreadSanitizer, built from the adapter's own source, and a control with a lock
# taken out that ThreadSanitizer must report.
tsan: $(GEN_FULL)
	LLVM="$(LLVM)" $(NT)/tsan/run.sh

# The settings table follows the YAML: other map lists on host (built, run, self-tested)
# and on esp32dev (compile only, sizes through the size gate, static RAM must not move).
maps-proof: host-build
	$(ET)/maps_proof.sh

# The host program's serial adapter against the mock panel's TCP server on 127.0.0.1:
# baud changes both ways, a frame exchanged at each rate, the mock's state read in between.
panel-link: host-build
	$(ET)/panel_link.sh

# One planted mistake at a time in a copy of the core: the suite must notice every one.
mutants: $(GEN_FULL) $(MAP_EXPECT)
	LLVM="$(LLVM)" python3 $(NT)/mutants.py

# The TCP client adapter (components/visonic/va_tcp.cpp) against tests/native/tcp/echo_server.py
# on 127.0.0.1, and a control without its connect timeout that must fail.
tcp-link: $(GEN_FULL)
	LLVM="$(LLVM)" $(NT)/tcp/run.sh

# The build secrets (the two alarm codes, the panel id, the key, the token) are in one
# generated file and in nothing else that code generation writes or prints. Host and esp32dev.
secrets-proof:
	$(PYRUN) $(ET)/secrets_proof.py

# ---------------------------------------------------------------------------- end to end

E2E := tests/e2e
# THE STALL GATE against the real mocks (docs/design/INDEX.md section 14, item 13): the mock
# cloud starts its TLS handshake late, or holds its reply back, for 5 s and for 15 s, while
# the mock panel streams a capture at 38400 baud. Then the whole-job limit against the same
# stall, and the negative control with the job on the loop thread, which must fail.
GATE_SCENARIOS := gate_tls_slow_5 gate_https_stall_5 gate_tls_slow_15 gate_https_stall_15 gate_job_limit gate_inline_control

stall-gate: host-build
	@for scenario in $(GATE_SCENARIOS); do \
	  $(PYRUN) $(E2E)/runner.py $(E2E)/scenarios/$$scenario.json --out $(E2E)/build/$$scenario || exit 1; \
	done
	@# What the runs that count showed, and how many attempts were set aside on the way (tests/e2e/README.md says when).
	@$(PYRUN) $(E2E)/runner.py --summary $(addprefix $(E2E)/build/,$(GATE_SCENARIOS))

# The runner's own tests: nothing is left behind when it is killed, a failing scenario
# fails, an address that is not loopback is refused.
e2e-tests: host-build
	$(PYRUN) $(E2E)/test_runner.py

e2e: e2e-tests stall-gate

# ---------------------------------------------------------------------------- the instruments' own tests

# The mocks, the oracle, the exporter, the bench kit and the leak guard judge the firmware.
# Their own tests run here, so that an instrument that has lost a rule fails `make check`.
# No bytecode is written anywhere.
INST := $(B)/instruments
# One unittest suite: the directory of its tests and the top directory it imports from. Its
# exit status is the recipe's, and `inst-planted` proves that a failing test fails the target.
run-unittest = cd $(2) && PYTHONDONTWRITEBYTECODE=1 $(PY) -B -m unittest discover -s $(1) -t . > $(abspath $(INST))/$(3).txt 2>&1 \
  || { grep -E '^(ERROR|FAIL):' $(abspath $(INST))/$(3).txt >&2; tail -60 $(abspath $(INST))/$(3).txt >&2; exit 1; }; tail -1 $(abspath $(INST))/$(3).txt
# The same for a directory of tests that is not a package (run as its own documentation says).
run-unittest-dir = PYTHONDONTWRITEBYTECODE=1 $(PY) -B -m unittest discover -s $(1) > $(abspath $(INST))/$(2).txt 2>&1 \
  || { grep -E '^(ERROR|FAIL):' $(abspath $(INST))/$(2).txt >&2; tail -60 $(abspath $(INST))/$(2).txt >&2; exit 1; }; tail -1 $(abspath $(INST))/$(2).txt

$(INST):
	@mkdir -p $@

inst-mock-panel: | $(INST)
	@echo "instruments: mock panel self-tests"
	@$(call run-unittest,mock_panel/tests,tools,mock-panel)

# The oracle: its trace checks, its self-test (determinism, hash seeds, a second Python, a
# negative control), the pyvisonic it imports is the pinned wheel, and every committed trace
# and the table of what is not copied regenerate byte for byte from today's mock and scenarios.
inst-oracle: | $(INST)
	@echo "instruments: oracle trace checks, self-test, pinned source, regeneration"
	@$(call run-unittest,tests,tools/oracle,oracle-traces)
	@mkdir -p $(INST)/oracle
	@ORACLE_TMP=$(abspath $(INST)/oracle) tools/oracle/run.sh pinned
	@ORACLE_TMP=$(abspath $(INST)/oracle) tools/oracle/run.sh selftest > $(INST)/oracle-selftest.txt 2>&1 \
	  || { cat $(INST)/oracle-selftest.txt >&2; exit 1; }
	@! grep -q '^FAIL' $(INST)/oracle-selftest.txt || { grep '^FAIL' $(INST)/oracle-selftest.txt >&2; exit 1; }
	@echo "oracle selftest: $$(grep -c '^ok' $(INST)/oracle-selftest.txt) claims held"
	@ORACLE_TMP=$(abspath $(INST)/oracle) tools/oracle/run.sh verify > $(INST)/oracle-verify.txt 2>&1 \
	  || { grep -E '^FAIL|oracle verify' $(INST)/oracle-verify.txt >&2; exit 1; }
	@grep 'oracle verify' $(INST)/oracle-verify.txt

inst-mock-cloud: | $(INST)
	@echo "instruments: mock cloud self-tests"
	@$(call run-unittest,mock_cloud/tests,tools,mock-cloud)

# check.py rebuilds the vectors from the tagged reference tree and compares them with the
# committed ones, checks the two generated documents, and runs the scrubber's and the
# exporter's own tests with the reference interpreter.
# The reference tests need pytest, pytest-asyncio and cryptography: the HA6 venv has them.
VISONIC_ORACLE_PYTHON ?= $(HA6_PY)
inst-exporter: | $(INST)
	@echo "instruments: exporter (vectors from the tagged tree, scrubber, generated documents)"
	@PYTHONDONTWRITEBYTECODE=1 VISONIC_ORACLE_PYTHON=$(VISONIC_ORACLE_PYTHON) $(PY) -B tools/exporter/check.py > $(INST)/exporter.txt 2>&1 || { tail -60 $(INST)/exporter.txt >&2; exit 1; }
	@tail -1 $(INST)/exporter.txt

# The bench kit: its Python, and a host build of the tap firmware's packing helpers.
inst-bench: | $(INST)
	@echo "instruments: bench kit"
	@$(call run-unittest-dir,bench/tests,bench)

inst-leak: | $(INST)
	@echo "instruments: leak check over the whole tree, and the leak guard's own tests"
	@tools/leak_check.sh --all
	@$(call run-unittest-dir,tools/tests_leak,leak-guard)

inst-fixtures: | $(INST)
	@echo "instruments: every fixture file against the fixture format"
	@PYTHONDONTWRITEBYTECODE=1 $(PY) -B tools/fixture_check.py

# Every test file of the repo, and the target that runs it. A test file that no target runs
# fails here, so a new suite cannot be forgotten. tests/native/test_*.cpp are the native
# suite, which globs its own directory.
INVENTORY := tools/mock_panel/tests:inst-mock-panel tools/oracle/tests:inst-oracle tools/mock_cloud/tests:inst-mock-cloud \
  tools/exporter:inst-exporter bench/tests:inst-bench bench/firmware/host_test:inst-bench tools/tests_leak:inst-leak \
  tools/mapgen/tests:mapgen-test tests/e2e:e2e-tests
# fixt (test review F9): every code file under tests/ counts too, not only test_*.py, so that
# kill_master.py, the cloud rig, the emulator runner, the soak, the Phase 5 and 6 suites are
# known. An entry names a directory or one file; the file wins. INVENTORY_MIN is the count
# today, so that a glob that quietly finds less fails; inventory-planted proves a file that no
# target runs fails it (mk/fixt.mk).
INVENTORY_ROOTS ?= tools bench tests
INVENTORY_MIN ?= 161
INVENTORY_SKIP ?= /(build[^/]*|\.esphome|__pycache__)/
# Targets that run test files by hand only, not in `make check`, each for a stated reason.
# ha6-tools: it reads private registry snapshots (fixh), which `make check` must not need.
INVENTORY_MANUAL := ha6-tools
instrument-inventory:
	@missing=0; count=0; manual=0; \
	for file in $$( { find $(INVENTORY_ROOTS) -type f \( -name 'test_*.py' -o -name '*_test.cpp' -o -name '*_test.py' \) ; \
	    find $(filter tests %/tests,$(INVENTORY_ROOTS)) -type f \( -name '*.py' -o -name '*.cpp' -o -name '*.c' -o -name '*.sh' \) ; } \
	    | grep -v -E '$(INVENTORY_SKIP)' | sort -u); do \
	  count=$$((count + 1)); dir=$$(dirname $$file); target=""; \
	  for entry in $(INVENTORY); do [ "$${entry%%:*}" = "$$dir" ] && target=$${entry##*:}; done; \
	  for entry in $(INVENTORY); do [ "$${entry%%:*}" = "$$file" ] && target=$${entry##*:}; done; \
	  if [ -z "$$target" ]; then echo "instrument-inventory: no target runs $$file" >&2; missing=1; \
	  elif echo " $(INVENTORY_MANUAL) " | grep -q " $$target "; then manual=$$((manual + 1)); echo "  $$file -> make $$target (by hand only, not in make check)"; \
	  else echo "  $$file -> make $$target"; fi; \
	done; \
	[ $$missing = 0 ] && [ $$count -ge $(INVENTORY_MIN) ] || { echo "instrument-inventory: $$count test files, not all run" >&2; exit 1; }; \
	echo "instrument-inventory: $$count test files, each run by a target of make check, but $$manual run by hand only ($(INVENTORY_MANUAL))"

instruments: instrument-inventory inst-mock-panel inst-oracle inst-mock-cloud inst-exporter inst-bench inst-leak inst-fixtures
	@echo "instruments: every instrument's own tests passed"

# A suite with one failing test, run through the same recipe as the real ones. It must fail.
inst-planted: | $(INST)
	@mkdir -p $(INST)/planted/planted && touch $(INST)/planted/planted/__init__.py
	@printf 'import unittest\n\n\nclass Planted(unittest.TestCase):\n    def test_fails(self):\n        self.assertEqual(1, 2)\n' \
	  > $(INST)/planted/planted/test_planted.py
	@$(call run-unittest,planted,$(INST)/planted,planted)

# ---------------------------------------------------------------------------- the build's own checks

# A step that fails must fail its target. `must-fail` is a recipe of the same shape as the
# suite recipes above: a command that prints a line the filter lets through and then
# fails, piped through tee and the filter. The last command of that pipeline succeeds, as
# it does for a real suite that fails, so only pipefail can make the recipe fail. If make
# reported success for it, every "passed" of this file would mean nothing.
must-fail:
	$(PIPEFAIL) { echo "a line that is not an ok line"; false; } | tee /dev/null | $(QUIET)

# The same pipeline with nothing in the recipe that sets pipefail. On the make that macOS
# ships (3.81, which ignores .SHELLFLAGS) this is reported as PASSED. It is the proof that
# `must-fail` fails because of pipefail and for no other reason.
unguarded-pipeline:
	{ echo "a line that is not an ok line"; false; } | tee /dev/null | $(QUIET)

make-selftest: $(B)/san/suite $(MAP_EXPECT)
	@if $(MAKE) -s must-fail > /dev/null 2>&1; then echo "make-selftest: a recipe whose first command fails was reported as passed" >&2; exit 1; fi
	@if $(MAKE) -s unguarded-pipeline > /dev/null 2>&1; then \
	  echo "make-selftest: a failing step in a pipeline fails its target. This make ($(MAKE_VERSION)) hides it when the recipe does not set pipefail itself, so every such recipe must"; \
	else \
	  case "$(MAKE_VERSION)" in 3.*) echo "make-selftest: on make $(MAKE_VERSION) the pipeline without pipefail failed too, so must-fail does not test pipefail" >&2; exit 1;; esac; \
	  echo "make-selftest: a failing step in a pipeline fails its target. This make ($(MAKE_VERSION)) applies .SHELLFLAGS, so it fails with or without the recipe's own pipefail"; \
	fi
	@# Every recipe line of this file that pipes into tee sets pipefail itself.
	@bare=$$(grep -n '| tee ' Makefile | grep -v '$$(PIPEFAIL)' | grep -v -E '^[0-9]+:(#|	@#|	@?\{ echo)' || true); \
	  if [ -n "$$bare" ]; then echo "make-selftest: a recipe pipes into tee without \$$(PIPEFAIL):" >&2; echo "$$bare" >&2; exit 1; fi
	@# GNU make applies .SHELLFLAGS (-e): a command that fails on purpose ends the recipe before a
	@# later `[ $$? ...` can read its status. Capture it instead: rc=0; cmd || rc=$$$$?; [ $$$$rc -eq 1 ].
	@late=$$(grep -n -E '\[ \$$\$$\? ' Makefile mk/*.mk | grep -v -E '^[^:]+:[0-9]+:	@#' || true); \
	  if [ -n "$$late" ]; then echo "make-selftest: a recipe reads \$$\$$? after a command that -e would have ended on:" >&2; echo "$$late" >&2; exit 1; fi
	@# The suite without the reference: told that the tree is absent it skips the one check and passes.
	@VT_REFERENCE=absent VT_MAP_EXPECT=/nonexistent/map_expect.jsonl $(B)/san/suite > $(B)/san/out-no-reference.txt 2>&1 \
	  || { echo "make-selftest: the suite fails when the reference tree is absent" >&2; tail -5 $(B)/san/out-no-reference.txt >&2; exit 1; }
	@[ "$$(grep -c '^skip  ' $(B)/san/out-no-reference.txt)" = 1 ] && grep -q ' 0 failures' $(B)/san/out-no-reference.txt \
	  || { echo "make-selftest: without the reference the suite must skip exactly one test and pass the rest" >&2; exit 1; }
	@# Not told so, a missing expectation file is a failure: nothing is skipped by accident.
	@if VT_MAP_EXPECT=/nonexistent/map_expect.jsonl $(B)/san/suite > /dev/null 2>&1; then \
	  echo "make-selftest: the suite passed with its expectation file missing and no word that the tree is absent" >&2; exit 1; fi
	@# And make itself takes the branch: with no tree it writes no expectations and prints the one line.
	@$(MAKE) -n test ORACLE_TREE=/nonexistent/tree > $(B)/dry-no-reference.txt 2>&1
	@grep -q 'SKIPPED one check' $(B)/dry-no-reference.txt && grep -q 'VT_REFERENCE=absent' $(B)/dry-no-reference.txt \
	  && ! grep -q 'expect.py' $(B)/dry-no-reference.txt \
	  || { echo "make-selftest: 'make test' without the reference tree does not skip the one check cleanly" >&2; exit 1; }
	@$(MAKE) -n test > $(B)/dry-reference.txt 2>&1
	@! grep -q 'SKIPPED' $(B)/dry-reference.txt && grep -q 'VT_REFERENCE=required' $(B)/dry-reference.txt \
	  || { echo "make-selftest: with the reference tree here 'make test' still skips something" >&2; exit 1; }
	@if $(MAKE) -s require-reference ORACLE_TREE=/nonexistent/tree > /dev/null 2>&1; then \
	  echo "make-selftest: make check would run without the reference tree" >&2; exit 1; fi
	@# An instrument whose test fails fails its target, and `make check` reaches every instrument.
	@if $(MAKE) -s inst-planted > /dev/null 2>&1; then echo "make-selftest: an instrument with a failing test was reported as passed" >&2; exit 1; fi
	@# (Read from this file, not from `make -n check`: a dry run still runs the recursive makes of this target.)
	@grep -q -E '^check: .*\binstruments\b' Makefile || { echo "make-selftest: make check does not run the instruments" >&2; exit 1; }
	@for t in instrument-inventory inst-mock-panel inst-oracle inst-mock-cloud inst-exporter inst-bench inst-leak inst-fixtures; do \
	  grep -q -E "^instruments: .*\b$$t\b" Makefile || { echo "make-selftest: make check does not reach $$t" >&2; exit 1; }; done
	@echo "make-selftest: without the reference tree one check is skipped and said so, with it nothing is. A failing instrument fails its target, and make check reaches every instrument"

check: require-reference test instruments mapgen-test tsan tcp-link host validate secrets-proof layout-proof size observer-builds maps-proof \
  panel-link e2e mutants make-selftest
	@echo "make check: everything passed"

clean:
	rm -rf $(B) $(ET)/build $(E2E)/build

# Phase 2: fuzzing and the differential of the codecs (mk/phase2.mk). Adds itself to check.
include mk/phase2.mk
# Phase 6: the Home Assistant surface (its own file, so that the phases merge cleanly).
include mk/phase6.mk
# Phase 3a: the line scheduler and the observer decode (its own file, so that the phases merge cleanly).
include mk/phase3.mk

include mk/phase3b.mk
# Phase 4: the cloud uplink (its own file, so that the phases merge cleanly).
include mk/phase4.mk
# Phase 7: robustness, the stall gate's controls, the emulated target, soak (its own file).
include mk/phase7.mk
# Phase 5: the config engine (its own file, so that the phases merge cleanly).
include mk/phase5.mk
# Integration of the phases into one Core (the integration report).
include mk/integ.mk
# fixc: the open cloud findings of the integration's second review (the firmware's cloud review).
include mk/fixc.mk
# fixh: the config and HA review repairs (its own file, so that the packages merge cleanly).
include mk/fixh.mk
# fixt: the repairs of test review 2 (the firmware's test review).
include mk/fixt.mk
# How make check schedules its targets (two phases, quiet timing gates last).
include mk/checkperf.mk
# robust: error states and lwIP behaviour (docs/design/robustness.md).
include mk/robust.mk
# camera: a PIR capture end to end to a real local Home Assistant (docs/design/camera-e2e.md).
include mk/camera.mk

include mk/home.mk
# deploy: go/no-go checks before a deploy, and a Home Assistant config scanner.
include mk/deploy.mk
# eprom: the start-up download decode against pyvisonic (docs/design/eprom-parity.md).
include mk/eprom.mk
# The public entry points: help, ci, examples, emu, leak, clean-esphome (mk/public.mk).
include mk/public.mk
