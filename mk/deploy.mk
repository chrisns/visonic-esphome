# The live entity id swap (tools/ha_migrate/live.py) against a fake Home Assistant
# websocket and REST server on 127.0.0.1, built from a made-up registry export. The dry run
# sends no update; apply then rollback leaves the registry as it was.
.PHONY: ha-migrate-live

ha-migrate-live: | $(INST)
	@echo "ha-migrate-live: the entity id swap, its journal and rollback (fake HA on 127.0.0.1)"
	@$(call run-unittest-dir,tools/ha_migrate/live_tests,ha-migrate-live)

check: ha-migrate-live

INVENTORY += tools/ha_migrate/live_tests:ha-migrate-live
