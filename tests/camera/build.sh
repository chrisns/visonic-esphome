#!/bin/bash
# Build the camera end-to-end host program and the loopback guard. Compile only: nothing runs.
set -eu
cd "$(dirname "$0")"
here=$(pwd)
mkdir -p build
# ArduinoJson from ESPHome's own component cache, as tests/ha6b/build_host.sh takes it.
if [ ! -d build/deps/ArduinoJson ]; then
  zip=$(ls "$("$(dirname "$0")"/../../tools/idf_dir.sh)"/component_mirror/components/bblanchon/arduinojson/7.4.3/*.zip | head -1)
  mkdir -p build/deps/ArduinoJson
  unzip -q -o "$zip" -d build/deps/ArduinoJson
fi
/usr/bin/clang -dynamiclib -O1 -Wall -Werror -o build/loopback_only.dylib ../ha6b/loopback_only.c
mkdir -p ../esphome/build
sed -e "s|path: ../../components|path: ../../../components|" -e "s|deps: /nonexistent|deps: $here/build/deps|" \
  vcore-camera-host.yaml > ../esphome/build/vcore-camera-host.yaml
../esphome/esphome.sh compile build/vcore-camera-host.yaml > build/compile.log 2>&1 || {
  grep -E "error|Error" build/compile.log | head -40; tail -20 build/compile.log; exit 1; }
echo "built: tests/esphome/build/.esphome/build/vcore-camera-host/.pioenvs/vcore-camera-host/program"
