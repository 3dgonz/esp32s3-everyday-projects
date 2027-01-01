#!/bin/sh
# Emulator test of the sketch against the desktop build. Needs arduino-cli (ESP32 core 3.3.x),
# ESP32SIM (an esp32sim build with --mic-wav, --script, --flash-file) and its ROMs
# (ESP32SIM_ROM_DIR), plus make_model.py's and make_streams.py's output in $1.
#   sh run.sh <dir with model.bin, stream2.wav/.pcm, stream3.wav> <scratch dir>
set -e
here=$(cd "$(dirname "$0")" && pwd); data=$1; work=$2
mkdir -p "$work"; rm -f "$work/flash.bin"
arduino-cli compile --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi --build-path "$work/build" "$here/.."
img="$work/build/machine_sound_monitor.ino"
cc -O2 -ffp-contract=off -o "$work/msm_host" "$here/../host/msm_host.c"
sim() {  # wav, seconds, log, [script]
  "$ESP32SIM" --board none --boot rom --console uart0 --no-dump --flash-mb 16 --psram-mb 8 \
    --bootloader "$img.bootloader.bin" --ptable "$img.partitions.bin" --app "$img.bin" \
    --flash-file "$work/flash.bin" --mic-wav "0:$1" --max-seconds "$2" ${4:+--script "$4"} > "$3" 2>&1
}
# Run 1: fresh board. Learn, check, watch 20 test clips, 20 s of silence, BOOT at 299.6 s, relearn, faults.
printf '299.6 press 0 200\n' > "$work/boot.script"
sim "$data/stream2.wav" 385 "$work/run1.log" "$work/boot.script"
relearn=$(awk '/^W /{w=$2} /^Learning/{if (n++) {print w; exit}}' "$work/run1.log")
echo "BOOT took effect after window $relearn"
grep '^W ' "$work/run1.log" | awk '{print $1,$2,$3,$4,$5,$6}' | head -380 > "$work/run1_board.txt"
"$work/msm_host" run "$data/model.bin" "$data/stream2.pcm" 1.5 0 "$relearn" > "$work/run1_host.txt"
if cmp -s "$work/run1_board.txt" "$work/run1_host.txt"; then echo "run 1: all 380 windows identical to the desktop build"; else echo "run 1: DIFFERENT"; diff "$work/run1_board.txt" "$work/run1_host.txt" | head; fi
# Run 2: reboot with the saved profile, 2 normal then 2 faulty clips.
sim "$data/stream3.wav" 42 "$work/run2.log"
grep -E 'Saved profile|Learning' "$work/run2.log"
