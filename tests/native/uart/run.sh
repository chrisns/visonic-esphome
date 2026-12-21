#!/bin/bash
# The panel UART adapter's esp32 code (components/visonic/va_serial_esp32.cpp built with
# USE_ESP32) against a model of the IDF UART driver (fake_uart.h), under AddressSanitizer and
# UBSan. Then a control: the same run against a copy of the adapter whose ring check is taken
# out must fail.
set -u
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
llvm="${LLVM:-$(dirname "$(command -v clang++)")}"
out="$root/tests/native/build/uart"
core="$root/components/visonic_core"
adapter="$root/components/visonic"
gen="$root/tests/native/build/gen/full"
mkdir -p "$out/inc/esphome/components" "$out/mutant"
ln -sfn "$core" "$out/inc/esphome/components/visonic_core"
if [ ! -f "$gen/visonic_map_table.h" ]; then
  echo "uart-model: $gen/visonic_map_table.h is missing. Run 'make test' first, or use 'make uart-model'." >&2
  exit 2
fi
flags=(-std=gnu++20 -fno-exceptions -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
  -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$PWD/shim" -I"$PWD" -I"$out/inc" -I"$core" -I"$gen")
build() { # build <va_serial_esp32.cpp> <its include dir> <binary>
  "$llvm/clang++" "${flags[@]}" -I"$2" driver.cpp fake_uart.cpp "$1" "$core"/*.cpp "$gen/visonic_map_table.cpp" -o "$3"
}
fail=0
echo "== the panel UART adapter's esp32 code against the UART driver model"
if ! build "$adapter/va_serial_esp32.cpp" "$adapter" "$out/driver" 2> "$out/build.log"; then
  echo "uart-model: the build failed:" >&2
  head -40 "$out/build.log" >&2
  exit 1
fi
ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$out/driver" > "$out/out.txt" 2> "$out/err.txt"
status=$?
grep -v '^    log: ' "$out/out.txt" | sed 's/^/  /'
if [ "$status" -ne 0 ] || ! grep -q "uart driver: .* PASS" "$out/out.txt"; then
  echo "uart-model: FAIL (exit status $status)" >&2
  head -40 "$out/err.txt" >&2
  fail=1
fi
echo "== control: the adapter without its receive ring check (must fail)"
python3 -B - "$adapter/va_serial_esp32.cpp" "$out/mutant/va_serial_esp32.cpp" <<'PY' || exit 2
import sys
text = open(sys.argv[1]).read()
old = "if (ring != 0 && waiting * 8 >= ring * 7) {"
if text.count(old) != 1:
    sys.exit("uart-model: the receive ring check is not in va_serial_esp32.cpp exactly once")
open(sys.argv[2], "w").write(text.replace(old, "if (false && ring != 0 && waiting * 8 >= ring * 7) {"))
PY
cp "$adapter/va_serial.h" "$out/mutant/va_serial.h"
if ! build "$out/mutant/va_serial_esp32.cpp" "$out/mutant" "$out/driver-mutant" 2> "$out/build-mutant.log"; then
  echo "uart-model: the control does not build:" >&2
  head -30 "$out/build-mutant.log" >&2
  exit 1
fi
"$out/driver-mutant" > "$out/out-mutant.txt" 2> "$out/err-mutant.txt"
status=$?
if [ "$status" -eq 1 ] && grep -q "FAIL \[a_ring_filling_up_is_said_before_bytes_are_lost\]" "$out/out-mutant.txt"; then
  echo "  failed as it must: $(grep -c '^FAIL' "$out/out-mutant.txt") checks, the first: $(grep -m1 '^FAIL' "$out/out-mutant.txt" | cut -c1-110)"
else
  echo "uart-model: FAIL: without the ring check the run still passed (exit status $status)." >&2
  fail=1
fi
[ "$fail" -eq 0 ] || exit 1
echo "uart-model: the adapter's esp32 code holds against the UART driver's behaviour"
