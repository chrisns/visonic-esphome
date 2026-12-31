#!/bin/bash
# What the host builds of the real component need beside ESPHome: ArduinoJson, and the loopback guard node.py loads.
set -eu
cd "$(dirname "$0")"
here=$(pwd)
mkdir -p build
# ArduinoJson from ESPHome's own component cache: the json component needs it and the host
# build may download nothing. A machine with a cold cache (CI, VCORE_ALLOW_FETCH=1) fetches the
# same file from Espressif's registry, by checksum.
# Unpacked into a scratch folder and moved into place only when whole: an empty or half
# folder left by a failed run would pass the check below and break every later build
# ("Library bblanchon__ArduinoJson has no sources").
if [ ! -f build/deps/ArduinoJson/ArduinoJson.h ]; then
  rm -rf build/deps/ArduinoJson build/deps/.ArduinoJson.new
  mkdir -p build/deps/.ArduinoJson.new
  part=components/bblanchon/arduinojson/7.4.3/bblanchon__arduinojson-v7.4.3.zip
  zip="$("$here"/../../tools/idf_dir.sh)/component_mirror/$part"
  if [ ! -f "$zip" ] && [ "${VCORE_ALLOW_FETCH:-0}" = 1 ]; then
    zip=build/deps/arduinojson.zip
    curl -fsSL --retry 3 -o "$zip" "https://components-file.espressif.com/$part"
  fi
  [ -f "$zip" ] || { echo "host_deps.sh: ArduinoJson 7.4.3 is not in ESPHome's component cache" >&2; exit 1; }
  echo "76bcec050add645b4947a72ef68bbdca6f1774ea4cb8bf86fef7418d730bc35e  $zip" | shasum -a 256 -c - > /dev/null
  unzip -q -o "$zip" -d build/deps/.ArduinoJson.new
  mv build/deps/.ArduinoJson.new build/deps/ArduinoJson
fi
/usr/bin/clang -dynamiclib -O1 -Wall -Werror -o build/loopback_only.dylib loopback_only.c
