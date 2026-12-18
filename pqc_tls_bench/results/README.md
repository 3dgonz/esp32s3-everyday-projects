# Results, 18 December 2026

Boards: two YD-ESP32-23 (ESP32-S3 N16R8), ESP32 Arduino core 3.3.12, wolfSSL Arduino library 5.8.4, 240 MHz. Server: OpenSSL 4.1.1 `s_server` on a Mac on the same Wi-Fi.

## Use these

| File | What it holds |
|---|---|
| `board2-sp-maths-100-handshakes.log` | The full run: all 36 combinations, 100 handshakes each, SP maths, with the sketch as it is in this folder. 1,447 seconds, no failures, Wi-Fi at -40 dBm. Includes the per-handshake `RAW` lines. |
| `board2-stock-maths-10-handshakes.log` | The same with the library's default maths (`-DPQC_BENCH_STOCK_MATH`), 10 handshakes each. |
| `desktop-36-combinations.log` | `host/host_check.c` on a Mac: one handshake for each combination with the same wolfSSL sources. No timings. |

`python3 ../summarise.py board2-sp-maths-100-handshakes.log` prints the tables.

## Superseded

The three `board-*` logs are from our first board, earlier the same day, with an earlier build of the sketch that called `wolfSSL_UseKeyShare()` just **before** starting its timer. On a client that call generates the key pair straight away, so the `TLS` times in those logs leave out client key generation, and `peak_heap` leaves out the key object. They also cover only the RSA-2048 column and part of the ECDSA column. They are kept for the record; the `PRIM` lines and byte counts in them agree with the full run.
