#!/bin/sh
# Build TinyPawn's USB firmware (the Goliath model) for an ESP32-S3 N16R8 with arduino-cli, no PlatformIO.
#   ./build.sh            fetch TinyPawn and the weights, build into ./out
#   ./build.sh flash PORT also write firmware + weights to the board on PORT (UART / COM port)
# TinyPawn is by Xavier Tardy, MIT licence: https://github.com/Xtardy/tinypawn (not included here).
set -e
cd "$(dirname "$0")"
COMMIT=48805562c546dafcfdeac531ac836dcde4059e12      # TinyPawn main, 21 Dec 2026 (the version we tested)
WEIGHTS_SHA=7e92022c73b86647407eebef59f2979704fb57ff8c02ad0a598997c37ce729dd   # goliath.bin, release v1
FQBN="esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,CDCOnBoot=cdc,UploadSpeed=460800"
FLAGS="-O2 -ffp-contract=off -DBOARD_HAS_PSRAM -DPAWN_S3_SIMD -DPAWN_D=192 -DPAWN_L=16 -DPAWN_H=6 -DPAWN_HID=384"

if [ ! -d tinypawn ]; then
  git clone -q https://github.com/Xtardy/tinypawn.git tinypawn
fi
git -C tinypawn checkout -q "$COMMIT"

if [ ! -f goliath.bin ]; then
  curl -fL -o goliath.bin https://github.com/Xtardy/tinypawn/releases/download/v1/goliath.bin
fi
echo "$WEIGHTS_SHA  goliath.bin" | shasum -a 256 -c -

# An Arduino sketch folder: the USB firmware's main.cpp, the engine and the 3 MB app + 7 MB blob partition table.
S=tinypawn_usb
rm -rf "$S" && mkdir "$S"
cp tinypawn/engine/*.c tinypawn/engine/*.h tinypawn/engine/dot22_s3.S "$S"/
cp tinypawn/firmware/usb/src/main.cpp "$S"/
cp tinypawn/firmware/esp32s3/partitions.csv "$S"/
echo "// TinyPawn USB UCI firmware (Goliath). The code is in main.cpp and the engine files." > "$S/$S.ino"

arduino-cli compile --fqbn "$FQBN" \
  --build-property "compiler.optimization_flags=-O2" \
  --build-property "compiler.c.extra_flags=$FLAGS" \
  --build-property "compiler.cpp.extra_flags=$FLAGS" \
  --build-property "compiler.S.extra_flags=$FLAGS" \
  --output-dir out "$S"

if [ "$1" = "flash" ]; then
  [ -n "$2" ] || { echo "usage: $0 flash PORT" >&2; exit 2; }
  arduino-cli upload --fqbn "$FQBN" --input-dir out -p "$2" "$S"
  # The weights go into the 'blob' partition. Uploading new firmware later leaves them alone.
  python3 -m esptool --chip esp32s3 --port "$2" --baud 460800 write_flash 0x310000 goliath.bin
fi
