"""A year (2025) of hourly Open-Meteo weather for five NZ cities through two chains:
  device: chain_host.c (NOAA sun position + the 30 KB KAN table + clamping), exactly as the sketch does it;
  pvlib:  the same physics as kan-lookup's pv_chain6 with pvlib's own sun position (SPA), no limits on the inputs.
Panel: 30 degree tilt facing north. Open-Meteo radiation is the mean of the hour before the time stamp, so
the sun is placed at the middle of that hour. Also: a 20 degree roof and a modern 400 W module, pvlib only."""
import json, subprocess
from pathlib import Path
import numpy as np, pandas as pd, pvlib
HERE = Path(__file__).resolve().parent
CITIES = {"Auckland": (-36.85, 174.76), "Hamilton": (-37.79, 175.28), "Wellington": (-41.29, 174.78),
          "Christchurch": (-43.53, 172.64), "Dunedin": (-45.87, 170.50)}
CEC = pvlib.pvsystem.retrieve_sam("CECMod")

def pv_exact(dni, dhi, zen, sun_az, t_air, wind, tilt=30.0, surf_az=0.0, module="Canadian_Solar_Inc__CS5P_220M",
             mtype="multisi"):
    up = zen < 90
    out = np.zeros(len(dni))
    dni, dhi, zen, sun_az, t_air, wind = (np.asarray(a, float)[up] for a in (dni, dhi, zen, sun_az, t_air, wind))
    ghi = dni * np.cos(np.radians(zen)) + dhi
    poa = pvlib.irradiance.get_total_irradiance(tilt, surf_az, zen, sun_az, dni, ghi, dhi, dni_extra=1361.0,
                                                model="haydavies", albedo=0.2)
    iam = pvlib.iam.physical(pvlib.irradiance.aoi(tilt, surf_az, zen, sun_az))
    p = pvlib.temperature.TEMPERATURE_MODEL_PARAMETERS["sapm"]["open_rack_glass_glass"]
    t_cell = pvlib.temperature.sapm_cell(poa["poa_global"], t_air, wind, **p)
    am = pvlib.atmosphere.get_absolute_airmass(pvlib.atmosphere.get_relative_airmass(zen, model="kastenyoung1989"))
    spec = pvlib.spectrum.spectral_factor_firstsolar(np.full_like(am, 1.5), am, module_type=mtype)
    eff = (np.nan_to_num(poa["poa_direct"]) * iam + np.nan_to_num(poa["poa_diffuse"])) * spec
    m = CEC[module]
    il, i0, rs, rsh, nn = pvlib.pvsystem.calcparams_cec(np.maximum(eff, 0.0), t_cell, m["alpha_sc"], m["a_ref"],
                                                        m["I_L_ref"], m["I_o_ref"], m["R_sh_ref"], m["R_s"], m["Adjust"])
    out[up] = np.nan_to_num(np.asarray(pvlib.pvsystem.singlediode(il, i0, rs, rsh, nn)["p_mp"], float))
    return out, m["STC"]

import sys
EXTRA = sys.argv[1:]

def main():
    subprocess.run(["cc", "-O2", "-ffp-contract=off", *EXTRA, "-o", str(HERE / "chain_host"), str(HERE / "chain_host.c"), "-lm"],
                   check=True)
    lines, total = [], {"n": 0}
    print(f"{'city':13s} {'hours':>5s} {'RMSE W':>7s} {'worst W':>7s} {'kWh pvlib':>9s} {'kWh device':>10s} {'diff':>6s} "
          f"{'June diff':>9s} {'20deg/30deg':>11s} {'400W/220W':>9s} {'sun err deg':>11s}")
    allerr = []
    for name, (lat, lon) in CITIES.items():
        h = json.loads((HERE / f"weather_{name}.json").read_text())["hourly"]
        df = pd.DataFrame(h).dropna()
        t_mid = df["time"].to_numpy(float) - 1800.0
        idx = pd.to_datetime(t_mid, unit="s", utc=True)
        sp = pvlib.solarposition.get_solarposition(idx, lat, lon)
        dni, dhi = df["direct_normal_irradiance"].to_numpy(), df["diffuse_radiation"].to_numpy()
        ta, wind = df["temperature_2m"].to_numpy(), df["wind_speed_10m"].to_numpy()
        exact, _ = pv_exact(dni, dhi, sp["apparent_zenith"].to_numpy(), sp["azimuth"].to_numpy(), ta, wind)
        inp = "\n".join(f"{t:.0f} {lat} {lon} 0 {a} {b} {c} {d}" for t, a, b, c, d in zip(t_mid, dni, dhi, ta, wind)) + "\n"
        r = subprocess.run([str(HERE / "chain_host")], input=inp, capture_output=True, text=True, check=True)
        dev = np.array([[float(v) for v in l.split()] for l in r.stdout.split("\n") if l])
        up = sp["apparent_zenith"].to_numpy() < 85
        zerr = np.abs(dev[up, 0] - sp["apparent_zenith"].to_numpy()[up]).max()
        aerr = np.abs((dev[up, 1] - sp["azimuth"].to_numpy()[up] + 180) % 360 - 180).max()
        day = (exact > 0) | (dev[:, 2] > 0)
        err = dev[:, 2] - exact
        allerr.append(err[day])
        june = idx.month == 6
        tilt20, _ = pv_exact(dni, dhi, sp["apparent_zenith"].to_numpy(), sp["azimuth"].to_numpy(), ta, wind, tilt=20)
        modern, stc = pv_exact(dni, dhi, sp["apparent_zenith"].to_numpy(), sp["azimuth"].to_numpy(), ta, wind,
                               module="Jinko_Solar_Co___Ltd_JKM400M_72HL_V", mtype="monosi")
        ke, kd = exact.sum() / 1000, dev[:, 2].sum() / 1000
        row = dict(city=name, hours=int(day.sum()), rmse=float(np.sqrt(np.mean(err[day] ** 2))),
                   worst=float(np.abs(err).max()), kwh_pvlib=ke, kwh_device=kd, diff_pct=100 * (kd / ke - 1),
                   june_diff_pct=100 * (dev[june, 2].sum() / exact[june].sum() - 1),
                   tilt20_pct=100 * (tilt20.sum() / exact.sum() - 1), tilt20_june_pct=100 * (tilt20[june].sum() / exact[june].sum() - 1),
                   modern_pct=100 * ((modern.sum() / stc) / (exact.sum() / 219.961) - 1),
                   zen_err=float(zerr), az_err=float(aerr))
        lines.append(row)
        print(f"{name:13s} {row['hours']:5d} {row['rmse']:7.3f} {row['worst']:7.2f} {ke:9.1f} {kd:10.1f} {row['diff_pct']:+5.2f}% "
              f"{row['june_diff_pct']:+8.2f}% {row['tilt20_pct']:+6.1f}% ({row['tilt20_june_pct']:+.0f}% Jun) "
              f"{row['modern_pct']:+6.1f}% {zerr:.3f}/{aerr:.3f}")
    e = np.concatenate(allerr)
    print(f"all cities: {len(e)} daylight hours, RMSE {np.sqrt(np.mean(e**2)):.3f} W, 99th pct |err| {np.percentile(np.abs(e), 99):.2f} W")
    (HERE / "nz_year.json").write_text(json.dumps(lines, indent=1))


if __name__ == "__main__":
    main()
