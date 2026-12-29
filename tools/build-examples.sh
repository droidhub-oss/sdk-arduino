#!/bin/sh
# Compiles every example for the boards the library supports.
#   tools/build-examples.sh [board ...]
set -e
cd "$(dirname "$0")/.."
PLATFORM="https://github.com/pioarduino/platform-espressif32/releases/download/stable/platform-espressif32.zip"
BOARDS="${*:-seeed_xiao_esp32c6 esp32dev esp32-s3-devkitc-1 seeed_xiao_esp32c3}"
for example in examples/*/; do
  for board in $BOARDS; do
    echo "== $(basename "$example") on $board"
    pio ci "$example" --lib . --board "$board" \
      --project-option "platform=$PLATFORM" \
      --project-option "framework=arduino" \
      --project-option "lib_deps=bblanchon/ArduinoJson@^7.4.2
links2004/WebSockets@^2.4.1" \
      --project-option "board_build.partitions=min_spiffs.csv" \
      --project-option "build_unflags=-std=gnu++11" \
      --project-option "build_flags=-std=gnu++17 -Wall" 2>&1 | grep -E "error|warning: .*(droidhub|DroidHub)|RAM:|Flash:|SUCCESS|FAILED" || true
  done
done
