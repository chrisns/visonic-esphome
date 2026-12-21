#!/bin/bash
# BUILD-LAYOUT PROOF (the Phase 1 exit criterion), as an experiment on real builds.
#
# Claims under test, for the host build and for esp32dev:
#   1. One source location. The core in each ESPHome build is a byte-for-byte copy of
#      components/visonic_core, brought in by AUTO_LOAD from components/visonic, and the
#      same core function (vcore::Core::tick) is in the native test binary, the host
#      program and the esp32 firmware.
#   2. Generated sources belong at the top of src/. With build_layout_probe on, codegen
#      writes a file there (visonic_generated.cpp) and a second one under
#      src/esphome/components/visonic/. This script compiles twice and records which file
#      is still there after each compile, and which one reached the link.
#
# Compile only. Nothing is uploaded or run on a device.
set -u
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
llvm_nm="${LLVM:-$(dirname "$(command -v clang++)")}/llvm-nm"
xtensa_nm=${XTENSA_BIN:-$(ls -d "$("$(dirname "$0")"/../../tools/idf_dir.sh)"/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin 2>/dev/null | tail -1)}/xtensa-esp32-elf-nm
mkdir -p build
fail=0
say() { printf '  %-58s %s\n' "$1" "$2"; }
expect() { # expect <what> <actual> <wanted>
  say "$1" "$2"
  if [ "$2" != "$3" ]; then
    echo "layout-proof: FAIL: '$1' is '$2', expected '$3'" >&2
    fail=1
  fi
}
present() { [ -f "$1" ] && echo present || echo gone; }
has_symbol() { # has_symbol <nm> <binary> <demangled symbol regex>
  if "$1" -C "$2" 2>/dev/null | grep -q -E "$3"; then echo linked; else echo absent; fi
}

