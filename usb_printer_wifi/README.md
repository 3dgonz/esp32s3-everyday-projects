# usb_printer_wifi: share a USB printer over Wi-Fi with AirUSB

Helpers for [AirUSB](https://github.com/M-Abozaid/airusb) (GPL-3.0, by M-Abozaid), ESPHome firmware that turns an ESP32-S3 N16R8 board into a USB/IP server. Plug a USB printer, scanner or label printer into the board's native USB port and a Windows or Linux PC on your Wi-Fi uses it with its normal driver, as if it were plugged in.

AirUSB itself is not in this folder. Clone it from its own repository. These files are ours (MIT):

| File | What it's for |
|---|---|
| [`airusb-idf55.yaml`](airusb-idf55.yaml) | Builds AirUSB with ESPHome 2026.12 or newer. ESPHome 2026.12 uses ESP-IDF 6.1.1 by default, and there the USB Host library (`usb/usb_host.h`) is no longer part of ESP-IDF, so the plain `airusb.yaml` stops with `fatal error: usb/usb_host.h: No such file or directory`. This file includes `airusb.yaml` unchanged and keeps ESP-IDF on 5.5.6. |
| [`airusb_check.py`](airusb_check.py) | Asks the board which USB device it is sharing, with plain Python 3 on macOS, Windows or Linux. No admin rights, no usbip tools, and it never attaches anything. Handy for checking the board and the printer before you set up the PC. |
| [`host/`](host/) | A one-shot fake USB/IP server and a test script for `airusb_check.py`. |

## Build

```sh
git clone https://github.com/M-Abozaid/airusb.git
cd airusb
cp secrets.example.yaml secrets.yaml      # your 2.4 GHz Wi-Fi name and password, an OTA password
cp /path/to/usb_printer_wifi/airusb-idf55.yaml .
pip install esphome                       # we used 2026.12.3
esphome run airusb-idf55.yaml             # first flash over the board's COM port
```

The first build downloads ESP-IDF 5.5.6 and its compiler (about 1.5 GB, into ESPHome's cache folder).

## Check the board

```sh
python3 airusb_check.py airusb-xxxxxx.local
```

```
airusb-xxxxxx.local:3240 answered (USB/IP 1.11), 1 device(s) shared
  bus id 1-1  04b8:1186  full speed  printer, vendor specific
  attach it with:  usbip attach -r airusb-xxxxxx.local -b 1-1
```

(The device line above is an example of the format, not a reading from our bench.)

## What we tested

On 31 December 2026, on a Mac with no board:

- AirUSB at commit `afc8f5b` built for an ESP32-S3 N16R8 with ESPHome 2026.12.3 and ESP-IDF 5.5.6: 827,003 bytes of flash, 123,175 bytes of static RAM. With the default ESP-IDF 6.1.1 the build fails as described above.
- AirUSB's own desktop tests (`tests/host/run.sh`): Linux discovery (13 tests), AirPrint/IPP with CUPS' `ipptool`, USB audio parsing and the Apple Lossless decoder passed. The AirPlay receiver test does not build on macOS (it needs `sem_timedwait` and mbedTLS).
- The firmware in the [esp32sim](https://github.com/mikroverk/esp32sim) emulator (16 MB flash, 8 MB PSRAM, a virtual WPA2 access point, ports forwarded to the Mac, real-time pacing): it booted, installed the USB Host driver, joined Wi-Fi, opened the USB/IP server on TCP 3240 and the status page on port 80. `airusb_check.py` read an empty device list from it, and an import of bus 1-1 was refused with status 1, as it should be with nothing plugged in.
- Not tested: a real board, a real printer, printing speed, Windows or Linux attach, mDNS. The emulator has no USB device to plug in.

Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-wireless-usb-printer-airusb/)
