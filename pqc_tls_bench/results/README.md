# Results, 18 December 2026

Board: YD-ESP32-23 (ESP32-S3 N16R8), ESP32 Arduino core 3.3.12, wolfSSL Arduino library 5.8.4, 240 MHz, Wi-Fi at about -29 dBm. Server: OpenSSL 4.1.1 `s_server` on a Mac on the same network.

| File | What it holds |
|---|---|
| `board-sp-maths-100-handshakes.log` | SP maths build, 100 handshakes per combination. **Only the RSA-2048 certificate column, and without the hybrid**: the run was cut short when the bench board was needed for other work. Summary lines only; the per-handshake `RAW` lines of this run were not kept. |
| `board-sp-maths-3-handshakes.log` | SP maths build, 3 handshakes per combination, RSA-2048 column, hybrid included. |
| `board-stock-maths-5-handshakes.log` | Library's default maths (`-DPQC_BENCH_STOCK_MATH`), 5 handshakes per combination: the RSA-2048 column and five of the six ECDSA P-256 combinations. |
| `desktop-36-combinations.log` | `host/host_check.c` on a Mac: one handshake for each of the 36 combinations with the same wolfSSL sources. Shows they all interoperate with OpenSSL and gives the bytes on the wire. No timings. |

Not measured on the board: any Ed25519 or ML-DSA certificate, and the X25519MLKEM768 + ECDSA combination.

## Read this before using the handshake times

In the build that produced these logs, the sketch called `wolfSSL_UseKeyShare()` just **before** starting its timer. On a client that call generates the key pair straight away, so the `TLS` lines here **leave out the client's key generation**, and `peak_heap` leaves out the key object. The `PRIM` lines time key generation plus the shared-secret step on their own, so the full client cost of a handshake lies between the `TLS` figure and the `TLS` figure plus the matching `PRIM` figure.

The sketch in this folder has since been changed to start the timer before `wolfSSL_UseKeyShare()`. That version compiles but has not been run on a board.
