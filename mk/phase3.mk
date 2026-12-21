# Phase 3a, the line scheduler and the receive decode in observer mode. Included at the end
# of the Makefile. The tests themselves are part of the native suites (tests/native/test_line*.cpp
# and test_parity3a.cpp), which `make test` already builds and runs in every configuration.
#
#   make phase3        the gate, read off the suite that make test ran under the sanitizers:
#                      every contention matrix cell (325), the thirteen review sequences, and the
#                      observer's parity over all 50 traces. Part of make check
#   make phase3-size   the static size of the new roles as the embedded compiler lays them out
#                      (riscv32, -Os), written to tests/native/build/phase3-size.txt

P3_OUT := $(B)/san/out.txt
P3_SEQ := seq_s1_ seq_s2_ seq_s3_ seq_s4_ seq_s5_ seq_s6_ seq_s7_ seq_s8_ seq_s9_ ls37_s10_ seq_s11_ ls43_ seq_s14_

.PHONY: phase3 phase3-size

phase3: test-san
	@grep -q 'matrix C: 40 cells; 325 cells in all' $(P3_OUT) || { echo "phase3: the contention matrix did not report all 325 cells" >&2; exit 1; }
	@grep -q 'phase 3a parity: 50 of 50 traces' $(P3_OUT) || { echo "phase3: observer parity did not pass all 50 traces" >&2; exit 1; }
	@for s in $(P3_SEQ); do grep -q -E "^ok +$$s" $(P3_OUT) || { echo "phase3: the review sequence test $$s did not pass" >&2; exit 1; }; done
	@grep 'matrix C:' $(P3_OUT)
	@grep 'phase 3a parity' $(P3_OUT)
	@echo "phase3: 325 matrix cells, 13 review sequences, 50 of 50 traces in observer mode"

# The riscv objects are those of make test-riscv: the same compiler and flags as the firmware's.
phase3-size: $(B)/riscv/vc_line.o $(B)/riscv/vc_line_matrix.o $(B)/riscv/vc_decode.o $(B)/riscv/vc_panel_state.o \
  $(B)/riscv/vc_tap.o $(B)/riscv/vc_sha256.o
	@$(RISCV_BIN)/riscv32-esp-elf-size $^ > $(B)/phase3-size.txt
	@cat $(B)/phase3-size.txt

check: phase3
