"""Where the device chain and pvlib disagree over the 2025 NZ year: inside the table's box, or outside it."""
import json, subprocess
from pathlib import Path
import numpy as np, pandas as pd, pvlib
import nz_year as Y
HERE = Path(__file__).resolve().parent
import sys
subprocess.run(["cc", "-O2", "-ffp-contract=off", *sys.argv[1:], "-o", str(HERE / "chain_host"), str(HERE / "chain_host.c"), "-lm"], check=True)
rows = []
for name, (lat, lon) in Y.CITIES.items():
    df = pd.DataFrame(json.loads((HERE / f"weather_{name}.json").read_text())["hourly"]).dropna()
    t_mid = df["time"].to_numpy(float) - 1800.0
    sp = pvlib.solarposition.get_solarposition(pd.to_datetime(t_mid, unit="s", utc=True), lat, lon)
    a = [df[c].to_numpy() for c in ("direct_normal_irradiance", "diffuse_radiation", "temperature_2m", "wind_speed_10m")]
    zen, az = sp["apparent_zenith"].to_numpy(), sp["azimuth"].to_numpy()
    exact, _ = Y.pv_exact(a[0], a[1], zen, az, a[2], a[3])
    inp = "\n".join(f"{t:.0f} {lat} {lon} 0 {p} {q} {r} {s}" for t, p, q, r, s in zip(t_mid, *a)) + "\n"
    dev = np.array([[float(v) for v in l.split()] for l in subprocess.run([str(HERE / "chain_host")], input=inp,
                    capture_output=True, text=True, check=True).stdout.split("\n") if l])[:, 2]
    rows.append(pd.DataFrame(dict(city=name, zen=zen, dni=a[0], dhi=a[1], t=a[2], w=a[3], exact=exact, dev=dev)))
d = pd.concat(rows)
d = d[(d.exact > 0) | (d.dev > 0)]
d["err"] = d.dev - d.exact
cats = {"sun below 5 deg (zenith > 85)": d.zen >= 85, "diffuse under 20 W/m2": (d.zen < 85) & (d.dhi < 20),
        "DNI over 1000": (d.zen < 85) & (d.dni > 1000), "wind over 12 m/s": (d.zen < 85) & (d.w > 12),
        "air under -10 or over 45 C": (d.zen < 85) & ((d.t < -10) | (d.t > 45))}
inside = (d.zen < 85) & (d.dhi >= 20) & (d.dni <= 1000) & (d.w <= 12) & (d.t >= -10) & (d.t <= 45)
cats["inside the box"] = inside
tot = d.exact.sum()
for k, m in cats.items():
    e = d.err[m]
    print(f"{k:30s} hours {m.sum():6d}  RMSE {np.sqrt(np.mean(e**2)) if len(e) else 0:6.3f} W  worst {np.abs(e).max() if len(e) else 0:6.2f} W  "
          f"energy missed {e.sum()/1000:+7.2f} kWh ({100*e.sum()/tot:+.3f}% of all)")
