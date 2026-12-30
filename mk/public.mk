# The public entry points. Included at the end of the repo Makefile. `make help` lists them.
#
# Each one is made of targets defined elsewhere (Makefile, mk/*.mk); nothing here changes
# what those do. CI (.github/workflows/ci.yml) calls these and nothing else, so a red CI
# job can be reproduced locally with the same command.

EXAMPLES_DIR := examples
# Every panel build: one YAML per PowerMaster model. A new model is one new file.
EXAMPLES ?= $(sort $(wildcard $(EXAMPLES_DIR)/panels/powermaster-*.yaml))
EXAMPLE_MAIN := $(EXAMPLES_DIR)/visonic-powermaster.yaml
EXAMPLE_LTE := $(EXAMPLES_DIR)/visonic-lte-s3.yaml
EXAMPLE_ALONE := $(EXAMPLES_DIR)/visonic-standalone.yaml

.PHONY: help ci ci-native ci-host examples examples-config compile size-gate emu emu-full-run leak \
  leak-selftest leak-public leak-local clean-esphome

help:
	@echo "visonic-esphome: an open-source PowerLink module for Visonic PowerMaster panels"
	@echo ""
	@echo "Everyday targets:"
	@echo "  make test            native test suites: sanitizers, host-like, observer, lean table,"
	@echo "                       riscv32 GCC under QEMU, no-heap check, must-not-compile probes, clang-tidy"
	@echo "  make ci              what CI's native job runs: make test, the Home Assistant surface"
	@echo "                       suites (ha6), the soak, the instruments that need no reference"
	@echo "                       tree, the leak guard's own tests and every example's config check"
	@echo "  make examples        compile every panel build in examples/panels/ for esp32dev and"
	@echo "                       run the size gate on each (EXAMPLES=... to choose)"
	@echo "  make examples-config validate every example YAML without compiling (seconds)"
	@echo "  make compile CONFIG=<yaml>    compile one YAML (an example or a tests/esphome config)"
	@echo "  make size-gate CONFIG=<yaml>  the size gate on that compiled YAML"
	@echo "  make size            esp32dev skeleton build and the size gate, with its planted breaches"
	@echo "  make emu             the esp32dev image under Espressif's QEMU: heap, stack and loop gates"
	@echo "                       (needs qemu-system-xtensa on PATH or VCORE_QEMU)"
	@echo "  make emu-full        the full emulated scenario: PowerLink, arm, disarm, capture, cloud"
	@echo "  make leak            leak guard self-tests, the public scan, and the private denylist scan"
	@echo "                       when ~/.config/visonic-esphome/denylist exists"
	@echo "  make check           everything, including live host runs and mutants. Needs the"
	@echo "                       reference tree (VISONIC_ORACLE_TREE)"
	@echo "  make quick           the most valuable part of check in a few minutes"
	@echo "  make clean           remove native build output;  make clean-esphome  remove ESPHome builds"
	@echo ""
	@echo "Tools in use (override any of them: make test LLVM=/path/to/llvm/bin):"
	@echo "  LLVM=$(LLVM)"
	@echo "  HOST_CXX=$(HOST_CXX)"
	@echo "  RISCV_BIN=$(RISCV_BIN)"
	@echo "  ESPHOME=$(ESPHOME)  ESPHOME_IDF=$(ESPHOME_IDF)"
	@echo "  VISONIC_ORACLE_TREE=$(ORACLE_TREE) ($(if $(HAVE_REFERENCE),present,absent))"
	@echo ""
	@echo "Nothing here uploads, flashes or talks to a device. Install: README.md."

# ---------------------------------------------------------------------------- examples

