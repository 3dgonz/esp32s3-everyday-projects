# Desktop checks

The board's own `quake_logic.h`, built on a computer and run over real recordings. Needs about 5 GB for the downloads and
another 7 GB while scoring.

```bash
pip install numpy scipy obspy
clang++ -std=c++17 -O2 core.cpp -o core
python3 fetch_quakes.py              # GeoNet strong-motion recordings   -> quakes/
python3 fetch_background.py nz       # two OpenEEW sensors in New Zealand -> nz/
python3 fetch_background.py fresh    # random hours from four others      -> fresh/
python3 score.py
```

## Data

- **Earthquakes:** 1,360 three-axis recordings of 173 earthquakes at 242 GeoNet stations (CC BY 3.0 NZ). Left out:
  recordings with glitches, or where other shaking was already under way. MMI is worked out from the recording's own
  peak acceleration.
- **Background:** 165.8 hours from OpenEEW's two New Zealand sensors and 205.9 random hours from four other 125 Hz
  sensors (CC BY-SA 4.0). Gaps under a second are joined; longer ones split the recording.
- Each quake recording gets a random stretch of New Zealand background, plus white noise at the sensor's datasheet
  density through a 44 Hz low-pass: 75 ug/rtHz for the LSM6DSOX at +-4 g, 400 for the MPU-6050.
- Split in half by event and by hour. Settings were chosen on the tuning half. The one exception is the knock rule,
  added after looking at the held-out background, so `fresh` is its only untouched test.

## Results, 19 December 2026

Background called an earthquake:

| Set | Hours | Paper's settings | Ours |
|---|---|---|---|
| NZ, tuning | 93.3 | 7,779 | 1 |
| NZ, held-out | 72.5 | 5,691 | 2 (one is the M5.4 near St Arnaud, GeoNet 2020p666015) |
| Four others | 205.9 | 1,044 | 1 (the M3.3 in Puerto Rico, USGS pr2020224002) |

Held-out quakes caught with our settings:

| MMI at the station | No added noise | LSM6DSOX | MPU-6050 |
|---|---|---|---|
| 2 to 3 | 0/195 | 0/195 | 0/195 |
| 3 to 4 | 93/137 | 62/137 | 0/137 |
| 4 to 5 | 74/80 | 75/80 | 16/80 |
| 5 to 6 | 28/31 | 28/31 | 27/31 |
| 6 and up | 6/8 | 6/8 | 6/8 |

Both misses at MMI 6 and up were within 10 km of the quake and had most of their energy above 10 Hz.

The paper's settings also flag nearly every quake, but at about 80 flags an hour on plain background that says little.

A separate numpy version of the detector agreed with the C++ on the verdict of all 975 recordings compared.

**The sketch itself has been compiled but not yet run on a board.**
