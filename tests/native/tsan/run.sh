#!/bin/bash
# The HTTPS worker hand-off under ThreadSanitizer (see driver.cpp for what runs).
#
#   1. Build the real adapter source (components/visonic/va_https.cpp) with the core and the
#      driver, -fsanitize=thread, and run it. It must pass and ThreadSanitizer must be silent.
#   2. THE CONTROL. Build the same against a copy of the adapter in which the loop thread
#      takes the worker's "done" flag without the mutex. ThreadSanitizer must report a data
#      race. If it does not, step 1 proves nothing and this script fails.
#   3. THE SECOND CONTROL, on the bytes and not on a flag. A copy of the adapter in which
#      the next job's reply goes into the buffer the last completion still reads. It must
#      be reported as a race between the worker's recv and the completion's read.
#
# What this run does NOT cover: the ESP32 half of the worker (the FreeRTOS queues, the
# static task, esp-tls). That code is compiled for esp32dev and has never executed
# anywhere. tests/native/README.md says so in full.
#
# Loopback sockets only, inside this process. Nothing is left running.
#   run.sh            400 jobs
#   JOBS=2000 run.sh  a longer run
set -u
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
llvm="${LLVM:-$(dirname "$(command -v clang++)")}"
# VT_BUILD names another build directory than the usual one.
build="${VT_BUILD:-$root/tests/native/build}"
case "$build" in /*) ;; *) build="$root/$build" ;; esac
out="$build/tsan"
core="$root/components/visonic_core"
adapter="$root/components/visonic"
gen="$build/gen/full"
# ThreadSanitizer on macOS ignores, unless told otherwise, every access made inside a
# library call it intercepts (send, recv, memcmp, memcpy). The request and the reply cross
# the threads in exactly those calls, so with the default the two buffers this run is
# about were not watched at all (review finding 5). The option turns that off.
watch="ignore_interceptors_accesses=0"
jobs="${JOBS:-400}"
mkdir -p "$out/inc/esphome/components" "$out/mutant" "$out/mutant2"
# The adapter includes the core as "esphome/components/visonic_core/...", as it does in an
# ESPHome build tree. A link in the build directory gives it that path.
ln -sfn "$core" "$out/inc/esphome/components/visonic_core"
if [ ! -f "$gen/visonic_map_table.h" ]; then
  echo "tsan: $gen/visonic_map_table.h is missing. Run 'make test' first, or use 'make tsan'." >&2
  exit 2
fi
flags=(-std=gnu++20 -fno-exceptions -O1 -g -fsanitize=thread -fno-omit-frame-pointer -Wall -Wextra
  -I"$PWD/shim" -I"$out/inc" -I"$core" -I"$gen")

build() { # build <va_https.cpp> <its include dir> <binary>
  "$llvm/clang++" "${flags[@]}" -I"$2" driver.cpp "$1" "$core"/*.cpp "$gen/visonic_map_table.cpp" -o "$3"
}

fail=0
echo "== ThreadSanitizer: the worker hand-off, $jobs jobs"
if ! build "$adapter/va_https.cpp" "$adapter" "$out/driver" 2> "$out/build.log"; then
  echo "tsan: the build failed:" >&2
  head -30 "$out/build.log" >&2
  exit 1
fi
TSAN_OPTIONS="halt_on_error=1 abort_on_error=0 exitcode=66 second_deadlock_stack=1 $watch" "$out/driver" "$jobs" > "$out/out.txt" 2> "$out/tsan.txt"
status=$?
sed 's/^/  /' "$out/out.txt"
if [ "$status" -ne 0 ] || ! grep -q "tsan driver: PASS" "$out/out.txt" || grep -q "ThreadSanitizer" "$out/tsan.txt"; then
  echo "tsan: FAIL (exit status $status). ThreadSanitizer said:" >&2
  head -60 "$out/tsan.txt" >&2
  fail=1
fi

echo "== control: the same run with one lock taken out of the adapter (must be reported)"
# The loop thread's side of the hand-over, without its lock_guard. One exact place.
python3 -B - "$adapter/va_https.cpp" "$out/mutant/va_https.cpp" <<'PY' || exit 2
import sys
text = open(sys.argv[1]).read()
old = """  std::lock_guard<std::mutex> lock(this->mutex_);
  if (!this->have_done_)
    return false;
  this->have_done_ = false;
  return true;"""
if text.count(old) != 1:
    sys.exit("tsan: the place to take the lock out of is not in va_https.cpp exactly once")
open(sys.argv[2], "w").write(text.replace(old, old.split("\n", 1)[1]))
PY
cp "$adapter/va_https.h" "$out/mutant/va_https.h"
if ! build "$out/mutant/va_https.cpp" "$out/mutant" "$out/driver-mutant" 2> "$out/build-mutant.log"; then
  echo "tsan: the control does not build:" >&2
  head -30 "$out/build-mutant.log" >&2
  exit 1
fi
TSAN_OPTIONS="halt_on_error=1 abort_on_error=0 exitcode=66 $watch" "$out/driver-mutant" "$jobs" > "$out/out-mutant.txt" 2> "$out/tsan-mutant.txt"
status=$?
if [ "$status" -eq 66 ] && grep -q "WARNING: ThreadSanitizer: data race" "$out/tsan-mutant.txt" &&
  grep -q "take_done_" "$out/tsan-mutant.txt"; then
  echo "  reported as it must be: $(grep -m1 'WARNING: ThreadSanitizer' "$out/tsan-mutant.txt" | sed 's/ (pid=[0-9]*)//')"
  echo "  $(grep -m1 'take_done_' "$out/tsan-mutant.txt" | sed 's/^ *//; s/ (driver-mutant.*//')"
else
  echo "tsan: FAIL: the control was not reported (exit status $status). The run above proves nothing." >&2
  head -20 "$out/tsan-mutant.txt" >&2
  fail=1
fi
echo "== control: the same run with the reply buffers made one (must be reported, on the bytes)"
# Review finding 2 as it was: the worker receives the next job's reply into the buffer
# that the completion of the last job is still reading. One exact place: the line that
# points the worker at the other buffer.
python3 -B - "$adapter/va_https.cpp" "$out/mutant2/va_https.cpp" <<'PY' || exit 2
import sys
text = open(sys.argv[1]).read()
old = "  this->fill_ ^= 1;  // the next job writes into the other buffer\n"
if text.count(old) != 1:
    sys.exit("tsan: the line that switches the reply buffer is not in va_https.cpp exactly once")
open(sys.argv[2], "w").write(text.replace(old, ""))
PY
cp "$adapter/va_https.h" "$out/mutant2/va_https.h"
if ! build "$out/mutant2/va_https.cpp" "$out/mutant2" "$out/driver-mutant2" 2> "$out/build-mutant2.log"; then
  echo "tsan: the second control does not build:" >&2
  head -30 "$out/build-mutant2.log" >&2
  exit 1
fi
TSAN_OPTIONS="halt_on_error=1 abort_on_error=0 exitcode=66 $watch" "$out/driver-mutant2" "$jobs" > "$out/out-mutant2.txt" 2> "$out/tsan-mutant2.txt"
status=$?
if [ "$status" -eq 66 ] && grep -q "WARNING: ThreadSanitizer: data race" "$out/tsan-mutant2.txt" &&
  grep -q "transport_" "$out/tsan-mutant2.txt" && grep -q "chain_and_hold" "$out/tsan-mutant2.txt"; then
  echo "  reported as it must be: $(grep -m1 'SUMMARY: ThreadSanitizer' "$out/tsan-mutant2.txt" | sed 's/^SUMMARY: //')"
else
  echo "tsan: FAIL: one reply buffer for two jobs was not reported (exit status $status). The buffers are not being watched." >&2
  head -20 "$out/tsan-mutant2.txt" >&2
  fail=1
fi
# And without the option that makes ThreadSanitizer look inside library calls, the same
# fault goes unseen: that is what the option is for, shown and not assumed.
TSAN_OPTIONS="halt_on_error=1 abort_on_error=0 exitcode=66" "$out/driver-mutant2" "$jobs" > "$out/out-mutant2-blind.txt" 2> "$out/tsan-mutant2-blind.txt"
if grep -q "WARNING: ThreadSanitizer: data race" "$out/tsan-mutant2-blind.txt"; then
  echo "  (this ThreadSanitizer reports it with its default options as well)"
else
  echo "  with the default options the same fault is NOT reported by ThreadSanitizer: $(grep -c 'FAIL ' "$out/out-mutant2-blind.txt") check(s) of the driver noticed the changed bytes"
fi
[ "$fail" -eq 0 ] || exit 1
echo "tsan: the hand-off is clean with the buffers watched; a missing lock is found, and so is a reply buffer shared by two jobs"
