# fixh: the config engine and Home Assistant surface repairs of the config-ha review
# (the firmware's config-ha review). Included at the end of the Makefile.
#
#   make fixh-jobs      the engine behind the job table against the panel double, under the
#                       sanitizers, full and lean: a person's job against the automatic
#                       refresh in both tick orders (F0), an enrol under a long installer
#                       settle (F4), the person share of the login budget (F3), the job table
#                       keep (F6) and the result size (F7)
#   make fixh-package   the Home Assistant package in Home Assistant 2026.11.0 (the 6b
#                       virtualenv): the boot-only alerts fire after a restart (F2), an
#                       unconfirmed enrol alerts (F4), and the clip automation refuses a zone
#                       that is not a number or an event from another node (F10)
#                       The push package (test_package_notify.py) and the blueprints
#                       (test_blueprints.py: schema, selectors, README links, instances) too
#   make fixh           both. Part of make check
#
# The engine-only tests (F9, F11) are in tests/native/test_review2_config.cpp and the surface
# tests (F5, F8) in tests/ha6/test_review2_config.cpp; make test and make ha6 run them.

FIXH_T := tests/phase5/test_review2_jobs.cpp

.PHONY: fixh fixh-jobs fixh-package

$(P5B)/fixh-%/suite: $(P5_DEP) $(FIXH_T) mk/fixh.mk $(GEN)/%/visonic_map_table.cpp | $(P5B)/inc/esphome/components/visonic_core
	@mkdir -p $(@D)
	@printf '#include "vt.h"\nint main() { return vt::run_all() == 0 ? 0 : 1; }\n' > $(@D)/main.cpp
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -fno-omit-frame-pointer $(P5_INC) -I$(GEN)/$* $(CORE_SRC) $(VH_SRC) $(P5_RIG) $(FIXH_T) \
	  $(@D)/main.cpp $(GEN)/$*/visonic_map_table.cpp -o $@

fixh-jobs: $(P5B)/fixh-full/suite $(P5B)/fixh-lean/suite
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $(P5B)/fixh-full/suite | tee $(P5B)/fixh-full/out.txt | $(QUIET)
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $(P5B)/fixh-lean/suite | tee $(P5B)/fixh-lean/out.txt | $(QUIET)

# Home Assistant itself, from the 6b virtualenv, loopback only (run_contract.sh); no node.
fixh-package:
	HA6_PY="$(HA6_PY)" $(HA6B)/run_contract.sh test_package_review2.py test_package_network.py test_package_notify.py test_blueprints.py

fixh: fixh-jobs fixh-package

check: fixh
