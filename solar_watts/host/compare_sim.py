"""Check the sketch's "hours" dump (from the board or the emulator) against chain_host.c and against pvlib.
usage: python compare_sim.py serial_log.txt [lat lon system_kw inverter_kw losses]"""
import subprocess, sys
from pathlib import Path
import numpy as np, pandas as pd, pvlib
import nz_year as Y
HERE = Path(__file__).resolve().parent
lat, lon, kw, inv, loss = (float(v) for v in (sys.argv[2:7] if len(sys.argv) > 6 else (-36.85, 174.76, 6.6, 5.0, 0.14)))
rows = [l.split("H ", 1)[1].split() for l in Path(sys.argv[1]).read_text().splitlines()
        if l.lstrip(" |").startswith("H ")]
h = np.array([[float(v) for v in r] for r in rows if len(r) == 7])
t, dni, dhi, temp, wind, zen, dev = h.T
f32 = lambda a: a.astype(np.float32).astype(np.float64)   # the sketch keeps the forecast as float
inp = "\n".join(f"{a - 1800:.0f} {lat} {lon} 0 {float(b)!r} {float(c)!r} {float(d)!r} {float(e)!r}" for a, b, c, d, e in
                zip(t, f32(dni), f32(dhi), f32(temp), f32(wind))) + "\n"
host = np.array([[float(v) for v in l.split()] for l in subprocess.run([str(HERE / "chain_host")], input=inp,
                capture_output=True, text=True, check=True).stdout.split("\n") if l])
sp = pvlib.solarposition.get_solarposition(pd.to_datetime(t - 1800, unit="s", utc=True), lat, lon)
exact, _ = Y.pv_exact(dni, dhi, sp["apparent_zenith"].to_numpy(), sp["azimuth"].to_numpy(), temp, wind)
exact_kw = np.minimum(exact / 219.961 * kw * (1 - loss), inv)
host_kw = np.minimum(host[:, 2] / 220 * kw * (1 - loss), inv)
print(f"{len(h)} hours; board vs host build: max |diff| {np.abs(dev - host_kw).max():.2e} kW, zenith {np.abs(zen - host[:,0]).max():.4f} deg")
print(f"board vs pvlib: max |diff| {np.abs(dev - exact_kw).max():.3f} kW of {kw} kW; 48 h total {dev.sum():.2f} vs {exact_kw.sum():.2f} kWh")
