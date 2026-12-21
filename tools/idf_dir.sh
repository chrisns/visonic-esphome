#!/bin/sh
# Print the directory where ESPHome keeps its ESP-IDF frameworks and toolchains:
# $ESPHOME_ESP_IDF_PREFIX when set, else ESPHome's per-user cache for this OS.
# The build scripts find the xtensa and riscv32 compilers and the component mirror under it.
if [ -n "${ESPHOME_ESP_IDF_PREFIX:-}" ]; then
  echo "$ESPHOME_ESP_IDF_PREFIX"
elif [ "$(uname -s)" = Darwin ]; then
  echo "$HOME/Library/Caches/esphome/idf"
else
  echo "${XDG_CACHE_HOME:-$HOME/.cache}/esphome/idf"
fi
