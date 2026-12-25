"""Download a year of hourly Open-Meteo (ERA5-based archive) weather for five NZ cities into weather_<city>.json."""
import json, time, urllib.request
from pathlib import Path
CITIES = {"Auckland": (-36.85, 174.76), "Hamilton": (-37.79, 175.28), "Wellington": (-41.29, 174.78),
          "Christchurch": (-43.53, 172.64), "Dunedin": (-45.87, 170.50)}
HERE = Path(__file__).resolve().parent
for name, (lat, lon) in CITIES.items():
    f = HERE / f"weather_{name}.json"
    if f.exists():
        continue
    url = (f"https://archive-api.open-meteo.com/v1/archive?latitude={lat}&longitude={lon}"
           "&start_date=2025-01-01&end_date=2025-12-31&hourly=direct_normal_irradiance,diffuse_radiation,"
           "temperature_2m,wind_speed_10m&wind_speed_unit=ms&timeformat=unixtime&timezone=GMT")
    f.write_bytes(urllib.request.urlopen(url, timeout=60).read())
    print(name, f.stat().st_size)
    time.sleep(2)
