# cell_scan_nz

A helper for [NoModem](https://github.com/jonathanmuller/NoModem)'s **receive-only** LTE cell scanner (`apps/cell_scan`), which turns an ESP32-S3's Wi-Fi radio into a 4G cell scanner with no modem chip and no SIM. `nz_cells.py` drives the scanner over the serial port, names New Zealand networks (530-01 One NZ, 530-05 Spark, 530-06 Skinny, 530-24 2degrees), and adds each cell or meter reading to a CSV log.

Write-up: [3dgo.co.nz/blog/esp32-s3-lte-cell-tower-scanner-nz](https://3dgo.co.nz/blog/esp32-s3-lte-cell-tower-scanner-nz/)

NoModem is AGPL-3.0 and is **not** included here. Get it from the original repository. This folder only holds our own script (MIT, like the rest of this repository).

## Build the scanner (ESP-IDF 6.1.1)

```bash
git clone https://github.com/jonathanmuller/NoModem.git
cd NoModem/apps/cell_scan
idf.py -D CONSOLE_UART=1 set-target esp32s3   # COM port (USB-UART chip); leave out -D for the native USB port
idf.py build
idf.py -p <your-port> flash                    # we needed -b 230400 with our adapter
```

Only build `apps/cell_scan`. The other firmwares in NoModem transmit on licensed mobile frequencies and are for a shielded lab with permission. In New Zealand, transmitting without a licence is an offence (Radiocommunications Act 1989).

## Use the helper

```bash
pip install pyserial
python3 nz_cells.py --port <your-port> selftest
python3 nz_cells.py --port <your-port> scan --log cells.csv --label "lounge window"   # all reachable bands
python3 nz_cells.py --port <your-port> scan 1 --log cells.csv                        # one band
python3 nz_cells.py --port <your-port> meter 2160.0 --seconds 60 --log meter.csv     # signal meter
```

The summary and the CSV hide PCI, area code (TAC) and cell id unless you add `--show-ids`. The raw board output printed above the summary still shows them, so don't post it as is. A scan tells people where you are.

`--reset` pulses RTS to reset the board first (boards whose RTS is wired to EN). Opening the port can also reset some boards. That does no harm: the scanner is ready in under a second, and the crystal value it stored survives.

## Our results (22 December 2026)

YD-ESP32-23 (ESP32-S3 N16R8) board, on-board antenna, indoors on Auckland's North Shore, NoModem commit `894ad5b`, ESP-IDF 6.1.1.

| Run | Time | Cells |
|---|---|---|
| `selftest` | - | 30 cells, 0 wrong, 0 phantoms of 10 |
| Full scan, crystal not stored | 653 s | 1 |
| Full scan, crystal stored | 387 s | 0 |
| `scan 1` x 3 | 82 to 84 s each | 0, 0, 1 |
| `meter 2160.0`, 60 s | - | cell seen in 35 readings, lost in 25; SNR 0.2 to 2.7 dB, median 1.9 |

The one cell: band 1, 2160.0 MHz, 20 MHz wide, 4 ports, SNR 4.6 and 3.7 dB. It was the same cell both times, but with no network name, because only 10 MHz cells give one. The crystal measured −9382 ppb, then −9520 ppb. Not tried: an external antenna, a window or outdoors, daytime.
