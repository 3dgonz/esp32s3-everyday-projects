# chess_engine: play chess against an ESP32-S3 (TinyPawn)

Helpers for [TinyPawn](https://github.com/Xtardy/tinypawn) by Xavier Tardy (MIT licence, not included
here), a searchless chess engine: a 6.2M-parameter transformer ("Goliath") that plays one move per
forward pass on an ESP32-S3 N16R8, with no search tree or opening book. Its USB firmware turns the board
into a UCI chess engine on its serial port (115200 baud, no Wi-Fi).

| File | What it does |
|---|---|
| `build.sh` | Fetches TinyPawn at the commit we tested and `goliath.bin` (release v1, SHA-256 checked), and builds the USB firmware with **arduino-cli** instead of PlatformIO. `./build.sh flash PORT` also uploads it and writes the weights to `0x310000`. |
| `play.py` | Play the board in a terminal: Unicode board, moves like `e2e4`, `undo`, `--black`. Works with a serial port or with the PC build of the engine (`"./uci_pc goliath.bin"`). Needs `pyserial` for a board. |
| `emulator/run_emulator.sh` | Runs the firmware and weights in the [esp32sim](https://github.com/mikroverk/esp32sim) emulator on 90 positions (a 60-ply game plus 30 positions from TinyPawn's `ref/test.fen`) and compares every answer with TinyPawn's PC engine. |

Needs an ESP32-S3 with **16 MB flash and 8 MB octal PSRAM** (N16R8): the 6.4 MB of weights are copied into PSRAM at start-up.

```sh
./build.sh                               # needs arduino-cli with the esp32 core 3.x
./build.sh flash /dev/cu.usbserial-XXXX  # COM5 on Windows
pip install pyserial
python3 play.py /dev/cu.usbserial-XXXX
```

Build settings: `PSRAM=opi,FlashSize=16M,CDCOnBoot=cdc`, TinyPawn's `partitions.csv` in the sketch folder
(3 MB app, 7 MB blob), and the author's flags `-O2 -ffp-contract=off -DPAWN_S3_SIMD -DPAWN_D=192 -DPAWN_L=16 -DPAWN_H=6 -DPAWN_HID=384`.

**Tested so far (1 January 2027):** built with ESP32 core 3.3.12 and run in esp32sim (build main-724394f)
as an N16R8. On all 90 test positions the emulated board gave exactly the same move, score, win estimate and legal-move count as TinyPawn's PC engine. **Not yet run on a physical board**, so we have no timing of our own; the
author gives about 3 s a move on an ESP32-S3. Emulator times are not board times.

Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-chess-engine-tinypawn/)
