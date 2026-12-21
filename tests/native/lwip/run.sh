#!/bin/bash
# The TCP client adapter's esp32 code (components/visonic/va_tcp.cpp built with USE_ESP32)
# against a model of lwIP (fake_lwip.h). No socket of this machine is opened: the model
# defines the socket calls for this one program.
#
#   1. Build the adapter with the model, the core and the driver, under AddressSanitizer and
#      UBSan, and run it.
#   2. THE CONTROL. Build the same against a copy of the adapter without the writability check
#      of 7207ab6 (a connect counted done as soon as getpeername answers, which lwIP does from
#      SYN_SENT). The run must fail. If it does not, the model does not show the bug the board
#      showed on 19 Dec 2026, and this script fails.
set -u
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
llvm="${LLVM:-$(dirname "$(command -v clang++)")}"
out="$root/tests/native/build/lwip"
core="$root/components/visonic_core"
adapter="$root/components/visonic"
gen="$root/tests/native/build/gen/full"
mkdir -p "$out/inc/esphome/components" "$out/mutant"
ln -sfn "$core" "$out/inc/esphome/components/visonic_core"
if [ ! -f "$gen/visonic_map_table.h" ]; then
  echo "lwip-model: $gen/visonic_map_table.h is missing. Run 'make test' first, or use 'make lwip-model'." >&2
  exit 2
fi
flags=(-std=gnu++20 -fno-exceptions -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
  -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$PWD/shim" -I"$PWD" -I"$out/inc" -I"$core" -I"$gen")

build() { # build <va_tcp.cpp> <its include dir> <binary>
  "$llvm/clang++" "${flags[@]}" -I"$2" driver.cpp fake_lwip.cpp "$1" "$core"/*.cpp "$gen/visonic_map_table.cpp" -o "$3"
}

fail=0
echo "== the TCP client adapter's esp32 code against the lwIP model"
if ! build "$adapter/va_tcp.cpp" "$adapter" "$out/driver" 2> "$out/build.log"; then
  echo "lwip-model: the build failed:" >&2
  head -40 "$out/build.log" >&2
  exit 1
fi
ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$out/driver" > "$out/out.txt" 2> "$out/err.txt"
status=$?
grep -v '^    log: ' "$out/out.txt" | sed 's/^/  /'
if [ "$status" -ne 0 ] || ! grep -q "lwip driver: .* PASS" "$out/out.txt"; then
  echo "lwip-model: FAIL (exit status $status)" >&2
  head -40 "$out/err.txt" >&2
  fail=1
fi

echo "== control: the adapter without the writability check of 7207ab6 (must fail)"
python3 -B - "$adapter/va_tcp.cpp" "$out/mutant/va_tcp.cpp" <<'PY' || exit 2
import sys
text = open(sys.argv[1]).read()
old = "if (can_write && ::getpeername("
if text.count(old) != 1:
    sys.exit("lwip-model: the writability check is not in va_tcp.cpp exactly once")
open(sys.argv[2], "w").write(text.replace(old, "if ((void) can_write, ::getpeername("))
PY
cp "$adapter/va_tcp.h" "$out/mutant/va_tcp.h"
if ! build "$out/mutant/va_tcp.cpp" "$out/mutant" "$out/driver-mutant" 2> "$out/build-mutant.log"; then
  echo "lwip-model: the control does not build:" >&2
  head -30 "$out/build-mutant.log" >&2
  exit 1
fi
"$out/driver-mutant" > "$out/out-mutant.txt" 2> "$out/err-mutant.txt"
status=$?
if [ "$status" -eq 1 ] && grep -q "FAIL \[connect_waits_for_the_syn_ack\]" "$out/out-mutant.txt"; then
  echo "  failed as it must: $(grep -c '^FAIL' "$out/out-mutant.txt") checks, the first: $(grep -m1 '^FAIL' "$out/out-mutant.txt" | cut -c1-110)"
else
  echo "lwip-model: FAIL: without the writability check the run still passed (exit status $status). The model proves nothing about it." >&2
  fail=1
fi
[ "$fail" -eq 0 ] || exit 1
echo "lwip-model: the adapter's esp32 code holds against lwIP's behaviour"
