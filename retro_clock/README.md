# retro_clock

A retro desk clock for an ESP32-S3 and a 0.96" 128 × 64 I²C OLED: a VFD-style clock (the unlit
segments glow faintly, like an old vacuum-fluorescent display), today's weather from
[Open-Meteo](https://open-meteo.com/), a little pixel scene of hills and a bach that follows the
real weather and time of day, and a 25-minute focus timer. Fits the 3DGo retro TV case.

- **BOOT short press:** next page. **BOOT held 1 s:** start or stop the focus timer.
- Pages take turns (clock 30 s, weather 10 s, scene 15 s); after a press your page stays 2 minutes.
- Quiet hours (10 pm to 7 am by default): clock only, lowest brightness, RGB LED off.
- The picture moves by one pixel every minute, so the clock digits don't burn into the OLED.
- New Zealand time with daylight saving; weather every 15 minutes over HTTPS (Let's Encrypt roots in `root_ca.h`).

Idea from melihkoray's [Phosphor](https://github.com/melihkoray/phosphor) (GPL-3.0), a much bigger
desk gadget for the Waveshare ESP32-S3-Touch-LCD-3.49. No code was copied; this is our own, MIT licensed.

Write-up: <https://3dgo.co.nz/blog/esp32-s3-retro-desk-clock-oled-weather/>

## Wiring (the retro TV case)

| OLED | ESP32-S3 |
|---|---|
| GND | GND |
| VCC | 3V3 |
| SCL | GPIO21 |
| SDA | GPIO20 |

GPIO20 is also a data line of the board's native USB port, so power and program through the **COM** port.
Without the case you can use GPIO8/9 (`OLED_SDA 8`, `OLED_SCL 9` in `secrets.h`).

## Build

Copy `secrets.example.h` to `secrets.h` and fill it in. Libraries: **U8g2** and **ArduinoJson** 7.
We used arduino-cli with esp32 core 3.3.12:

```bash
arduino-cli compile --upload -p <port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB retro_clock
```

About 1.08 MB of flash and 52 KB of static RAM.

Serial (115200): `dump` prints the screen as hex, `page clock|weather|scene|focus` shows a page.

## Tests (emulator)

`host/test_all.py` builds test variants and runs them in [esp32sim](https://github.com/mikroverk/esp32sim)
with an emulated SH1106 OLED (so the test builds set `OLED_SH1106`) and WS2812 LED. It reads the screen back
with `dump`, decodes the big digits, and saves PNGs to `host/out/`.

```bash
export ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms MOCK_IP=<this computer's LAN IP>
uv run --with pillow --with websockets python host/test_all.py
```

- `live`: real NTP and Open-Meteo over TLS; weather matches a direct query, clock matches the computer.
- `dst`: daylight saving ends (2:59 → 2:00) and starts (1:59 → 3:00) on the screen.
- `quiet`: quiet hours end at 7:00, then the pages take turns; LED stays off.
- `focus`: 1-minute timer, countdown on screen, LED amber then blinking green, hold again to stop.
- `weather`: a mock server sends HTTP 500, a non-JSON page, missing fields, then ten forecasts (every icon and
  scene, day and night), then stops, so the page shows "old".

**Emulator only, not yet on a board or with a real OLED.** The emulator has an SH1106, not an SSD1306, so the
SSD1306 build (the default) has only been compiled.
