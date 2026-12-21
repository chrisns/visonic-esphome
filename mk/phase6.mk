# Phase 6: the Home Assistant surface. Included at the end of the repo Makefile.
#
#   make ha6            the surface's native suite (sanitizers, the ESPHome host flags, the lean
#                       table), its compile on the embedded GCC, and its planted mistakes
#   make ha6-host       the host build with the fake panel and the API, loopback only
#   make ha6-contract   6b: a real Home Assistant adopts that build over 127.0.0.1
#   make ha6-tools      the migration tool and the package files, against fixtures and the
#                       dated registry snapshots (counts only, nothing written into the repo)
#   make ha6-size       the user's build shape on esp32dev, compile only, through the size gate
#   make phase6         all of the above. `make check` runs it
#
# Nothing here installs anything. The 6b virtualenv is made once by hand: the head of
# tests/ha6b/run_contract.sh says how, from tests/ha6b/requirements.txt.

HA6 := tests/ha6
HA6B := tests/ha6b
HB := $(HA6)/build
VH_SRC := $(sort $(wildcard components/visonic/vh_*.cpp))
VH_HDR := $(wildcard components/visonic/vh_*.h)
HA6_TEST := $(sort $(wildcard $(HA6)/*.cpp))
HA6_DEP := $(VH_SRC) $(VH_HDR) $(HA6_TEST) $(HA6)/rig.h $(CORE_SRC) $(CORE_HDR) $(NT)/vt.cpp $(NT)/vt.h $(NT)/vt_master.cpp $(NT)/vt_trace.cpp $(NT)/vt_stubs.cpp $(NT)/vt_jsonl.cpp $(NT)/vt_master.h $(NT)/vt_trace.h $(NT)/vt_stubs.h $(NT)/vt_jsonl.h mk/phase6.mk
# The surface includes the core as the ESPHome build lays it out: esphome/components/visonic_core/.
HA6_INC := -I$(HB)/inc -Icomponents/visonic -I$(HA6) -I$(NT) -I$(CORE)
# The trace walker and the master under it: tests/ha6/test_trace_events.cpp walks the mock
# panel's recorded scenarios through the real decode into the surface.
HA6_TRACE := $(NT)/vt_master.cpp $(NT)/vt_trace.cpp $(NT)/vt_stubs.cpp $(NT)/vt_jsonl.cpp
HA6_SRC := $(CORE_SRC) $(VH_SRC) $(HA6_TEST) $(NT)/vt.cpp $(HA6_TRACE)
# The 6b virtualenv: ../visonic-esphome-tools/ha-venv when it exists, else python3 (it needs
# the packages of tests/ha6b/requirements.txt).
HA6_PY ?= $(or $(wildcard $(abspath $(CURDIR)/../visonic-esphome-tools/ha-venv/bin/python)),python3)

.PHONY: ha6 ha6-san ha6-hostlike ha6-lean ha6-riscv ha6-mutants ha6-host ha6-contract ha6-tools ha6-size phase6

$(HB)/inc/esphome/components/visonic_core:
	@mkdir -p $(HB)/inc/esphome/components
	@ln -sfn $(CURDIR)/$(CORE) $@

$(HB)/san/suite: $(HA6_DEP) $(GEN_FULL) | $(HB)/inc/esphome/components/visonic_core
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer -DUSE_VISONIC_FAKE_PANEL $(HA6_INC) -I$(GEN)/full $(HA6_SRC) $(GEN_FULL) -o $@

ha6-san: $(HB)/san/suite
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $< | tee $(HB)/san/out.txt | $(QUIET)

# The flags of the ESPHome host build, with the machine's g++.
$(HB)/hostlike/suite: $(HA6_DEP) $(GEN_FULL) | $(HB)/inc/esphome/components/visonic_core
	@mkdir -p $(@D)
	$(HOST_CXX) $(HOSTLIKE) -DUSE_VISONIC_FAKE_PANEL $(HA6_INC) -I$(GEN)/full $(HA6_SRC) $(GEN_FULL) -o $@

ha6-hostlike: $(HB)/hostlike/suite
	$(PIPEFAIL) $< | tee $(HB)/hostlike/out.txt | $(QUIET)

# The lean table: no display text. Config entities and get_settings fall back to numbers.
$(HB)/lean/suite: $(HA6_DEP) $(GEN_LEAN) | $(HB)/inc/esphome/components/visonic_core
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer -DUSE_VISONIC_FAKE_PANEL $(HA6_INC) -I$(GEN)/lean $(HA6_SRC) $(GEN_LEAN) -o $@

ha6-lean: $(HB)/lean/suite
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $< | tee $(HB)/lean/out.txt | $(QUIET)

# The surface compiles with the firmware's GCC release (32-bit), with the core's warnings.
ha6-riscv: $(VH_SRC) $(VH_HDR) $(GEN_FULL) | $(HB)/inc/esphome/components/visonic_core
	@mkdir -p $(HB)/riscv
	@for src in $(VH_SRC); do \
	  $(RISCV_BIN)/riscv32-esp-elf-g++ $(RISCV_ARCH) $(STD) $(WARN) -Os -DUSE_VISONIC_FAKE_PANEL $(HA6_INC) -I$(GEN)/full \
	    -c $$src -o $(HB)/riscv/$$(basename $$src .cpp).o || exit 1; \
	done
	@echo "ha6-riscv: $(words $(VH_SRC)) surface files compile with the embedded GCC under the core's warnings"
	@# The debug dump streams: it may not allocate (ha-surface.md 9.7). Same search as noheap.
	@$(RISCV_BIN)/riscv32-esp-elf-nm -u $(HB)/riscv/vh_dump.o > $(HB)/riscv/vh_dump.undefined.txt
	@bad=$$(grep -E '$(NOHEAP_RE)' $(HB)/riscv/vh_dump.undefined.txt || true); \
	if [ -n "$$bad" ]; then echo "ha6-riscv: the debug dump refers to heap or exception symbols:" >&2; echo "$$bad" >&2; exit 1; fi
	@echo "ha6-riscv: the debug dump asks for no allocator symbol"

# Planted mistakes in a copy of the surface and the desk: the suites must catch each one.
ha6-mutants: $(GEN_FULL) | $(HB)/inc/esphome/components/visonic_core
	$(PYRUN) $(HA6)/mutants.py --llvm $(LLVM) --gen $(GEN)/full

ha6: ha6-san ha6-hostlike ha6-lean ha6-riscv ha6-mutants
	@echo "ha6: the surface's native suites passed, and every planted mistake was caught"

# ---------------------------------------------------------------------------- 6b

ha6-host:
	$(HA6B)/build_host.sh

ha6-contract: ha6-host
	HA6_PY="$(HA6_PY)" $(HA6B)/run_contract.sh

ha6-tools: | $(INST)
	@$(call run-unittest-dir,tools/ha_migrate/tests,ha6-tools)

ha6-size:
	$(ET)/esphome.sh compile vcore-esp32-ha.yaml
	python3 tools/size_gate.py $(ET)/.esphome/build/vcore-esp32-ha

# ha6-tools is a manual target, not part of `make check` (INVENTORY_MANUAL in the Makefile says so).
phase6: ha6 ha6-contract ha6-size
	@echo "phase6: the Home Assistant surface passed"

check: phase6

INVENTORY += tools/ha_migrate/tests:ha6-tools $(HA6B):ha6-contract
