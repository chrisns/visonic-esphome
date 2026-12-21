#!/bin/bash
# Build the cloud rig (rig.cpp says what it is): the core, the adapters' host sources and the
# rig, against the ESPHome stand-in headers of tests/native/tsan/shim. Loopback only at run time.
#   build.sh            -> tests/native/build/cloud_rig/rig
set -eu
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
llvm="${LLVM:-$(dirname "$(command -v clang++)")}"
out="$root/tests/native/build/cloud_rig"
core="$root/components/visonic_core"
adapter="$root/components/visonic"
gen="$root/tests/native/build/gen/full"
if [ ! -f "$gen/visonic_map_table.h" ]; then
  echo "cloud rig: $gen/visonic_map_table.h is missing. Run 'make test' first." >&2
  exit 2
fi
mkdir -p "$out/inc/esphome/components"
ln -sfn "$core" "$out/inc/esphome/components/visonic_core"
"$llvm/clang++" -std=gnu++20 -fno-exceptions -O1 -g -Wall -Wextra -Wno-unused-const-variable -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -I"$root/tests/native/tsan/shim" -I"$out/inc" -I"$core" -I"$gen" -I"$adapter" \
  rig.cpp "$adapter/va_tcp.cpp" "$adapter/va_https.cpp" "$adapter/va_serial_host.cpp" "$core"/*.cpp "$gen/visonic_map_table.cpp" \
  -o "$out/rig"
echo "cloud rig: built $out/rig"
