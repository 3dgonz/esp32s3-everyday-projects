#!/bin/sh
# Run the TinyPawn USB firmware in esp32sim with the real weights and compare every answer with the PC build.
#   ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms ./run_emulator.sh
# Needs ../out (from ../build.sh) and ../goliath.bin. Takes about 5 minutes for 90 positions.
set -e
cd "$(dirname "$0")"
T=../tinypawn
cc -O2 -ffp-contract=off -DPAWN_D=192 -DPAWN_L=16 -DPAWN_H=6 -DPAWN_HID=384 -I$T/engine \
   $T/pc/uci_pc.c $T/engine/uci.c $T/engine/pawn_int8.c $T/engine/chess_pos.c -lm -o uci_pc
python3 make_positions.py ./uci_pc ../goliath.bin $T/ref/test.fen positions.txt
python3 run_pc.py ./uci_pc ../goliath.bin positions.txt > pc_results.txt

# 16 MB flash image: bootloader, partition table and app from the build, weights at 0x310000.
cp ../out/tinypawn_usb.ino.merged.bin flash.bin
dd if=../goliath.bin of=flash.bin bs=4096 seek=$((0x310000 / 4096)) conv=notrunc 2>/dev/null
python3 - <<'PY'
cmds = [l.strip() for l in open("positions.txt") if l.strip()]
with open("steps.txt", "w") as f:
    for i, c in enumerate(cmds):            # one position every 3 emulated seconds
        f.write(f"{3 + 3 * i:.1f} uart0 {c}\n{3.1 + 3 * i:.1f} uart0 go\n")
PY
N=$(wc -l < positions.txt)
"$ESP32SIM" --chip s3 --board none --boot rom --flash-image flash.bin --flash-mb 16 --psram-mb 8 \
  --console both --no-dump --script steps.txt --max-seconds $((3 * N + 8)) > emulator.log 2>&1 || true
python3 compare.py pc_results.txt emulator.log
