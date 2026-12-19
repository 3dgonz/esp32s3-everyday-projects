# Checking solar_light on a computer

`replay.cpp` includes the same `solar_logic.h` the board runs, feeds it a year of real past forecasts and scores each choice against the sunshine a satellite saw.

```bash
python3 get_data.py        # downloads from Open-Meteo, about 30 requests
./run.sh                   # our output is in results.txt
python3 compare_net.py auckland    # the paper's network against simpler guesses (needs numpy)
```

- **Forecasts:** Open-Meteo's Previous Runs API, as they stood about 24 h (for today) and 48 h (for tomorrow) ahead. The board gets fresher ones.
- **Sunshine:** Open-Meteo's satellite radiation, Himawari-9 over New Zealand, about 5 km squares. Not a roof sensor. Hours the satellite missed are left out unless it's a single hour.
- **Settings** were chosen on November 2024 to November 2025 (`tune_*.csv`). Results are from November 2025 to November 2026.
- **Shade is simulated:** `morning` cuts the sun to 20% before midday NZST, `afternoon` after 2 pm NZST.
- In the output, `untaught` is the light with no small panel, `first-green` starts at the first green after 7 am, `planned` uses the start time the page shows at 7 am, `mae` is the average forecast error before and after learning the roof. Every pair is "% of the best possible sun, % of days under half of it".

Data: [Open-Meteo.com](https://open-meteo.com/), CC BY 4.0, free for non-commercial use. Not stored here.
