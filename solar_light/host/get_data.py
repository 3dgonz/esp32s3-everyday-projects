#!/usr/bin/env python3
"""Download a year of past forecasts and satellite sunshine for five NZ cities, as CSV for replay.

  python3 get_data.py            all five cities (about 30 requests, spread out to suit the free limits)
  python3 get_data.py auckland   just one

Writes data/<roof>_<city>.csv (the test year) and data/tune_<city>.csv (the year before, for choosing settings).
Columns: start of the hour (Unix, UTC), sunshine seen by satellite, forecast about 1 day ahead,
about 2 days ahead, all in W/m2; -1 = missing. Data: Open-Meteo.com, CC BY 4.0, free for non-commercial use.
"""
import json, os, sys, time, urllib.parse, urllib.request
from datetime import datetime, timezone

CITIES = {"auckland": (-36.85, 174.76), "tauranga": (-37.69, 176.17), "wellington": (-41.29, 174.78),
          "christchurch": (-43.53, 172.63), "dunedin": (-45.87, 170.50)}
ROOFS = {"flat": None, "north": (25, 180), "west": (25, 90)}      # tilt, azimuth as Open-Meteo counts it
TUNE, TEST = ("2024-11-27", "2025-11-25"), ("2025-11-25", "2026-11-19")
def get(host, **q):
    url = f"https://{host}.open-meteo.com/v1/" + ("archive" if host == "satellite-api" else "forecast") + "?" + urllib.parse.urlencode(q)
    for wait in (0, 20, 65):                                       # over the per-minute limit: wait and retry
        time.sleep(wait)
        try:
            return json.load(urllib.request.urlopen(url, timeout=120))["hourly"]
        except Exception as e:
            print("  retrying:", e)
    sys.exit("gave up on " + url)

def main():
    os.makedirs("data", exist_ok=True)
    for city in sys.argv[1:] or CITIES:
        lat, lon = CITIES[city]
        for roof, angle in ROOFS.items():
            q = dict(latitude=lat, longitude=lon, start_date="2024-11-25", end_date="2026-11-20", timezone="UTC")
            name = "shortwave_radiation"
            if angle:
                q.update(tilt=angle[0], azimuth=angle[1], start_date="2025-11-25"); name = "global_tilted_irradiance"
            sat = get("satellite-api", hourly=name, models="satellite_radiation_seamless", **q)
            fc = get("previous-runs-api", hourly=f"{name}_previous_day1,{name}_previous_day2", **q)
            assert sat["time"] == fc["time"]
            t, seen = sat["time"], sat[name]
            f1, f2 = fc[name + "_previous_day1"], fc[name + "_previous_day2"]
            for i in range(1, len(t) - 1):                             # fill nights, and single missing hours
                if seen[i] is None:
                    if f1[i] == 0: seen[i] = 0
                    elif seen[i-1] is not None and seen[i+1] is not None: seen[i] = (seen[i-1] + seen[i+1]) / 2
            for label, (a, b) in (("tune", TUNE), (roof, TEST)):
                if label == "tune" and angle: continue
                with open(f"data/{label}_{city}.csv", "w") as out:
                    for k, when in enumerate(t):
                        if a <= when < b:                              # the label is the END of the hour
                            start = int(datetime.fromisoformat(when).replace(tzinfo=timezone.utc).timestamp()) - 3600
                            out.write(",".join(str(-1 if v is None else v) for v in (start, seen[k], f1[k], f2[k])) + "\n")
            print(city, roof, "done")

if __name__ == "__main__":
    main()
