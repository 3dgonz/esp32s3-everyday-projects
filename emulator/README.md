# Test a sketch without a board

`sim.py` builds an Arduino sketch, runs the unmodified firmware on an emulated ESP32-S3 N16R8 and checks the result. The emulator is [esp32sim](https://github.com/mikroverk/esp32sim) (MIT), which is not stored here. Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-emulator-test-code-without-board/).

1. Unpack an esp32sim release (we used 0.4.0) and run `tools/fetch-rom-elfs.sh roms` inside it.
2. `export ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms`
3. From this folder:

```bash
python3 sim.py ../board_check --wifi --press 0@8 --expect READY --expect "button: 1"
python3 sim.py ../board_check --press 0@6 --get "/=Button presses: 1"
python3 sim.py too_big --psram disabled --expect READY   # crashes on purpose, and shows the line
```

`--wifi` starts a made-up access point with the name and password from the sketch's `secrets.h`, so the firmware needs no changes. Through it the sketch reaches the real internet. `python3 sim.py -h` lists the rest.

It is not a speed test: the emulator doesn't slow down for PSRAM or flash, so anything that uses them looks too fast. On our board `tiny_stories` writes 26.3 tokens a second; here it claims about 70.
