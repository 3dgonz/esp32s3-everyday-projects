# flash_model_update

Install neural-network updates on an ESP32-S3 by **clearing bits only**: the new weight bytes are written straight over the old ones in flash, so the weight blocks are never erased, and an install cut short by a restart or power cut is simply sent again.

Our own implementation (the paper has no code) of S. M. Mahbub Uddin Ahmed, *In-Place Updating of Neural Network Weights in NOR Flash Memory Without Erase Operations*, arXiv:[2612.48998](https://arxiv.org/abs/2612.48998) (2026). Write-up: [3dgo.co.nz/blog/esp32-s3-tinyml-model-update-no-flash-erase](https://3dgo.co.nz/blog/esp32-s3-tinyml-model-update-no-flash-erase/).

**Status: computer and emulator only.** The comparison ran on a Mac; the sketch ran in the esp32sim emulator. Not yet run on a physical board.

## What's here

| Path | What it does |
|---|---|
| `flash_model_update.ino` | The board side: a 4-step installer (check, aux params to a blank slot, clear bits page by page, checksum and mark complete), two banks of three slots for the aux params, and inference of the spoken-digit network straight from the weights in flash. Serial commands at 921600 baud. |
| `partitions.csv` | Adds a 256 KB `model` partition (weights at 0x0, aux banks at 0x10000 and 0x18000). Arduino uses it automatically. |
| `host/inplace_core.py` | Byte format, the two decoders, the closest-reachable-value table, MFCC features, the network in PyTorch and a NumPy reference of the board's inference. |
| `host/train_and_compare.py` | Trains the first model and five updates on the Free Spoken Digit Dataset four ways (InPlace, full update, rounding, aux only) and writes `results/series_seed<N>.npz` for the board. |
| `host/summarise.py` | The comparison table with bootstrap intervals. |
| `host/board.py` | Sends the series to the board (serial port or `socket://` for the emulator), reads back every weight byte, compares predictions with the reference; `--chaos` interrupts installs on purpose. |
| `emulator/power_cut.py`, `emulator/run.sh` | Emulator tests, including interrupted installs followed by a cold start from the saved flash. |
| `results/` | Our 10-seed comparison (`comparison.jsonl`, `summary.txt`) and emulator logs. |

## Use it

1. `git clone --depth 1 https://github.com/Jakobovski/free-spoken-digit-dataset.git fsdd` (CC BY-SA 4.0, not included here).
2. `cd host && uv run --with torch --with numpy python train_and_compare.py ../../fsdd ../results 0` (about a minute; more seeds: `0,1,2`).
3. Upload the sketch: Board *ESP32S3 Dev Module*, Flash Size *16MB*, PSRAM *OPI PSRAM*.
4. `uv run --with pyserial --with numpy --with torch python board.py /dev/cu.usbserial-XXXX ../results/series_seed0.npz` (add `--chaos 4 --rounds 15` for the interruption test).

`board.py` erases the model partition once with `FACTORY` before the first install. That is the only erase of the weight blocks; the installer has no code path that erases them.

## Results

From `results/summary.txt` (10 seeds, 5 updates each, accuracy on all seen data averaged over the two updates that add digits):

| Method | All seen | Weights changed | Download | Weight blocks erased per 5 updates |
|---|---|---|---|---|
| InPlace, 10 % | 97.13 % | 4,000 | 12.6 KB | 0 |
| Full update | 97.23 % | 31,470 | 44.0 KB | 75 |
| Rounding + aux | 97.64 % | 10,540 | 21.3 KB | 0 |
| Aux only | 95.08 % | 0 | 5.8 KB | 0 |

Emulator (esp32sim main-724394f), logs in `results/`:

- `emulator_series.txt`: one clean series, 6 installs, all 600 test recordings predicted as by the reference (largest output difference 4.6e-5).
- `emulator_chaos.txt`: 15 rounds with restarts at random flash operations, 90 installs, 77 restarts part-way, 59 resumed installs.
- `emulator_power_off.txt`: 10 rounds where each interrupted install was followed by stopping the emulator and a cold start from its saved flash, 60 installs, 92 cuts (74 left the update pending), 102 starts.

All weight bytes and auxiliary checksums matched the server after every install, every prediction matched the reference and the weight-erase counter stayed at 0; in the power-off test the board never reported a state other than old, new or new-pending. The emulator keeps the AND of two writes like NOR flash (checked with `SELFTEST`), but its flash operations never stop half-way.

## Differences from the paper

ESP32-S3 in an emulator instead of a real ESP32; restarts between flash operations instead of resets during them (no half-programmed cells); one dataset and 5 updates per run; auxiliary parameters stored as full float copies (6.3 KB per slot, 48 KB for both banks, almost a second copy of the 57 KB of weights) instead of 8-bit changes; no Deep Partial Updating comparison. No signature check: add one before using this over a network.
