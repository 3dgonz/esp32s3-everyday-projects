# car_gauge

A small car gauge: an ESP32-S3 board reads engine data from a Bluetooth LE OBD-II adapter (ELM327 type) and shows speed, coolant temperature and engine speed on a 0.96" SSD1306 OLED. The board's RGB LED is a warm-up and shift light.

Write-up: <https://3dgo.co.nz/blog/esp32-s3-obd2-car-gauge-bluetooth-oled/>

Idea from zhengnanli's [Round Gauge](https://github.com/zhengnanli/round-gauge) (MIT), which does far more on a round AMOLED board. This is our own, much smaller code for a plain ESP32-S3 board and a cheap OLED.

## What it reads

| Request | What | Every |
|---|---|---|
| `010C` | Engine speed (rpm) | loop |
| `010D` | Road speed (km/h) | loop |
| `0105` | Coolant temperature (°C) | 2 s |
| `ATRV` | Battery voltage measured by the adapter | 5 s |

Mode 01 requests and AT commands only. The sketch never sends anything that clears codes or writes to the car.

## LED

| Colour | Meaning |
|---|---|
| Blue | Coolant below `WARM_C` (70 °C): go easy |
| Green | All good |
| Purple | Engine speed at or above `SHIFT_RPM` (5,500) |
| Flashing red | Coolant at or above `HOT_C` (105 °C) |
| Amber | Battery voltage below `LOW_VOLTS` (12.0 V) |
| Blue blink | Looking for the adapter |
| Off | Adapter found, car not answering (ignition off?) |

## Wiring

| OLED | Board |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SCL | GPIO9 |
| SDA | GPIO8 |

BOOT button: short press = next page (speed, coolant, rpm); hold 1.5 s = drop the adapter and scan again.

## Build

ESP32 Arduino core 3.3.x, U8g2 library, board **ESP32S3 Dev Module**:

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB \
  car_gauge
```

No Wi-Fi and no `secrets.h`. Set `ADAPTER` at the top to your adapter's exact Bluetooth name if the sketch picks the wrong device.

## Testing at a desk

`host/fake_obd_adapter.py` plays a scripted 100-second drive (cold start, warm-up, a run past the shift point, an overheat) and answers like an ELM327.

- **Bluetooth:** the script can advertise as a BLE adapter with the `bless` library, on a computer that is allowed to act as a BLE peripheral. We couldn't use this mode: macOS refused Bluetooth access to the script in our session, so it is untested.
- **Serial:** build with `-DSERIAL_TEST_ADAPTER` and the sketch sends its ELM327 commands over the USB serial port instead:

```bash
arduino-cli compile --upload -p <port> --fqbn <as above> \
  --build-property "compiler.cpp.extra_flags=-DSERIAL_TEST_ADAPTER" car_gauge
pip install pyserial
python3 host/fake_obd_adapter.py --serial <port> --seconds 145 --ign-off-at 110 --log run.log
```

## How far it has been tested (28 December 2026)

On our YD-ESP32-23 board: the serial test build ran the whole scripted drive with every LED state and an ignition-off/on cycle; the Bluetooth build scanned for 3 minutes (35 scans, 27–35 devices each) with stable memory. **Not yet tested:** a real OBD adapter over Bluetooth, a real car, and the OLED (none was wired up). LED colours were not checked by eye (tests ran at night with the LED at brightness 0).
