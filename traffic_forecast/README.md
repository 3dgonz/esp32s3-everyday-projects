# traffic_forecast

Forecast the next 12 readings of any regular series (traffic counts, power demand, anything with a daily and weekly rhythm) on an ESP32-S3, with the model trained and kept up to date on the board itself. No cloud, no GPU, no neural network: one small linear model per forecast step, about 36 KB of RAM in all.

Write-up: <https://3dgo.co.nz/blog/esp32-s3-traffic-forecast-on-device-learning/>

Reproduces the embedded part of S. Purini, A. Narwadkar and D. Gangadharan, *From GPU to Microcontroller: Online Ridge Regression for Edge-Deployable Traffic Prediction* (arXiv:2606.17613, 2026). The code here is our own, written from the paper's description; the paper's code is not public.

## How it works

For each of the 12 horizons (1 to 12 steps ahead) there is one ridge regression on 25 numbers: the last 12 readings, the reading exactly a day before the target time, and the 12 readings around the same time a week earlier. That is the paper's lean embedded set; build with `-DRR_DAILY=12` for its full 36-number set.

1. **Cold start** (`rr_train`): streams the first 60 % of the history twice per horizon (mean and spread of each input, then the 26 x 26 matrix X<sup>T</sup>X) and solves it with a Cholesky factorisation. Nothing big is stored.
2. **Every new reading** (`rr_update`, then `rr_predict`): each horizon learns from the reading that just arrived with one Recursive Least Squares step (Sherman-Morrison), then forecasts. A forgetting factor (0.998 to 0.9995) lets old weeks fade.

## Two float32 fixes the paper doesn't mention

Plain float32 RLS with forgetting was not stable on every series:

- **Keep P symmetric.** Updating all 26 x 26 entries separately let rounding make P lopsided. On the NZ generation series at a forgetting factor of 0.998 that grew until P stopped being positive definite and the forecasts blew up (test RMSE 1,034 MW against 126 MW in float64). `rr_update` now computes one triangle and mirrors it.
- **Cap the trace of P.** On very regular detectors, directions the data never excites grow by 1/lambda every step ("covariance windup"). On 3 of PEMS08's 170 detectors P's trace passed 10<sup>7</sup> and float32 gave out. Above `RR_PTRACE_MAX` (1,000 per horizon) a step skips forgetting. Ordinary series never get near it and give the same results as before.

## Results (desktop float64 reference and our C code)

Scored on the last 20 % of each series, averaged over all 12 horizons. "Paper" figures are the authors'.

| PEMS08, 170 detectors, 5-minute steps | MAE | RMSE | MAPE |
|---|---|---|---|
| Paper, static ridge, 36 inputs | 15.22 | 21.34 | 9.52 % |
| Ours, static ridge, 36 inputs | 15.23 | 25.69 (21.50 per-detector mean) | 9.20 % |
| Paper, RLS, 36 inputs | 14.63 | 20.64 | 8.82 % |
| Ours, RLS lambda 0.998, 36 inputs | 14.52 | 25.31 | 8.49 % |
| Ours, RLS lambda 0.998, 25 inputs | 14.59 | 25.41 | 8.52 % |
| Same time last week | 21.95 | 44.34 | 13.02 % |

| NZ total generation 2025, half-hourly (forecasts 30 min to 6 h ahead) | MAE | RMSE | MAPE |
|---|---|---|---|
| Static ridge, 25 inputs | 89.3 MW | 131.0 MW | 1.95 % |
| RLS lambda 0.998, 25 inputs | 85.1 MW | 126.3 MW | 1.86 % |
| Same time last week | | | 4.08 % |
| No change from now | | | 9.90 % |

The tables come from the float64 NumPy reference. The float32 C code (desktop build, and the firmware in an emulator with identical output) matched it to three decimals on PEMS08 detector 0 with both 25 and 36 inputs, and on the NZ series. Over all 170 PEMS08 detectors, the C mean MAE was 14.585 (25 inputs) and 14.516 (36 inputs), against 14.586 and 14.52 from the reference.

## Files

| File | What |
|---|---|
| `traffic_forecast.ino` | Replays a stored series: trains, steps through it, prints timing and errors |
| `ridge_rls.h` | The forecaster (no heap, float32) |
| `rr_eval.h` | Replay and scoring, shared by the sketch and the desktop build |
| `tools/make_flow_header.py` | `flow_data.h` from one PEMS08 detector |
| `tools/make_nz_grid_header.py` | `flow_data.h` from the Electricity Authority's 2025 generation data (downloads it) |
| `tools/desktop_main.c` | Same code on a computer: `cc -O2 -I.. desktop_main.c -lm` |
| `tools/reference.py`, `tools/reference_one.py` | Float64 NumPy reference for all detectors, or one |

`flow_data.h` is generated and not stored here. Make one before compiling:

```sh
# NZ generation (needs Python with numpy; downloads about 9 MB)
python3 tools/make_nz_grid_header.py 2025 > flow_data.h
# or PEMS08 detector 0, from a copy of PEMS08.npz
python3 tools/make_flow_header.py PEMS08.npz 0 > flow_data.h
```

Board: ESP32S3 Dev Module, PSRAM OPI, Flash 16MB (PSRAM isn't needed; the series sits in flash). Open the serial monitor at 115200.

## Using it live

`rr_raw` reads `x[t - j]`, `x[t + h - day - j]` and `x[t + h - week - j]`. On a live device keep the last `week + 12` readings (2,028 floats, 8 KB, for 5-minute data) in a ring buffer, and replace those reads with ring-buffer lookups. Then for each new reading call `rr_update(m, x, t - h, h - 1)` and `rr_predict(m, x, t, h - 1)` for every horizon, which is what `rr_run` does.

## Data

- PEMS08: Caltrans Performance Measurement System, District 8, as packaged by traffic-forecasting projects (for example [ASTGNN](https://github.com/guoshnBJTU/ASTGNN/tree/main/data/PEMS08)). Note that 34 of its 170 detectors repeat the previous week exactly through the test period, so every method scores near zero on those.
- NZ generation: Electricity Authority, EMI Generation_MD dataset, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Summed over every generator, kWh per trading period turned into average MW. The 50-period daylight-saving day drops the repeated hour; the 46-period day is filled by interpolation.

## Status

Compiled for the ESP32-S3 (Arduino-ESP32 core 3.3.12) and run in the esp32sim 0.4.0 emulator, where the output matched the desktop build digit for digit. **Not yet run on a real board**, so we have no timing for the S3; the paper reports 7.4 s training and 1.93 ms per update cycle on a classic ESP32 at 160 MHz.
