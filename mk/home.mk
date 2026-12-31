
# Apple Home and the board's own page (30 Dec 2026): components/visonic_home, and va_home.cpp
# which joins it to the alarm. A HomeKit controller (aiohomekit) plays the phone. 127.0.0.1 only.
#
#   make home-san        the server on a made-up home, under ASan and UBSan: pairing, tampered and
#                        replayed requests, the page's sign-in, the camera stream decoded by FFmpeg.
#                        And the cryptography against other implementations. About a minute
#   make home-component  the real component as a host program with the fake panel
#   make emu-home        the real image on the emulated ESP32 with the strict mock panel, about 25 minutes
#
# HOME_PY names a Python with tests/home/requirements.txt. FFmpeg has to be installed.

HOMET := tests/home
HOME_PY ?= python3

.PHONY: home-san home-host home-component emu-home-build emu-home

home-san:
	LLVM="$(LLVM)" $(HOMET)/build.sh native
	@$(HOME_PY) -c "import aiohomekit" || { echo "home-san: HOME_PY=$(HOME_PY) has no aiohomekit (tests/home/requirements.txt)" >&2; exit 1; }
	@cd $(HOMET) && pids=; for t in crypto:crypto.so hap:fake_home web:fake_home camera:fake_home; do \
	  $(HOME_PY) -B test_$${t%%:*}.py build/$${t#*:} > build/$${t%%:*}.txt 2>&1 & pids="$$pids $$!:$${t%%:*}"; done; \
	bad=0; for p in $$pids; do wait $${p%%:*} && { grep 'decoder:' build/$${p#*:}.txt; tail -1 build/$${p#*:}.txt; } || { bad=1; tail -40 build/$${p#*:}.txt >&2; }; done; exit $$bad

home-host:
	$(HOMET)/build.sh host

home-component: home-host
	$(HOME_PY) -B $(HOMET)/test_component.py

emu-home-build:
	$(ET)/esphome.sh compile vcore-emu-home.yaml

emu-home: emu-home-build
	$(HOME_PY) -B tests/emu/run_emu_home.py --seconds 2700
	$(PYRUN) tests/logscan/scan.py tests/emu/build-home/uart0.log

check: home-san home-component emu-home

INVENTORY += $(HOMET):home-san $(HOMET)/test_component.py:home-component tests/emu/run_emu_home.py:emu-home
