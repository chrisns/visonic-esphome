# Phase 5, the config engine. Included at the end of the Makefile. The engine's own tests
# are part of the native suites (tests/native/test_cfg_*.cpp), which `make test` already builds
# and runs in every configuration: sanitizers, host-like, observer, lean, riscv under QEMU.
#
#   make phase5         the gate: read off the suite that make test ran under the sanitizers
#                       (every config scenario and gate, the cancel sweep, the frame pool line),
#                       then the job table suite and the strict mock panel. Part of make check
#   make phase5-jobs    the engine behind the Home Assistant job table (components/visonic/
#                       vh_cfg_engine.*), under the sanitizers, with the full and the lean table
#   make phase5-mock    the engine and the line scheduler against the strict mock panel
#                       (tools/mock_panel, firmware profile) over two pipes: zero violations,
#                       no write while armed, and the planted gate caught. Needs the reference
#                       tree for the settings map the mock lays into its memory
#   make phase5-size    the static size of the engine as the embedded compiler lays it out
#                       (riscv32, -Os), written to tests/native/build/phase5-size.txt

P5 := tests/phase5
P5B := $(B)/phase5
P5_OUT := $(B)/san/out.txt
P5_MAP_DIR := $(ORACLE_TREE)/custom_components/visonic/panel_config/maps
P5_INC := -I$(P5B)/inc -Icomponents/visonic -I$(NT) -I$(CORE)
P5_RIG := $(NT)/vt.cpp $(NT)/vt_stubs.cpp $(NT)/vt_cfg_rig.cpp
P5_DEP := $(CORE_SRC) $(CORE_HDR) $(VH_SRC) $(VH_HDR) $(P5_RIG) $(NT)/vt_cfg_rig.h mk/phase5.mk

.PHONY: phase5 phase5-jobs phase5-mock phase5-size

$(P5B)/inc/esphome/components/visonic_core:
	@mkdir -p $(P5B)/inc/esphome/components
	@ln -sfn $(CURDIR)/$(CORE) $@

# The job table suite: the core, the surface's files and the native rig, with a main of the
# test framework's own (vt.cpp runs every registered test).
$(P5B)/jobs-%/suite: $(P5_DEP) $(P5)/test_cfg_jobs.cpp $(GEN)/%/visonic_map_table.cpp | $(P5B)/inc/esphome/components/visonic_core
	@mkdir -p $(@D)
	@printf '#include "vt.h"\nint main() { return vt::run_all() == 0 ? 0 : 1; }\n' > $(@D)/main.cpp
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer $(P5_INC) -I$(GEN)/$* $(CORE_SRC) $(VH_SRC) $(P5_RIG) $(P5)/test_cfg_jobs.cpp \
	  $(@D)/main.cpp $(GEN)/$*/visonic_map_table.cpp -o $@

phase5-jobs: $(P5B)/jobs-full/suite $(P5B)/jobs-lean/suite
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $(P5B)/jobs-full/suite | tee $(P5B)/jobs-full/out.txt | $(QUIET)
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $(P5B)/jobs-lean/suite | tee $(P5B)/jobs-lean/out.txt | $(QUIET)

# The strict mock panel judges the C++ engine's bytes. Host only: a child process and two pipes.
$(P5B)/mock/cfg_mock: $(CORE_SRC) $(CORE_HDR) $(P5)/cfg_mock.cpp $(NT)/vt.cpp $(NT)/vt_stubs.cpp $(GEN_FULL) mk/phase5.mk
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer -I$(CORE) -I$(NT) -I$(GEN)/full $(CORE_SRC) $(NT)/vt.cpp $(NT)/vt_stubs.cpp \
	  $(P5)/cfg_mock.cpp $(GEN_FULL) -o $@

phase5-mock: $(P5B)/mock/cfg_mock require-reference
	$(PIPEFAIL) VISONIC_MAP_DIR=$(P5_MAP_DIR) PY=$(PY) PYTHONDONTWRITEBYTECODE=1 $< | tee $(P5B)/mock/out.txt | $(QUIET)
	@grep -q '^ok   phase5_mock_every_operation_zero_violations' $(P5B)/mock/out.txt
	@grep -q '^ok   phase5_mock_write_refused_while_armed' $(P5B)/mock/out.txt
	@grep -q '^ok   phase5_mock_planted_gate_is_caught' $(P5B)/mock/out.txt
	@grep 'phase5 mock:' $(P5B)/mock/out.txt

phase5: test-san phase5-jobs phase5-mock
	@n=$$(grep -c -E '^ok +(ce[0-9]+_|gate_k|gate_n2|ls_p5_)' $(P5_OUT) || true); \
	  bad=$$(grep -c -E '^FAIL +(ce[0-9]+_|gate_k|gate_n2|ls_p5_)' $(P5_OUT) || true); \
	  [ "$$bad" = 0 ] && [ $$n -ge 61 ] || { echo "phase5: $$n config scenarios and gates passed, $$bad failed (61 expected)" >&2; exit 1; }; \
	  echo "phase5: $$n config scenarios and gates passed"
	@grep -q 'config engine cancel sweep: 9 operations' $(P5_OUT) || { echo "phase5: the cancel sweep did not report" >&2; exit 1; }
	@grep 'config engine cancel sweep' $(P5_OUT)
	@grep 'config engine frame pool' $(P5_OUT)
	@grep -q 'eng_plan: 17 vectors' $(P5_OUT) || { echo "phase5: the eng_plan vectors did not run" >&2; exit 1; }

# The riscv objects are those of make test-riscv: the same compiler and flags as the firmware's.
phase5-size: $(B)/riscv/vc_cfg_engine.o $(B)/riscv/vc_cfg_plan.o | $(P5B)/inc/esphome/components/visonic_core
	@mkdir -p $(P5B)/riscv
	$(RISCV_BIN)/riscv32-esp-elf-g++ $(RISCV_ARCH) $(STD) $(WARN) -Os -ffunction-sections -fdata-sections $(P5_INC) \
	  -I$(GEN)/full -c components/visonic/vh_cfg_engine.cpp -o $(P5B)/riscv/vh_cfg_engine.o
	@$(RISCV_BIN)/riscv32-esp-elf-size $^ $(P5B)/riscv/vh_cfg_engine.o > $(B)/phase5-size.txt
	@printf 'sizeof(CfgEngine) on riscv32: ' >> $(B)/phase5-size.txt
	@printf '#include "vc_cfg_engine.h"\nchar probe[sizeof(vcore::CfgEngine)];\n' > $(P5B)/riscv/probe.cpp
	@$(RISCV_BIN)/riscv32-esp-elf-g++ $(RISCV_ARCH) $(STD) -Os -I$(CORE) -I$(GEN)/full -c $(P5B)/riscv/probe.cpp -o $(P5B)/riscv/probe.o
	@$(RISCV_BIN)/riscv32-esp-elf-size $(P5B)/riscv/probe.o | awk 'NR==2 {print $$3}' >> $(B)/phase5-size.txt
	@cat $(B)/phase5-size.txt

check: phase5
