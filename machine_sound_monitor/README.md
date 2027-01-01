# machine_sound_monitor

An ESP32-S3 with an INMP441 microphone that learns what a pump (or fan, or any steady machine) normally sounds like in 60 seconds, then lights red when it sounds wrong for 3 seconds in a row. No cloud, no training on your computer: the learning happens on the board.

A reproduction of R. Zewail, Y. Ehab, K. Ali, A. Mahrous, M. Awad and B. Mokhtar, *On-Edge Acoustic Continual Anomaly Detection: A Cross-Platform Comparative Study*, arXiv:[2611.15465](https://arxiv.org/abs/2611.15465) (2026), written from the paper (the authors' code is not public). Write-up: [3dgo.co.nz/blog/esp32-s3-pump-sound-anomaly-detector](https://3dgo.co.nz/blog/esp32-s3-pump-sound-anomaly-detector/).

**Status: computer and emulator only.** The study ran on a Mac with recordings from the MIMII dataset; the sketch ran in the esp32sim emulator with those recordings played into its I2S microphone input. Not yet run on a physical board with a real microphone.

## How it works (paper Section III)

1. One second of 16 kHz audio becomes 49 frames of 30 ms (hop 20 ms), symmetric Hamming window, 512-point FFT, the first 215 magnitudes averaged in groups of 5 into 43 buckets, `log(1 + x)`: 2,107 numbers.
2. A small encoder, Dense(64, ReLU) then Dense(32), turns them into 32 numbers. int8 weights, 137 KB.
3. While learning, the first 30 seconds build a "normal" prototype (eq. 5). Then each second's distance to the prototype is compared with a threshold; 3 seconds in a row above it is an alarm (Algorithm 1). Optional continual learning nudges the prototype with seconds that sound normal (eq. 6).

## What we changed, and why

- **The loss as written collapses.** Eq. (3) pulls every embedding towards the batch centroid with nothing pushing them apart, so training finds the trivial answer: the same output for every input. In our runs, the median distance fell to about 0.00002 and every detector built on it scored AUC 0.500 (it never raised an alarm). We trained the same network the Deep SVDD way instead (Ruff et al., ICML 2018): no bias terms and a fixed centre taken from the untrained network, which prevents the trivial solution.
- **Threshold from the machine, not a constant.** Table I's fixed 0.7 only makes sense at one embedding scale, and eq. (4) needs the training data. The sketch listens for 30 more seconds after learning and sets the threshold to 1.5 × the largest distance it heard. We chose 1.5 before testing and didn't tune it.
- **Machine off is not an alarm.** Silence is far from any running machine, so a pump that switches off would trip the alarm every time (we saw distance 6.2 against a threshold of 0.32). A second quieter than a quarter of the average learning loudness is now skipped.
- **The profile survives a power cut** (kept in NVS), which the paper lists as future work.
- **Continual learning is off by default** (`CONTINUAL 0`): in our tests it lowered accuracy because faulty seconds that slipped under the threshold pulled the prototype towards the fault.

## What's here

| Path | What it does |
|---|---|
| `machine_sound_monitor.ino` | The board: I2S microphone task, learning and watching, RGB LED, serial log, BOOT to relearn, profile in NVS. |
| `msm_dsp.h`, `msm_tables.h` | The whole signal chain in plain C (front end, int8 encoder, prototype, vote, commissioning), shared by the sketch and the desktop tool so both compute identical numbers. |
| `msm_model.h` | The encoder weights the sketch ships with (trained by `host/make_model.py`). **CC BY-SA 4.0**, because they are derived from MIMII. |
| `host/msm_host.c` | Desktop build of `msm_dsp.h`: features, embeddings, and the sketch's full loop on a recording. |
| `host/extract.py` | MIMII pump recordings (parquet) to raw PCM, then features through `msm_host`. |
| `host/study.py`, `host/summarise.py` | The comparison: paper loss vs our fix vs an untrained network vs no network, at three noise levels, five seeds, float and int8. |
| `host/loudness_check.py` | The "is it just louder?" check. |
| `host/make_model.py` | Trains the shipped encoder and writes the emulator test recording. |
| `emulator/make_streams.py`, `emulator/run.sh` | The emulator test against the desktop build. |
| `results/` | `results.json`, `summary.md`, `loudness_only.md` and the emulator logs. |

## Build and use

Wiring: INMP441 VDD to 3V3, GND to GND, L/R to GND, SCK to GPIO5, WS to GPIO6, SD to GPIO7.

Arduino IDE with the ESP32 core 3.x, board *ESP32S3 Dev Module*, USB CDC On Boot *Disabled* (the log goes to the COM port). Open the serial monitor at 115200.

Put the mic close to the machine (tape it to the pump housing or the pipe bracket, out of the wind and rain), start the machine, power the board. Blue: learning (30 s). Cyan: checking (30 s). Dim green: watching. Amber: this second sounded unusual. Red: 3 unusual seconds in a row. Off: the machine is off. Press BOOT to learn again whenever you move the mic or the machine's normal sound changes.

If the log shows `rms` below about 50 while the machine runs, the mic is too far away or too quiet: move it closer or lower `SAMPLE_SHIFT` (14 = 4 × gain).

## Reproduce the numbers

1. Download `raw_audio_data/*.parquet` from [huggingface.co/datasets/stdt1/mimii_pump_datasets](https://huggingface.co/datasets/stdt1/mimii_pump_datasets) (3.8 GB; a copy of the pump part of MIMII, one channel per clip). The recordings are the MIMII dataset, H. Purohit et al., 2019, [doi:10.5281/zenodo.3384388](https://doi.org/10.5281/zenodo.3384388), CC BY-SA 4.0. They are not included here.
2. `cc -O2 -ffp-contract=off -o host/msm_host host/msm_host.c`
3. `uv run --with pyarrow --with numpy python host/extract.py <parquet dir> work` (about 2 minutes, 4.8 GB of output)
4. `uv run --with numpy --with torch python host/study.py work out --seeds 5 --export` (about 4 minutes), then `python3 host/summarise.py out/results.json`
5. `uv run --with numpy --with torch python host/make_model.py work ship`, `uv run --with numpy python emulator/make_streams.py work ship`, then `sh emulator/run.sh ship scratch` with `ESP32SIM` and `ESP32SIM_ROM_DIR` set.

## Results

MIMII has four pumps (ids 00, 02, 04, 06) recorded with factory noise mixed in at 6, 0 and -6 dB. For each pump: every faulty clip (100 to 143 of them) plus as many normal clips, 10 seconds each; a clip counts as an alarm if 3 seconds in a row cross the threshold. 3 normal clips of that pump are the learning audio and 3 more the checking audio. Encoders are trained on the remaining normal clips of all four pumps. "Pump not in training" leaves that pump out (closest to a pump you own). AUC is threshold-free; the recall and false-alarm rates are per 10-second clip. Mean over 5 seeds × 4 pumps:

| 6 dB | AUC | Recall / false alarms, our threshold | Recall / false alarms, eq. 4 |
|---|---|---|---|
| Paper's loss as written | 0.500 | 0 % / 0 % | 0 % / 0 % |
| Fixed (Deep SVDD) | 0.740 | 40 % / 0.5 % | 57 % / 13.2 % |
| Fixed, pump not in training | 0.728 | 38 % / 0.5 % | 62 % / 23.9 % |
| Untrained network | 0.759 | 13 % / 0.1 % | 24 % / 2.4 % |
| No network (raw features) | 0.775 | 26 % / 0.3 % | 27 % / 2.1 % |

At -6 dB the fixed encoder kept AUC 0.708 where the raw features fell to 0.608 and the untrained network to 0.586. The full tables are in `results/summary.md`.

Per pump it varies a lot (fixed encoder, mean AUC over 5 seeds at 6 / 0 / -6 dB): pump 00 0.915 / 0.847 / 0.811, pump 02 0.759 / 0.799 / 0.773, pump 04 0.534 / 0.565 / 0.584, pump 06 0.754 / 0.730 / 0.663. On pump 04 the raw features score 0.977 (mean of 5 seeds): the fault is visible in the spectrum, but our encoder throws it away.

**Is it just louder?** Partly. A detector that only compares loudness with the learning audio (same clips, same 3-second vote, seed 0) scores 0.962 / 0.758 / 0.686 / 0.739 on pumps 00 / 02 / 04 / 06 at 6 dB, against 0.958 / 0.874 / 0.698 / 0.739 for the fixed encoder. The encoder adds the most on pump 02 and in heavy noise.

**int8 vs float:** AUC within 0.02 in every case (usually within 0.005); alarm counts moved by a few clips in some cases.

**Emulator** (`results/emulator/`): the compiled sketch in esp32sim, with 380 seconds of pump 00 at 6 dB played into its I2S input: 30 s learning, 30 s checking (threshold 0.317), 10 normal clips (no alarm), 10 faulty clips (all 10 raised the alarm), 20 s of silence (all skipped as "machine off"), BOOT pressed, relearned (threshold 0.388), 2 faulty clips (both raised the alarm). Every one of the 380 per-second lines (distance bits, threshold bits, state) was identical to `msm_host run` on the same audio. After a restart from the saved flash it loaded the profile and passed 2 normal clips, then raised the alarm on both of 2 faulty clips. Pump 00 is the easiest of the four; the emulator's timing (38 ms per second of audio) is not a measurement of the real chip.

## Differences from the paper

| | Paper | Here |
|---|---|---|
| Data | DCASE Task 2 clips (ToyCar, ToyTrain, fan, gearbox, slider) played from a laptop speaker, 17-20 normal and 17-20 faulty per machine | MIMII pumps, the original recordings, 100-143 faulty and as many normal per pump, 3 noise levels. DCASE data is licensed non-commercial, so we didn't use it |
| Microphone | MIC V829 on I2S, 30 cm from a speaker | None: recordings played into the emulated I2S input |
| Loss | eq. (3), batch centroid | Deep SVDD (eq. 3 collapses) |
| Threshold | 95th percentile offline / 0.7 | 1.5 × max of 30 s checking on the machine itself |
| Quantisation | TensorFlow Lite | Our own int8 code (same shapes), bit-identical on desktop and emulator |
| Cloud | Firebase, MQTT, Hugging Face dashboard | None |
| Reported result | 82-95 % accuracy (ESP32-S3) | AUC 0.53 to 0.92 by pump at 6 dB; recall and false alarms depend on the threshold, see above |

## Licence

Code: MIT (the repository licence). `msm_model.h` and `results/` are derived from the MIMII dataset and shared under CC BY-SA 4.0.
