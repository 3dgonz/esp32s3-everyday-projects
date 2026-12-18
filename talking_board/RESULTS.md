# Results from our board (19 December 2026)

YD-ESP32-23 (ESP32-S3 N16R8), `arduino-cli` 1.6.0, ESP32 Arduino core 3.3.12, sanoTTS commit `f6530fa`.
RTF = seconds of computing per second of speech; below 1 is faster than real time.

## This sketch: the 26,435-weight `en-hfc-26k` voice

| Build | RTF, 7 built-in phrases at start-up | RTF, 9 test sentences over Wi-Fi |
|---|---|---|
| Arduino default (`-Os`), arena in internal RAM | 1.07 to 1.09 | 1.09 (24.47 s of speech in 26.70 s) |
| `-O2` | 0.95 to 0.96 | not run |
| `-O3` | 0.87 to 0.88 | 0.88 (24.47 s of speech in 21.60 s) |
| `-Os`, arena in PSRAM | 1.14 to 1.16 | not run |

`host/check.py`, board against sanoTTS's numpy reference, nine sentences (15 to 101 phoneme ids):
every clip the same length, correlation 1.0000000 to seven places (`-O3`: 0.9999999 or better),
largest sample difference 0.00019 of full scale.

Whisper `small.en` (through faster-whisper) transcribed 11 of 13 board clips word for word. The two
misses: "It's bin night. Put the recycling out." came back as "It's midnight. Get the recycling out."
and "Kia ora" as "Pia Ora".

Sketch size 1,057,063 bytes. With Wi-Fi up: 181 KB of internal heap free, 6.9 MB of PSRAM free.
The voice used 27.9 to 36.8 KB of its 64 KB arena on the built-in phrases.

## sanoTTS's own BoardBenchmark sketch on the same board

| Model | Weights | Clip | PSRAM off, or arena forced into internal RAM | PSRAM on (as shipped) | Match with reference |
|---|---|---|---|---|---|
| `en_us_r7` (the paper's model) | 567,008 | 1.56 s | 1.47 s, RTF 0.95 | 5.81 s, RTF 3.74 | correlation 0.989 |
| `en_us_e12nano` | 294,642 | 2.95 s | 1.19 s, RTF 0.40 | 4.39 s, RTF 1.49 | correlation 1.000 |

Three runs each; the first run after a reset is about 1% slower. With PSRAM enabled the sketch's
`malloc` puts the arena in PSRAM, and the library's SIMD kernels only run on internal RAM, so it
falls back to plain C. Replacing `malloc(n)` with
`heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)` in the benchmark brings back the fast numbers.

Not done: nobody listened through a speaker. The I2S output ran with no amplifier connected.
