#!/bin/bash
# Build the 6b host program and the loopback guard. Compile only: nothing is run here.
set -eu
cd "$(dirname "$0")"
here=$(pwd)
mkdir -p build
./host_deps.sh
# esphome.sh closes every download route and turns the compiler cache off.
# The YAML is placed beside esphome.sh's own build files, with the dependency folder filled in.
mkdir -p ../esphome/build
sed -e "s|path: ../../components|path: ../../../components|" -e "s|deps: /nonexistent|deps: $here/build/deps|" \
  vcore-ha-host.yaml > ../esphome/build/vcore-ha-host.yaml
../esphome/esphome.sh compile build/vcore-ha-host.yaml > build/compile.log 2>&1 || {
  grep -E "error|Error" build/compile.log | head -40; tail -20 build/compile.log; exit 1; }
grep -E "visonic Home Assistant surface" build/compile.log | sed 's/^.*visonic Home/visonic Home/' || true
echo "built: tests/esphome/build/.esphome/build/vcore-ha-host/.pioenvs/vcore-ha-host/program"
