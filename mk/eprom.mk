# eprom (round 2): the decode vectors of the start-up download, made by pyvisonic 4.1.6 itself
# (tools/oracle/eprom_vectors.py) with the oracle's interpreter. The firmware's side of them is
# tests/native/test_eprom.cpp, in every native configuration. This target makes them afresh and
# fails when they differ from the committed tests/eprom/eprom_decode.jsonl.

.PHONY: eprom-vectors

EPROM_PY ?= $(or $(ORACLE_PYTHON),$(shell command -v python3.14 || command -v python3))

eprom-vectors: | $(INST)
	@echo "eprom vectors: pyvisonic 4.1.6 against tests/eprom/eprom_decode.jsonl"
	@PYTHONDONTWRITEBYTECODE=1 $(EPROM_PY) -B tools/oracle/eprom_vectors.py check

check: eprom-vectors
