# robust: error states and lwIP behaviour (docs/design/robustness.md). Included at the end
# of the repo Makefile.
#
#   make lwip-model   the TCP client adapter's esp32 code (va_tcp.cpp with USE_ESP32) against a
#                     model of lwIP's sockets and DNS (tests/native/lwip): getpeername from
#                     SYN_SENT, SO_ERROR read once, a refused connect as ECONNRESET, ENFILE,
#                     ERR_VAL with no DNS server, EHOSTUNREACH on a Wi-Fi drop. Every end of a
#                     link must be logged with its reason. Then the control without the
#                     writability check of 7207ab6, which must fail.
#   make uart-model   the panel UART adapter's esp32 code (va_serial_esp32.cpp) against a model of
#                     the IDF UART driver as ESPHome installs it (no event queue): a receive ring
#                     that fills up must be said before bytes are lost. Then a control that must fail.
#   make emu-net      the esp32 image under QEMU with a cloud it can reach: the real TCP adapter
#                     on the real lwIP against the mock cloud on 127.0.0.1 (tests/emu/run_emu_net.py).
#                     Not part of `make check`: it runs for minutes, and it fails today on one open
#                     finding (a loop pass over its budget during the cloud's id mark write,
#                     docs/design/robustness.md section 4). `make robust` runs it.
#   make emu-full     the whole image of vcore-emu-net.yaml under QEMU with the mock panel on its
#                     UART, the mock cloud through guestfwd and this machine on its API and capture
#                     endpoint (tests/emu/run_emu_full.py). Two passes of 600 s of guest time:
#                     the wall clock pass drives PowerLink, arm home and disarm over the API, a
#                     capture fetched over the endpoint and a cloud session with its HTTPS polls;
#                     the jump clock pass (run_emu.py's clock) judges the settled loop gap. Both
#                     judge resets, heap, stacks and the hub's 20 ms budget. Then a control: the
#                     same facts against an impossible heap floor must fail. One known finding
#                     is pinned narrowly (D1: a store write takes a hub pass over budget); the
#                     pin fails the run when the finding goes. Timing-sensitive (CHECK_QUIET).
#                     docs/design/emu-full.md.

.PHONY: lwip-model uart-model emu-net-build emu-net emu-full robust

lwip-model: $(GEN_FULL)
	LLVM="$(LLVM)" $(NT)/lwip/run.sh

uart-model: $(GEN_FULL)
	LLVM="$(LLVM)" $(NT)/uart/run.sh

emu-net-build:
	$(ET)/esphome.sh compile vcore-emu-net.yaml

emu-net: emu-net-build
	$(PYRUN) tests/emu/run_emu_net.py

# Needs aioesphomeapi: the Home Assistant venv's Python (HA6_PY, mk/phase6.mk).
EMU_FULL_RUN := PYTHONDONTWRITEBYTECODE=1 nice $(HA6_PY) -B tests/emu/run_emu_full.py
emu-full: emu-net-build
	@cd tests/emu && PYTHONDONTWRITEBYTECODE=1 $(HA6_PY) -B -m unittest -q test_run_emu_full
	$(EMU_FULL_RUN) --clock wall --out tests/emu/build-full-wall
	$(EMU_FULL_RUN) --clock jump --steps "" --out tests/emu/build-full-jump
	@rc=0; $(EMU_FULL_RUN) --rejudge tests/emu/build-full-wall --min-free-heap 100000000 > /dev/null 2>&1 || rc=$$?; \
	  [ $$rc -eq 1 ] || { echo "emu-full: the heap gate did not fail against an impossible floor" >&2; exit 1; }
	$(PYRUN) tests/logscan/scan.py tests/emu/build-full-wall/uart0.log tests/emu/build-full-jump/uart0.log

# Timing-sensitive: the quiet phase of make check (mk/checkperf.mk, CHECK_QUIET).
check: emu-full

INVENTORY += tests/native/lwip:lwip-model tests/native/uart:uart-model tests/emu/run_emu_net.py:emu-net \
  tests/emu/run_emu_full.py:emu-full tests/emu/test_run_emu_full.py:emu-full

robust: lwip-model uart-model emu-net

check: lwip-model uart-model
