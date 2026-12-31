#!/bin/sh
# Host only. Pass the application .bin, never a serial device.
set -eu
cd "$(dirname "$0")/../.."
d=test/x4pro_guard
tmp=$(mktemp -d)
trap 'rm -f "$tmp/check"; rmdir "$tmp"' EXIT
c++ -std=c++17 -O1 -DFREEINK_DEVICE_X4PRO=1 -I"$d" -Isrc -Isrc/network -Ilib/JsonParser \
  -Ifreeink-sdk/libs/network/JsonSax/include -Itest/reader_regressions/fakes \
  "$d"/check.cpp src/network/FirmwareBoardTag.cpp src/network/FirmwareFlasher.cpp \
  src/network/OtaUpdater.cpp lib/JsonParser/FirmwareManifestJsonParser.cpp lib/JsonParser/ReleaseJsonParser.cpp \
  freeink-sdk/libs/network/JsonSax/src/StreamingJsonParser.cpp -lcrypto -lz -o "$tmp/check"
"$tmp/check" "${1:-.pio/build/x4pro/firmware.bin}"
