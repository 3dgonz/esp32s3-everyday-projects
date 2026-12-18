# Desktop checks

The board's own `plane_logic.h`, built on a computer. `$AJ` is the `src` folder of the ArduinoJson 7 library.

```bash
clang++ -std=c++17 -O2 -I "$AJ" core.cpp -o core
clang++ -std=c++17 -fsanitize=address,undefined -I "$AJ" edge_cases.cpp -o edge_cases && ./edge_cases
python3 check.py ./core <folder>                          # positions and angles against WGS84 geometry
python3 backtest.py ./core <folder> 51.47 -0.45 35 200    # replay: latitude, longitude, radius in km, houses
```

`<folder>` holds replies from the adsb.lol or adsb.fi API, one file each, named `<unix time>.json`, taken about every
10 seconds. adsb.lol's data is ODbL 1.0 and its keyless limit is 500 requests a day; adsb.fi's is for personal,
non-commercial use.
