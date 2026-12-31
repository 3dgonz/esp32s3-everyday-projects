#!/bin/sh
# Build the sketch and run the three emulator checks. Needs arduino-cli (ESP32 core 3.3.x), uv, and
# ESP32SIM / ESP32SIM_ROM_DIR set to an esp32sim build with --uart-tcp and --flash-file and its ROMs.
#   sh run.sh <series_seed0.npz from host/train_and_compare.py> <scratch dir>
set -e
here=$(cd "$(dirname "$0")" && pwd)
series=$1; work=$2
mkdir -p "$work"
arduino-cli compile --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi --build-path "$work/build" "$here/.."
img="$work/build/flash_model_update.ino"
py="uv run --no-project --with pyserial --with numpy --with torch python"

start_sim() {   # port, flash file, log
  "$ESP32SIM" --board none --boot rom --console uart0 --no-dump --flash-mb 16 --psram-mb 8 \
    --bootloader "$img.bootloader.bin" --ptable "$img.partitions.bin" --app "$img.bin" \
    --uart-tcp 127.0.0.1:$1 --realtime --max-seconds 3600 --flash-file "$2" > "$3" 2>&1 &
  echo $!
}

# 1. the whole series once, every test recording compared with the server
pid=$(start_sim 4556 "$work/flash1.bin" "$work/sim1.log"); sleep 3
(cd "$here/../host" && $py board.py socket://127.0.0.1:4556 "$series") | tee "$work/series.txt"
kill $pid

# 2. 15 rounds with 4 of the 6 installs interrupted by a restart at a random flash operation
pid=$(start_sim 4557 "$work/flash2.bin" "$work/sim2.log"); sleep 3
(cd "$here/../host" && $py board.py socket://127.0.0.1:4557 "$series" --chaos 4 --rounds 15 --tests 10 --seed 7) | tee "$work/chaos.txt"
kill $pid

# 3. interrupted installs followed by a power-off and a cold start from the saved flash
(cd "$here" && $py power_cut.py "$work/build" "$series" "$work/power" 10) | tee "$work/power.txt"
