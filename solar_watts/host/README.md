# Checking solar_watts on a computer

The sketch's model is the `pv_chain6` solar-panel model from S. Yankovskiy, *KAN Tables for Firmware: When to Replace Lookup Tables of Physics Models* (arXiv:2612.29703), code at [enthropy7/kan-lookup](https://github.com/enthropy7/kan-lookup) (Apache-2.0). It is pvlib 0.14's chain for a Canadian Solar CS5P-220M panel at a 30 degree tilt: Hay-Davies sky model, SAPM cell temperature, angle-of-incidence loss, First Solar spectral factor and the single-diode model. Six inputs: direct normal and diffuse sunlight, sun zenith, sun direction relative to the panel, air temperature and wind.

## Steps

```bash
git clone https://github.com/enthropy7/kan-lookup   # we used commit 7dbc352 (paper tag arxiv-v1 is 2d87656; same kantab/ and c/ code)
python -m venv venv && venv/bin/pip install torch==2.13.0 pvlib==0.14.0 scikit-learn numpy pandas
export KANLOOKUP=$PWD/kan-lookup

SHAPE=kan2_w8_g5 LEVELS=128 LR=0.01 python train_pv.py 0 1     # the table the sketch uses (seed 0)
SHAPE=kan1_w32_g20 LEVELS=64 LR=0.003 python train_pv.py 0 1   # the paper's best 32 KB shape
python gen_header.py out/kan2_w8_g5_lr0.01_L128_s0.json         # writes ../kan_pv_tables.h
python check_kernel.py out/kan2_w8_g5_lr0.01_s0.pt   # also writes ../selftest.h
python get_weather.py && python nz_year.py && python nz_errors.py
python compare_sim.py serial_log.txt     # after typing "hours" into the sketch's serial port
```

Each training run takes about 25-35 s on one core of an M-series Mac.

## Results (2026-12-26)

**Retraining** (`check_kernel.txt` and the training logs). Test RMSE over 12,000 points, in watts of the 220 W panel:

| | seed 0 | seed 1 | paper's raw runs |
|---|---|---|---|
| kan1_w32_g20, 64-entry tables, lr 0.003 (29,108 B) | 0.3089 | 0.3148 | 0.3089 / 0.3148, mean 0.312 as in the paper's table |
| kan2_w8_g5, 128-entry tables, lr 0.01 (30,964 B) | 0.2611 | 0.4315 | 0.2608 / 0.4314 |
| 5 x 5 x 5 x 5 x 5 x 5 grid, least squares (31,254 B) | 8.003 | | 8.00 |
| same grid, model values at the nodes | 10.396 | | 10.4 |

The sketch uses kan2_w8_g5 seed 0, picked by its validation error (0.309 W, against 0.453 W for seed 1). Its C kernel (`../kan_pv.h`) gives the same bits as `lin16_forward_ref` from kan-lookup's `c/kernels.c` on all 12,000 test points, and RMSE 0.2611 W against pvlib; worst point 4.98 W.

**A year of NZ weather** (`nz_year.txt`, `nz_errors.txt`). Open-Meteo's historical hourly weather for 2025, panel facing north at 30 degrees. "Device" is `chain_host.c`: the sketch's sun position, clamping and table. "pvlib" is the same physics with pvlib's own sun position (SPA) and no limits on the inputs.

| city | daylight hours | hourly RMSE | worst hour | year, pvlib | year, device |
|---|---|---|---|---|---|
| Auckland | 4,399 | 0.46 W | 4.6 W | 386.1 kWh | 386.5 kWh (+0.09 %) |
| Hamilton | 4,397 | 0.46 W | 4.3 W | 374.6 kWh | 374.9 kWh (+0.10 %) |
| Wellington | 4,387 | 0.58 W | 5.4 W | 380.2 kWh | 380.7 kWh (+0.12 %) |
| Christchurch | 4,385 | 0.56 W | 5.8 W | 380.1 kWh | 380.5 kWh (+0.11 %) |
| Dunedin | 4,386 | 0.60 W | 5.6 W | 346.2 kWh | 346.7 kWh (+0.13 %) |

(kWh are for one 220 W panel.) The NOAA sun position is within 0.012 degrees of pvlib's zenith and 0.035 degrees of its azimuth whenever the sun is above 5 degrees. Inside the table's box the hourly RMSE is 0.42 W.

The first version returned zero when the sun was below 5 degrees (zenith over 85, where the table stops). Those 1,807 hours had an RMSE of 5.9 W and lost 0.41 % of the year. We tried three fallbacks on the same 2025 data: holding the zenith at 85 (RMSE 1.07 W), the same with direct light set to zero (2.37 W) and with direct light scaled to keep the horizontal beam (1.25 W). The sketch holds the zenith at 85.

**What the fixed panel costs you** (pvlib only):

- A 20 degree roof makes 1.7-3.6 % less than a 30 degree one over the year, and 11-15 % less in June. The sketch will read that much high.
- A modern Jinko JKM400M-72HL-V (400 W, mono) makes 0.6-1.2 % less per rated watt than the 220 W panel in this chain, so scaling by your system's rating reads about 1 % high.

To make a table for another tilt, change `tilt` in kan-lookup's `kantab/data/physics.py` (`_pv`) and retrain.

**Emulator** (esp32sim 0.4.0, `../../emulator/sim.py`): the sketch's self-test matched the host on 16 of 16 points bit for bit; it fetched a live Open-Meteo forecast for Auckland, and its 48 hours (6.6 kW of panels, 5 kW inverter, 14 % losses) matched `chain_host` to the printed precision (5e-6 kW) and pvlib to within 0.032 kW; 48-hour total 66.16 kWh against pvlib's 66.30. The phone page and `/api` answered. The emulator's microseconds-per-call figure is not a real timing.

The sketch takes 14 % off for inverter, wiring, dirt and mismatch losses (PVWatts's default) and caps the result at the inverter's rating. The year figures above are the panel's own (DC) output, without either.

Not done: a real board (ours was busy with other work), a real solar system to compare against, the LED colours.

Weather data: [Open-Meteo.com](https://open-meteo.com/), CC BY 4.0. Not stored here.
