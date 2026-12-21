# Phase 4, the cloud uplink. Included at the end of the Makefile. The unit and gate tests are
# part of the native suites (tests/native/test_cloud_*.cpp, test_dl_cache.cpp,
# test_uplink_https.cpp, test_capture_shelf.cpp), which `make test` already builds and runs in
# every configuration.
#
#   make phase4          the gate, read off the suite that make test ran under the sanitizers:
#                        every cloud gate test of safety-gates.md section 1 passed by its frozen name
#   make phase4-mutants  each gate taken out of a copy of the core in turn: the suite must fail
#                        (the failing-first proof). About 30 builds and runs, slow
#   make phase4-e2e      the cloud rig against the strict mock cloud and the mock panel, through
#                        tests/e2e/runner.py, one run per scenario of tests/cloud_rig/scenarios
#   make cloud-rig       the rig's build alone (tests/cloud_rig/build.sh), which phase4-e2e runs
#                        first. A target of its own so that make check builds it in the wide
#                        phase and the quiet phase only runs it
#   make phase4-size     the static size of the new roles as the embedded compiler lays them out
#                        (riscv32, -Os), written to tests/native/build/phase4-size.txt

P4_OUT := $(B)/san/out.txt
P4_GATES := gate_c01_ gate_c02_ gate_c03_ gate_c04_ gate_c05_ gate_c06_ gate_c07_ gate_c08_ gate_c09_ gate_c10_ \
  gate_c11_ gate_c12_ gate_c13_ gate_c14_ gate_c15_ gate_c16_ gate_c17_ gate_c18_ gate_c19_ gate_c20_ gate_c21_ \
  gate_c22_ gate_c23_ gate_c24_ gate_c25_cloud_mute gate_c25_unlisted gate_n10_
P4_SESSION := cl01_ cl04_ cl05_ cl06_ cl07_ cl08_ cl09_ fs07_ fs08_ fs09_ fs11_ fs20_ fs25_ fs26_

.PHONY: phase4 phase4-mutants phase4-e2e phase4-size cloud-rig

phase4: test-san
	@for s in $(P4_GATES) $(P4_SESSION); do grep -q -E "^ok +$$s" $(P4_OUT) || { echo "phase4: no passing test named $$s*" >&2; exit 1; }; done
	@echo "phase4: all 25 cloud gates of safety-gates.md section 1 and G-N10 pass by their frozen names, and the session, cache and film tests"

phase4-mutants: $(GEN_FULL) $(MAP_EXPECT)
	LLVM="$(LLVM)" python3 $(NT)/mutants_phase4.py

cloud-rig: $(GEN_FULL)
	tests/cloud_rig/build.sh

phase4-e2e: cloud-rig
	tests/cloud_rig/run_all.sh

phase4-size: $(B)/riscv/vc_cloud_link.o $(B)/riscv/vc_cloud_role.o $(B)/riscv/vc_dl_cache.o $(B)/riscv/vc_uplink_https.o \
  $(B)/riscv/vc_cloud_uplink.o $(B)/riscv/vc_capture_shelf.o
	@$(RISCV_BIN)/riscv32-esp-elf-size $^ > $(B)/phase4-size.txt
	@cat $(B)/phase4-size.txt

check: phase4