# One YAML through the right wrapper: the tests' own configs through tests/esphome/esphome.sh
# (which writes their dummy secrets), anything else through tools/examples.sh.
define compile-one
	@case "$(1)" in \
	  $(ET)/*) $(ET)/esphome.sh $(2) $(notdir $(1)) ;; \
	  *) ESPHOME=$(ESPHOME) tools/examples.sh $(2) $(1) ;; \
	esac
endef

# The build directory of a compiled YAML: <its folder>/.esphome/build/<node name>. The node
# name is the first `  name:` of the file (esphome.name, or the `name` substitution).
build-dir-of = $(dir $(1)).esphome/build/$(shell sed -n 's/^  name: *\([A-Za-z0-9_-]*\).*/\1/p' $(1) | head -1)

compile:
	@[ -n "$(CONFIG)" ] || { echo "make compile: set CONFIG=<yaml>" >&2; exit 2; }
	$(call compile-one,$(CONFIG),compile)

size-gate:
	@[ -n "$(CONFIG)" ] || { echo "make size-gate: set CONFIG=<yaml>" >&2; exit 2; }
	python3 tools/size_gate.py $(call build-dir-of,$(CONFIG))

examples-config:
	@for yaml in $(EXAMPLE_MAIN) $(EXAMPLE_LTE) $(EXAMPLE_ALONE) $(EXAMPLES); do \
	  ESPHOME=$(ESPHOME) tools/examples.sh config $$yaml > $(EXAMPLES_DIR)/.config-check.txt 2>&1 \
	    || { tail -40 $(EXAMPLES_DIR)/.config-check.txt >&2; rm -f $(EXAMPLES_DIR)/.config-check.txt; exit 1; }; \
	  echo "examples-config: $$yaml is valid"; \
	done; rm -f $(EXAMPLES_DIR)/.config-check.txt

examples:
	@for yaml in $(EXAMPLES); do \
	  ESPHOME=$(ESPHOME) tools/examples.sh compile $$yaml || exit 1; \
	  python3 tools/size_gate.py $(EXAMPLES_DIR)/panels/.esphome/build/$$(sed -n 's/^  name: *\([A-Za-z0-9_-]*\).*/\1/p' $$yaml | head -1) || exit 1; \
	done
	@echo "examples: $(words $(EXAMPLES)) panel builds compiled and inside the size gate"

# ---------------------------------------------------------------------------- emulator

# The emulated esp32 (mk/phase7.mk, mk/robust.mk). emu-full is defined in mk/robust.mk.
emu: emu-heap

# ---------------------------------------------------------------------------- leaks

# The leak guard's own tests write their own sandbox denylist: no private file needed.
leak-selftest: | $(INST)
	@echo "leak: the leak guard's own tests"
	@$(call run-unittest-dir,tools/tests_leak,leak-guard)

# Generic patterns (home paths, LAN addresses, MACs, panel ids, dashes in prose), no private file.
leak-public:
	@$(PY) -B tools/leak_public.py

# The owner's denylist scan over the whole tree, when the denylist is on this machine.
leak-local:
	@if [ -r "$${VISONIC_DENYLIST:-$$HOME/.config/visonic-esphome/denylist}" ]; then tools/leak_check.sh --all; \
	else echo "leak: no private denylist on this machine, so the denylist scan is skipped (CI never has one)"; fi

leak: leak-selftest leak-public leak-local

# ---------------------------------------------------------------------------- CI aggregates

# What CI's native job runs. Nothing in it needs the reference tree, a device or a network.
ci-native: test ha6 soak inst-fixtures inst-mock-panel inst-mock-cloud inst-bench
	@echo "make ci-native: passed"

ci: ci-native leak-selftest examples-config
	@echo "make ci: passed"

# The live host runs: an ESPHome host build against the mock panel and mock cloud on
# 127.0.0.1. The socket fence uses Mach-O interposing, so this runs on macOS for now.
ci-host: stall-host panel-link e2e log-scan
	@echo "make ci-host: passed"

# Every ESPHome build output this repo makes. They are large (hundreds of MB each).
clean-esphome:
	rm -rf $(ET)/.esphome/build $(ET)/build tests/emu/build tests/emu/build-* \
	  $(EXAMPLES_DIR)/.esphome $(EXAMPLES_DIR)/panels/.esphome $(EXAMPLES_DIR)/common/.esphome