check() { # check <yaml> <node> <binary relative to the build dir> <nm>
  local yaml="$1" node="$2" binary=".esphome/build/$2/$3" nm="$4"
  local src=".esphome/build/$node/src"
  local top="$src/visonic_generated.cpp"
  local swept="$src/esphome/components/visonic/visonic_swept_probe.cpp"
  echo "== $node"
  for round in 1 2; do
    if ! ./esphome.sh compile "$yaml" > "build/layout-$node-$round.log" 2>&1; then
      echo "layout-proof: compile $round of $yaml failed, see tests/esphome/build/layout-$node-$round.log" >&2
      fail=1
      return
    fi
    if grep -q "visonic layout probe: wrote .*exists now: True" "build/layout-$node-$round.log"; then
      say "compile $round: codegen wrote the file under src/esphome/" "yes"
    else
      echo "layout-proof: FAIL: compile $round did not report writing the probe" >&2
      fail=1
    fi
    expect "compile $round: src/visonic_generated.cpp" "$(present "$top")" present
    expect "compile $round: src/esphome/components/visonic/visonic_swept_probe.cpp" "$(present "$swept")" gone
  done
  expect "generated function at the top of src/ (link_proof)" "$(has_symbol "$nm" "$binary" 'visonic_generated::link_proof\(\)')" linked
  expect "generated function under src/esphome/ (swept_probe)" "$(has_symbol "$nm" "$binary" 'visonic_generated::swept_probe\(\)')" absent
  expect "core function vcore::Core::tick" "$(has_symbol "$nm" "$binary" 'vcore::Core::tick\(')" linked
  local differs=0
  for file in "$root"/components/visonic_core/*.cpp "$root"/components/visonic_core/*.h; do
    cmp -s "$file" "$src/esphome/components/visonic_core/$(basename "$file")" || differs=$((differs + 1))
  done
  expect "core files that differ from components/visonic_core" "$differs" 0
  expect "core files in the build that are not in the repo" \
    "$(ls "$src/esphome/components/visonic_core" | while read -r f; do [ -f "$root/components/visonic_core/$f" ] || echo "$f"; done | wc -l | tr -d ' ')" 0
}

check vcore-host.yaml vcore-host .pioenvs/vcore-host/program "$llvm_nm"
check vcore-esp32.yaml vcore-esp32 build/firmware.elf "$xtensa_nm"

echo "== native test binary"
native="$root/tests/native/build/san/suite"
if [ -x "$native" ]; then
  expect "core function vcore::Core::tick" "$(has_symbol "$llvm_nm" "$native" 'vcore::Core::tick\(')" linked
else
  echo "layout-proof: FAIL: $native is missing. Run 'make test' first." >&2
  fail=1
fi

echo "== esp32dev: what the skeleton pulled in"
sdk=.esphome/build/vcore-esp32/sdkconfig.vcore-esp32
elf=.esphome/build/vcore-esp32/build/firmware.elf
expect "CONFIG_MBEDTLS_DYNAMIC_BUFFER" "$(grep -c '^CONFIG_MBEDTLS_DYNAMIC_BUFFER=y' "$sdk")" 1
expect "CONFIG_UART_ISR_IN_IRAM" "$(grep -c '^CONFIG_UART_ISR_IN_IRAM=y' "$sdk")" 1
# Rule R22 of docs/design/yaml-schema.md: this build has the cloud role on, so curve P-256
# must be in its TLS. The real service refuses a client that offers P-384 alone.
expect "rule R22: cloud.enabled in the YAML of this build" "$(grep -c '^  cloud:' vcore-esp32.yaml)" 1
expect "rule R22: CONFIG_MBEDTLS_ECP_DP_SECP256R1_ENABLED" "$(grep -c '^CONFIG_MBEDTLS_ECP_DP_SECP256R1_ENABLED=y' "$sdk")" 1
expect "rule R22: the curve's own code (mbedtls_ecp_group_load)" "$(has_symbol "$xtensa_nm" "$elf" ' mbedtls_ecp_group_load$')" linked
# Rule R21: no core dump to flash. It would copy codes and pictures out of RAM.
expect "rule R21: CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y lines" "$(grep -c '^CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y' "$sdk")" 0
expect "rule R21: core dump writer (esp_core_dump_to_flash)" "$(has_symbol "$xtensa_nm" "$elf" ' esp_core_dump_to_flash$')" absent
expect "esp-tls call path (esp_tls_conn_new_sync)" "$(has_symbol "$xtensa_nm" "$elf" ' esp_tls_conn_new_sync$')" linked
expect "TLS handshake (mbedtls_ssl_handshake)" "$(has_symbol "$xtensa_nm" "$elf" ' mbedtls_ssl_handshake$')" linked
expect "dynamic buffer code (esp_mbedtls_add_rx_buffer)" "$(has_symbol "$xtensa_nm" "$elf" ' esp_mbedtls_add_rx_buffer$')" linked
expect "coroutine self-test (vcore::SelfTest::run)" "$(has_symbol "$xtensa_nm" "$elf" 'vcore::SelfTest::run\(')" linked

echo "== the build secrets are in no line of the compile output"
# The four full compiles above, host and esp32dev: the compiler saw visonic_secrets.cpp, and
# nothing it or ESPHome printed may hold a code of these builds, as text or as bytes.
# (make secrets-proof makes the same claim for code generation, with a second set of secrets.)
leaks=$(grep -l -i -E "(0x56, ?0x78|0x12, ?0x34|0x1A, ?0x2B, ?0x3C|['\"](5678|1234|1A2B3C)['\"]|_code:? *['\"]?(5678|1234)|panel_id:? *['\"]?1A2B3C)" build/layout-*.log || true)
expect "compile logs that hold a fixture code or the panel id" "$(echo "$leaks" | grep -c . || true)" 0
expect "compile logs searched" "$(ls build/layout-*.log | wc -l | tr -d ' ')" 4
expect "the search finds a code that is there" "$(printf 'const uint8_t USER_CODE[2] = {0x12, 0x34};\n' | grep -c -i -E '(0x56, ?0x78|0x12, ?0x34)')" 1

[ "$fail" -eq 0 ] || exit 1
echo "layout-proof: all claims hold"
