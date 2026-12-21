# Phase 2, the codecs: fuzzing and the differential against the Python reference.
# Included at the end of the Makefile. The vector tests themselves are part of the native
# suites (tests/native/test_vec_*.cpp), which `make test` already builds and runs.
#
#   make fuzz-smoke     every fuzz target for FUZZ_SMOKE_S seconds (default 10), fixed seed,
#                       on a copy of its seed corpus. Part of make check
#   make fuzz           the same for FUZZ_SECONDS seconds per target (default 120). Not in check
#   make differential   the classifier and the three readers over the seed corpus and every
#                       corpus a fuzz run left, through the C++ codecs and the Python reference
#                       (tests/fuzz/differential.py). Any disagreement fails. Part of make check
#   make phase2         both checks of make check

FZ := tests/fuzz
FB := $(B)/fuzz
FUZZ_TARGETS := line uplink cloud cloud_parse classify b0_walker dc09_unseal http_reply update_json
FUZZ_SMOKE_S ?= 10
FUZZ_SECONDS ?= 120
FUZZ_FLAGS := $(STD) -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -I$(CORE) -I$(GEN)/full -I$(FZ)
FUZZ_DEP := $(CORE_SRC) $(CORE_HDR) $(GEN_FULL) $(FZ)/fuzz_targets.cpp $(FZ)/fuzz_input.h mk/phase2.mk
upper = $(shell echo $(1) | tr a-z A-Z)

.PHONY: fuzz-build fuzz-seed fuzz-smoke fuzz differential phase2

$(FB)/bin/%: $(FUZZ_DEP)
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(FUZZ_FLAGS) -DFUZZ_$(call upper,$*) $(CORE_SRC) $(GEN_FULL) $(FZ)/fuzz_targets.cpp -o $@

fuzz-build: $(addprefix $(FB)/bin/,$(FUZZ_TARGETS))

# The seeds are written into a fresh directory each time the vectors or the script change.
$(FB)/seed/.done: $(FZ)/differential.py $(wildcard tests/vectors/*.jsonl)
	$(PYRUN) $(FZ)/differential.py seed $(FB)/seed
	@touch $@

fuzz-seed: $(FB)/seed/.done

# One run per target. libFuzzer writes new inputs into its first corpus directory, so that
# is a copy under build/, never the seeds. A crash, a leak or a failed rule exits non-zero.
define fuzz-run
	@for t in $(FUZZ_TARGETS); do \
	  mkdir -p $(FB)/corpus/$$t $(FB)/artifacts/$$t; cp -n $(FB)/seed/$$t/* $(FB)/corpus/$$t/ 2>/dev/null || true; \
	  $(FB)/bin/$$t -max_total_time=$(1) -seed=1 -timeout=10 -rss_limit_mb=2048 -print_final_stats=1 \
	    -artifact_prefix=$(FB)/artifacts/$$t/ $(FB)/corpus/$$t > $(FB)/$$t.log 2>&1 \
	    || { echo "fuzz: $$t FAILED" >&2; tail -40 $(FB)/$$t.log >&2; exit 1; }; \
	  runs=$$(grep -o 'stat::number_of_executed_units: *[0-9]*' $(FB)/$$t.log | grep -o '[0-9]*$$'); \
	  echo "fuzz: $$t $(1) s, $$runs runs, corpus $$(ls $(FB)/corpus/$$t | wc -l | tr -d ' ') inputs, no crash"; \
	done
endef

fuzz-smoke: fuzz-build fuzz-seed
	$(call fuzz-run,$(FUZZ_SMOKE_S))

fuzz: fuzz-build fuzz-seed
	$(call fuzz-run,$(FUZZ_SECONDS))

$(FB)/replay: $(CORE_SRC) $(CORE_HDR) $(GEN_FULL) $(FZ)/replay.cpp $(FZ)/fuzz_input.h mk/phase2.mk
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I$(CORE) -I$(GEN)/full -I$(FZ) \
	  $(CORE_SRC) $(GEN_FULL) $(FZ)/replay.cpp -o $@

# The seeds, and whatever the fuzz runs have added to the four corpora that have a reference.
differential: $(FB)/replay fuzz-seed require-reference
	@mkdir -p $(FB)/corpus
	$(PYRUN) $(FZ)/differential.py diff $(FB)/replay $(FB)/seed $(FB)/corpus

phase2: fuzz-smoke differential

check: phase2
