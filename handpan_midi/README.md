# handpan_midi

A handpan-style drum you play with your hands: six piezo discs under six pads, an ESP32-S3 that reads how hard each pad was hit, and USB MIDI out of the board's native USB port. Plug it into GarageBand, Logic, Ableton, a phone or tablet with a USB-C MIDI app, or any synth that takes class-compliant USB MIDI, and pick a handpan or steel-drum sound.

Write-up: <https://3dgo.co.nz/blog/esp32-s3-diy-handpan-usb-midi-piezo/>

Reproduces the ESP32 path of **DIY e-HandPan** by Benoît Collin, Dominique Fourer and Eric Genotelle, *HardwareX* 29 (2027) e00871, [doi:10.1016/j.ohx.2026.e00871](https://doi.org/10.1016/j.ohx.2026.e00871), [arXiv:2608.10185](https://arxiv.org/abs/2608.10185). Their hardware, firmware and samples are on Zenodo ([10.5281/zenodo.21903068](https://doi.org/10.5281/zenodo.21903068); firmware MIT, hardware CERN-OHL-P-2.0, samples CC BY 4.0). This folder is our own, smaller code; the strike detection in `pad_detect.h` follows their `device.cpp`.

## Differences from the paper

| | Paper (ESP32 build) | Here |
|---|---|---|
| Pads | 14, through a CD4067 multiplexer into one ADC pin | 6, straight onto GPIO4..9 (ADC1), no multiplexer |
| Sound | Handpan samples mixed on the board, I2S to a UDA1334A DAC, plus USB MIDI | USB MIDI only; the computer or tablet makes the sound |
| Learning aid | 14 red/green LEDs on 74HC595s, MIDI files uploaded over Wi-Fi | The board's one RGB LED: a note sent *to* the board lights it in that pad's colour until you hit the pad |
| Settings | Web page over the board's own Wi-Fi | Serial commands, saved in flash; no Wi-Fi |
| Crosstalk | Thresholds only | Optional guard (ours): a hit under a third of another pad's, starting within 20 ms, is dropped |
| Third pad at once | Oldest followed pad is sent at once with velocity 20 | Same, but it keeps the reading that triggered it |

With the guard off and `paperExact` on, `pad_detect.h` gives the same notes and velocities as a port of the paper's scan code in 200 of 200 random test sessions (see below).

## Wiring, per pad

From the paper's conditioning circuit (ESP32 values):

```
piezo +  ──►|── 1N4148 ──┬── R1 1 MΩ ──┬── GPIOx (ADC)
                         │             │
                     16 V Zener     R2 200 kΩ
                    (cathode up)       │
piezo −  ────────────────┴─────────────┴── GND
```

The Zener clamps the node at about 16 V; the divider brings that to about 2.7 V at the pin, inside the ESP32-S3's 0–3.1 V range at 11 dB attenuation. The paper's authors note the clamp did not hold the Arduino version under its 5 V limit on every hit, and they never measured the ESP32 divider; we haven't either. If you want more margin, add a 3.3 V Zener from the GPIO to GND.

| Pad | GPIO | Note | Guide colour |
|---|---|---|---|
| 0 | 4 | Bb3 (58) | red |
| 1 | 5 | Db4 (61) | orange |
| 2 | 6 | Eb4 (63) | yellow |
| 3 | 7 | Gb4 (66) | green |
| 4 | 8 | Ab4 (68) | blue |
| 5 | 9 | Bb4 (70) | purple |

Change notes, pins and colours in the `PADS[]` table at the top of the sketch. Up to 8 pads; keep to GPIO1..10 (ADC1) so Wi-Fi can't block the readings in a later version.

## Build

Arduino-ESP32 core 3.3.x, board **ESP32S3 Dev Module**, **USB Mode: USB-OTG (TinyUSB)**, **USB CDC On Boot: Disabled**:

```bash
arduino-cli compile --upload -p <COM-port> \
  --fqbn esp32:esp32:esp32s3:USBMode=default,CDCOnBoot=default,FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB \
  handpan_midi
```

Upload and use the serial monitor through the port marked **COM**; the port marked **USB** becomes the MIDI device "3DGo Handpan". No libraries to install, no `secrets.h`.

## Serial commands (COM port, 115200)

| Command | What it does |
|---|---|
| `show` | Settings, hit counts, USB state, MIDI messages sent |
| `raw` | Loudest reading per pad every 100 ms, for setting thresholds |
| `t <pad> <n>` | Threshold for a pad, 0..4095 (default 400) |
| `lo <n>` / `hi <n>` | Readings that map to velocity 20 and 127 (defaults 400 / 2000) |
| `x 0` / `x 1` | Crosstalk guard off / on |
| `test` | Sends every note once, soft to loud, to check the MIDI side |

Set each threshold just above the highest `raw` value you see when you hit the *other* pads hard.

## Tests

`host/test_detect.cpp` runs the detector against made-up piezo signals (our model, not measurements) at three assumed `analogRead()` times, and against a port of the paper's `loopScanPiezzo()` code:

```bash
c++ -std=c++17 -O2 -I. host/test_detect.cpp -o test_detect && ./test_detect
```

Our run is in `host/results.txt`: 91 checks pass. With the paper's code timing its 100 ms bounce guard in microseconds like ours, notes and velocities match in 200 of 200 sessions (about 5,750 notes); with its published millisecond clock, 160–170 of 200 match, the rest differing where a pad re-arms up to 1 ms sooner.

`emulator/run_emu.py` runs the compiled firmware, unchanged, in [esp32sim](https://github.com/mikroverk/esp32sim) and feeds the same kind of waveforms into GPIO4..9. Our run (`emulator/results.txt`): 7 notes from 10 strikes as intended, velocities rising with strike strength, the rebound and the table knock ignored, the 15 % leak dropped. The emulator doesn't model ADC timing, so its latencies aren't the board's. Its virtual USB host couldn't enumerate Arduino's TinyUSB device (not even a five-line USB MIDI sketch), so **USB MIDI is untested**.

**Not run on a board yet**, and not tried with real piezo discs; thresholds, the velocity range and the crosstalk guard will need setting on a real build.
