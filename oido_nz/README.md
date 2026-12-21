# oido_nz: offline speech recognition on a YD-ESP32-23 (ESP32-S3 N16R8)

Helpers for running [Oído](https://github.com/lokutor-ai/oido), open-vocabulary English speech-to-text that runs on the ESP32-S3 itself (no cloud, no accelerator chip), on our board and scoring it on your own test sentences.

Oído itself (engine, firmware, models) is **not included**. Get it from its repository: the code is GPL-3.0 and the models are CC BY-NC-SA 4.0 (non-commercial) with Lokutor's terms.

Write-up: [Offline speech recognition on an ESP32-S3](https://3dgo.co.nz/blog/esp32-s3-offline-speech-recognition-oido/)

## What's here

| File | What it does |
|---|---|
| `oido_v2_yd_esp32_23.patch` | Changes we needed on our setup: build with ESP-IDF 6.1.1 (one warning that newer GCC treats as an error), a 1 MB test-audio partition instead of 320 KB so 10.6 s clips fit, and 230400 baud for every flash write (our board's USB-serial adapter doesn't flash reliably faster). Apply in the Oído checkout with `git apply`. |
| `sentences.txt` | Eight everyday household sentences, some with New Zealand place names. |
| `make_clips.sh` | Turns the sentences into 16 kHz WAV clips with two macOS voices (Karen, Australian; Daniel, British). These are synthetic voices, not New Zealand speakers. |
| `make_clips_json.py` | Writes the clip list that Oído's `esp32/tools/board_bench.py` reads, with the desktop build's transcripts for comparison. |
| `score.py` | Word error rate, board-vs-desktop agreement and real-time factor from a `board_bench.py` run. |
| `results/` | Our runs: the desktop transcripts and the board runs of variants A and B. |

## Steps (macOS or Linux, board on a USB port)

```bash
git clone https://github.com/lokutor-ai/oido.git && cd oido
git apply /path/to/oido_nz/oido_v2_yd_esp32_23.patch
# board_bench.py picks the int4 flash layout from the file name: give the v2 models a name with "nemo4" in it
cp models/oido_v2b.tnm models/oido_v2b_nemo4.tnm
# desktop build of the same engine
(cd esp32/host && make)
esp32/host/tasr_cli models/oido_v2b.tnm --lm models/oido_v2.tlm --beam 2 --topk 3 --nstream clips/*.wav > host.tsv
python3 /path/to/oido_nz/make_clips_json.py clips host.tsv refs.tsv > clips.json
# board (ESP-IDF 6.1.1 environment active; a Python with numpy + soundfile in PYTHON)
export TASR_UART=1 TASR_BAUD=230400 TASR_EXTRA_CFG=sdkconfig.streamonly PYTHON=/path/to/python-with-numpy
cd esp32 && python tools/board_bench.py --port /dev/cu.usbserial-XXXX --model ../models/oido_v2b_nemo4.tnm \
    --lm ../models/oido_v2.tlm --clips ../clips.json --batch 30 --out ../board_v2b.json
python3 /path/to/oido_nz/score.py ../board_v2b.json
```

Variant A (`oido_v2a.tnm`, 16 blocks) is the same with `--beam 4 --topk 6` on the desktop; the firmware uses beam 4 / top 6 for it by default.

**Don't pass `--lm_weight` or `--token_bonus` to `tasr_cli` when comparing with the board.** The firmware uses the weights stored in the LM file (`oido_v2.tlm`: 0.30 and 1.00) and only falls back to its Kconfig values (0.30 and 0.50) when the file has none. We first ran the desktop build with a token bonus of 0.5 and got 21 of 43 transcripts different from the board's; with the file's own weights all 43 were identical.

`board_bench.py` prints `!=host` for every clip in a stream-only build: it compares the empty `HYP` line, while the transcript is on the `SHYP` line. `score.py` uses `SHYP`.

The first flash writes the whole 16 MB image (about 8 MB of it is model and language model) and takes several minutes at 230400 baud. Later batches only rewrite the audio partition.

## Live microphone

Oído's firmware also has a live mode with an INMP441 I2S microphone on GPIO 4/5/6 and an optional SSD1306 OLED on GPIO 8 (SDA) / 9 (SCL); see Oído's README. We built that firmware for our board with ESP-IDF 6.1.1 but have **not** run it: we had no INMP441 on the bench.

## Our results (22 December 2026, YD-ESP32-23)

43 clips, 266 s: 27 from Oído's sample page (LibriSpeech sentences under noise and echo, Common Voice, VoxPopuli, AMI; the MP3s from `docs/samples`, converted to 16 kHz WAV) and our 16 household sentences in two macOS voices. One core at 240 MHz, language model on, stream-only build.

| | Variant B (`oido_v2b`, 12 blocks) | Variant A (`oido_v2a`, 16 blocks) |
|---|---|---|
| Real-time factor (paper) | 0.535 (0.54) | 0.718 (0.72) |
| Computing left after the last sample (paper) | 210 ms (198 ms) | 308 ms (289 ms) |
| Final text after the audio ends, fed at talking speed, 11 clips (paper) | 247 ms (259 ms) | not run |
| Transcripts identical to the desktop build | 43 / 43 | 43 / 43 |
| WER: real recordings / audiobook set / household sentences | 12.2% / 19.5% / 33.3% | 9.2% / 18.1% / 24.2% |

The audio isn't included: the samples are Oído's (see its `docs/samples`), and `make_clips.sh` recreates ours. `refs.tsv` holds the reference sentences.
