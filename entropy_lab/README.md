# entropy_lab

Measures where an ESP32-S3's random numbers come from. Reproduces the ESP32-S3
parts of J. Blanco-Romero, F. Almenares Mendoza, D. Díaz-Sánchez and
A. Marín-López, *Entropy Bootstrapping for Wireless Embedded Systems*
([arXiv:2607.08865](https://arxiv.org/abs/2607.08865)), with the Arduino core
instead of Zephyr, plus a few checks of our own.

Write-up: [3dgo.co.nz/blog/esp32-s3-random-number-generator-entropy](https://3dgo.co.nz/blog/esp32-s3-random-number-generator-entropy/)

## What it does

1. **Five RNG states.** `esp_fill_random()` output captured into PSRAM with the
   radio never started, with the SAR ADC noise source on (`sar_entropy.h`, a copy
   of ESP-IDF's `bootloader_random_enable()` for the S3), and with Wi-Fi joined
   and idle, scanning, or receiving a 1 kHz UDP stream. Downloaded over Wi-Fi.
2. **Radio burst window.** The computer sends a fixed public burst (start
   packet, 20 ms, 64 x 64-byte packets 1 ms apart). The board keeps 8192 RNG
   bytes and its packet arrival times, and makes a seed with
   HKDF-SHA256(ikm = SHA-256(W || J), salt = SHA-256(burst descriptor),
   info = "radio-burst-entropy-v1"). The host recomputes every seed.
3. **Leftover SRAM.** 4 KB in `.noinit`, filled with 00/FF/AA/55 before an EN
   reset or `esp_restart()`, read back after.
4. **First words.** The first 32 RNG bytes read in `setup()` on every boot.

## Run it

Needs the 8 MB PSRAM (board option PSRAM: OPI) and `secrets.h`.

```bash
cd host
python3 -m pip install pyserial numpy
python3 lab.py states  --port /dev/cu.usbserial-XXXX --rounds 8
python3 lab.py windows --port /dev/cu.usbserial-XXXX --trials 127
python3 lab.py resets  --port /dev/cu.usbserial-XXXX --trials 128
python3 lab.py sram    --port /dev/cu.usbserial-XXXX --each 10
python3 lab.py loss    --port /dev/cu.usbserial-XXXX --trials 120   # diagnostic
python3 analyse.py data --ea /path/to/ea_non_iid
```

`analyse.py` needs `ent` on the PATH and, for SP 800-90B, NIST's
[`ea_non_iid`](https://github.com/usnistgov/SP800-90B_EntropyAssessment). The
computer must be able to reach the board's IP address; the board resets through
the USB adapter's RTS line.

## Our results (YD-ESP32-23, ESP32-S3 rev v0.2, 21 December 2026)

Full numbers in [`results/summary.json`](results/summary.json).

| State (24 MiB each) | bytes/s | ent bits/byte | SP 800-90B min* |
|---|---|---|---|
| Radio never started | 179,059 | 7.999993 | 7.06 |
| SAR ADC on | 179,061 | 7.999993 | 7.43 |
| Wi-Fi idle | 179,059 | 7.999992 | 7.44 |
| Wi-Fi scanning | 179,012 | 7.999992 | 7.39 |
| Wi-Fi 1 kHz UDP stream | 179,059 | 7.999992 | 7.44 |
| /dev/urandom (two fresh files) | | 7.999993 | 6.64 and 7.26 |
| Mersenne Twister, fixed seed 2026 | | 7.999993 | 7.25 |

\*min(H_original, 8 x H_bitstring) on the first 1,000,000 bytes.

- No 16-byte run of the first boot's radio-off capture appeared in the other seven boots' captures. The first 32 RNG bytes differed on all 218 boots.
- Burst windows, one Wi-Fi session: 127 of 127 distinct, back-to-back windows 50.02 % bits different, byte correlation 0.0023. 7,560 of 8,128 packets arrived.
- First window after each of 128 EN resets: 128 distinct, 50.01 %, 0.00057. 7,796 of 8,192 packets.
- Packet loss diagnostic: 94.2 % of packets arrived when the board sampled the RNG after each packet, 98.3 % when it waited until the burst had ended.
- SRAM after EN reset: 48.95-50.94 % of bits agreed with the pattern written before the reset, 4.8 % mean pairwise difference, 40 of 40 distinct. After `esp_restart()`: 100 % agreement, so the region keeps exactly what you wrote.

All resets kept USB power on, so none of this says anything about a cold
power-up.

## Licence

MIT, except `sar_entropy.h`, which is Espressif's Apache-2.0 code.
