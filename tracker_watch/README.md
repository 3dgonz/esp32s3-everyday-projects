# tracker_watch

An ESP32-S3 that lives in your car (or bag) and flashes red when an item tracker that isn't near its owner keeps turning up wherever you go: an AirTag or other Find My tracker, a Samsung SmartTag, a Tile, a Google Find Hub tag, or anything using the joint Apple–Google DULT format.

The follow rule is the one from AirGuard, the open-source Android app from TU Darmstadt (Heinrich, Bittner and Hollick, *AirGuard – Protecting Android Users From Stalking Attacks By Apple Find My Devices*, ACM WiSec 2022, [arXiv:2202.11813](https://arxiv.org/abs/2202.11813)), **3 or more sightings over 30 or more minutes at 3 or more places**. The 3 sightings and 30 minutes are the paper's; the place counts (4 for Tile) and the 150 minutes for offline iPhones and Macs are the current app's "medium" setting. The app uses GPS locations. This board has no GPS, so a "place" is the set of Wi-Fi networks it can see.

Listen-only: it never connects to a tracker or transmits anything to one.

Write-up: [3dgo.co.nz/blog/esp32-s3-airtag-tracker-detector-car](https://3dgo.co.nz/blog/esp32-s3-airtag-tracker-detector-car/)

## Files

| File | What it is |
|---|---|
| `tracker_watch.ino` | BLE scanning, Wi-Fi places, LED, BOOT button, web page, saving to flash, serial commands |
| `tracker_logic.h` | Advertisement parser, Wi-Fi place matching and the follow rule. No Arduino calls |
| `scenarios.h` | 26 scripted cases (car, bag, neighbour's tag, passing traffic, each tracker type, malformed packets) used by the desktop test and the board's `selftest` |
| `host/test_logic.cpp` | Runs the scripted cases on a desktop |

## Build

ESP32 Arduino core 3.3.x, no extra libraries (BLE and FFat come with the core). Board **ESP32S3 Dev Module**, PSRAM OPI, Flash 16MB, Partition "16M Flash (3MB APP/9.9MB FATFS)".

Optional `secrets.h` in this folder:

```c
#define AP_PASSWORD "pick-8-or-more-characters"   // the board's own Wi-Fi "tracker-watch", for the page
#define WIFI_SSID "your-home-wifi"               // optional: page on your home network when parked at home
#define WIFI_PASSWORD "..."
```

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB \
  tracker_watch
```

Desktop test: `c++ -std=c++17 -O1 -Wall -fsanitize=address,undefined -o /tmp/tw_test host/test_logic.cpp && /tmp/tw_test`

## Use

- LED: dim green = watching, nothing following; short blue blink every 3 s = a tracker away from its owner is in range (normal in car parks); flashing red = a tracker has followed you.
- Hold BOOT for 1.5 s, or tap "I know about these" on the page, to stop flagging the trackers flagged now. Trackers change address about once a day, so a planted one will be flagged again after its next change if it keeps following you.
- Page: join Wi-Fi `tracker-watch` and open `http://192.168.4.1/`. JSON at `/api`.
- Serial 115200: one JSON line a minute. Commands: `selftest`, `dump`, `sim` (a 36-minute scripted drive in 36 seconds; turns the LED red), `save`, `scans on` / `scans off` (print each Wi-Fi fingerprint as hashes, for checking place matching), `forget yes` (clears trackers and places).

## Limits

- Places come from Wi-Fi. On a road with no Wi-Fi networks it can't count places, so it won't flag there until you reach houses or shops.
- Someone else's tracker that is away from its owner and travels the same way as you for 30+ minutes (bus, train, family car) will be flagged too.
- Trackers modified to change address more often than once an hour aren't caught (the AirGuard paper says the same of the app and of iOS).
- The board's clock only runs while it has power, so "30 minutes" means 30 minutes of driving with it switched on.
- Tested on our board with real Bluetooth traffic at our bench and a scripted drive; not yet on a real drive with a planted tracker. See the write-up for exactly what was tested.
