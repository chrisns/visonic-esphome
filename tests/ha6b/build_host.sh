#!/bin/bash
# Build the 6b host program and the loopback guard. Compile only: nothing is run here.
set -eu
cd "$(dirname "$0")"
here=$(pwd)
mkdir -p build
# ArduinoJson from ESPHome's own component cache: the json component needs it and the host
# build may download nothing.
# Unpacked into a scratch folder and moved into place only when whole: an empty or half
# folder left by a failed run would pass the check below and break every later build
# ("Library bblanchon__ArduinoJson has no sources").
if [ ! -f build/deps/ArduinoJson/ArduinoJson.h ]; then
  rm -rf build/deps/ArduinoJson build/deps/.ArduinoJson.new
  zip=$(ls "$("$here"/../../tools/idf_dir.sh)"/component_mirror/components/bblanchon/arduinojson/7.4.3/*.zip | head -1)
  [ -n "$zip" ] || { echo "build_host.sh: ArduinoJson 7.4.3 is not in ESPHome's component cache" >&2; exit 1; }
  mkdir -p build/deps/.ArduinoJson.new
  unzip -q -o "$zip" -d build/deps/.ArduinoJson.new
  mv build/deps/.ArduinoJson.new build/deps/ArduinoJson
fi
/usr/bin/clang -dynamiclib -O1 -Wall -Werror -o build/loopback_only.dylib loopback_only.c
# esphome.sh closes every download route and turns the compiler cache off.
# The YAML is placed beside esphome.sh's own build files, with the dependency folder filled in.
mkdir -p ../esphome/build
sed -e "s|path: ../../components|path: ../../../components|" -e "s|deps: /nonexistent|deps: $here/build/deps|" \
  vcore-ha-host.yaml > ../esphome/build/vcore-ha-host.yaml
../esphome/esphome.sh compile build/vcore-ha-host.yaml > build/compile.log 2>&1 || {
  grep -E "error|Error" build/compile.log | head -40; tail -20 build/compile.log; exit 1; }
grep -E "visonic Home Assistant surface" build/compile.log | sed 's/^.*visonic Home/visonic Home/' || true
echo "built: tests/esphome/build/.esphome/build/vcore-ha-host/.pioenvs/vcore-ha-host/program"
