# print_light: a 3D printer status light

The ESP32-S3's onboard RGB LED shows what your 3D printers are doing, read straight from the printers on your own network (no cloud, no account):

| LED | Means |
|---|---|
| red, fast blink | a print failed (until you press BOOT) |
| amber blink | a printer is paused |
| purple double blink | a printer refused its access code / API key |
| steady blue | a print finished (until you press BOOT) |
| green breathing | printing; once a second in the last 10 minutes |
| off | idle, or switched off |

Up to four printers: **Bambu Lab** (local MQTT over TLS with the LAN access code) and **Klipper / Moonraker** (Creality K2, Voron, Sovol, Elegoo Neptune 4 ...; any printer where port 7125 answers). 9 pm to 7 am everything but red is dimmed to an eighth. A page at `http://<board>/` lists every printer with progress, time left, layer and temperatures; `/api` is the same as JSON. Read-only: it only sends status requests.

Write-up: [3dgo.co.nz/blog/esp32-s3-3d-printer-status-light-bambu-klipper](https://3dgo.co.nz/blog/esp32-s3-3d-printer-status-light-bambu-klipper/)

## Build

- Board: ESP32-S3 with a WS2812 on GPIO48 (YD-ESP32-23 / ESP32-S3-DevKitC-1). Arduino ESP32 core 3.x.
- Libraries: PubSubClient 2.8, ArduinoJson 7.
- Copy `secrets.example.h` to `secrets.h` (gitignored) and list your Wi-Fi and printers.

```sh
arduino-cli compile --upload -p <port> --fqbn esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB print_light
```

## Files

- `print_light.ino`: Wi-Fi, the Bambu and Moonraker connections, the page, the LED task.
- `printer_state.h`: state mapping, report parsing, which printer gets the LED, colours. No Arduino calls.
- `host/run_tests.sh`: desktop tests of `printer_state.h` on real saved replies (`host/samples/`: a trimmed P1P report, a Creality K2 printing, a K2 Pro finished).
- `host/emu_test.py` + `host/mock_printers.py`: runs the firmware in the [esp32sim](https://github.com/mikroverk/esp32sim) emulator against a mock Bambu broker (TLS, partial reports like a P1P) and a mock Moonraker, and checks the page and the LED through every state. The test builds start the clock at a fixed time (`TEST_START_EPOCH`) to check the night dimming.

## Status

Run in the emulator against our real Bambu Lab P1P and two Creality K2 printers while printing, and through every state with the mocks (2 January 2027). **Not yet run on a physical board**, so the LED colours were read from the emulator. Not tried: Bambu printers with an AMS, X1 / A1 / H2, Moonraker with an API key.

Idea from [Open Deck](https://github.com/mateomodar/Open-Deck) by mateomodar (a 7" ESP32-S3 printer dashboard; PolyForm Noncommercial, none of its code is used here). Bambu fields from [OpenBambuAPI](https://github.com/Doridian/OpenBambuAPI).
