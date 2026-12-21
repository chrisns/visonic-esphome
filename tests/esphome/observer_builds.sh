#!/bin/bash
# Observer mode through the real builds: `mode: observer` must reach every translation
# unit of the core (as -DVCORE_OBSERVER=1, a compiler flag) on host and on esp32dev, and
# the result must hold no transmit function. The master builds are the control: they do.
# Compile only. Build the master configurations first (make host-build, make esp32).
set -u
cd "$(dirname "$0")"
llvm_nm="${LLVM:-$(dirname "$(command -v clang++)")}/llvm-nm"
xtensa_nm=${XTENSA_BIN:-$(ls -d "$("$(dirname "$0")"/../../tools/idf_dir.sh)"/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin 2>/dev/null | tail -1)}/xtensa-esp32-elf-nm
mkdir -p build
fail=0
# The functions that put bytes on the panel line: SerialPort::transmit and what implements it.
# (SelfTest::send_token is not one: in an observer build it is a stub that returns kRefused.)
transmits() { "$1" -C "$2" 2>/dev/null | grep -c -E '(SerialPort|UartSerial|TcpSerial)::transmit\(' || true; }
core_ticks() { "$1" -C "$2" 2>/dev/null | grep -c 'vcore::Core::tick(' || true; }

check() { # check <yaml> <binary> <nm> <observer|master>
  local yaml="$1" binary="$2" nm="$3" kind="$4"
  if [ "$kind" = observer ] && ! ./esphome.sh compile "$yaml" > "build/observer-$(basename "$yaml" .yaml).log" 2>&1; then
    echo "observer-builds: $yaml does not compile" >&2
    tail -20 "build/observer-$(basename "$yaml" .yaml).log" >&2
    fail=1
    return
  fi
  if [ ! -f "$binary" ]; then
    echo "observer-builds: $binary is missing" >&2
    fail=1
    return
  fi
  local count
  count=$(transmits "$nm" "$binary")
  printf '  %-28s %-8s transmit functions: %s, vcore::Core::tick: %s\n' "$yaml" "$kind" "$count" "$(core_ticks "$nm" "$binary")"
  if [ "$kind" = observer ] && [ "$count" -ne 0 ]; then
    echo "observer-builds: FAIL: an observer build contains a transmit function" >&2
    fail=1
  fi
  if [ "$kind" = master ] && [ "$count" -eq 0 ]; then
    echo "observer-builds: FAIL: the master build has no transmit function, so the check proves nothing" >&2
    fail=1
  fi
  [ "$(core_ticks "$nm" "$binary")" -ge 1 ] || { echo "observer-builds: FAIL: no core in $binary" >&2; fail=1; }
}

check vcore-host.yaml .esphome/build/vcore-host/.pioenvs/vcore-host/program "$llvm_nm" master
check vcore-host-observer.yaml .esphome/build/vcore-host-observer/.pioenvs/vcore-host-observer/program "$llvm_nm" observer
check vcore-esp32.yaml .esphome/build/vcore-esp32/build/firmware.elf "$xtensa_nm" master
check vcore-esp32-observer.yaml .esphome/build/vcore-esp32-observer/build/firmware.elf "$xtensa_nm" observer
[ "$fail" -eq 0 ] || exit 1
echo "observer-builds: the flag reaches the core on both platforms and removes every transmit function"
