#!/usr/bin/env python3
"""Checks ../sky_logic.h on a desktop against PyEphem and against a second, independent
implementation of the go rule and the OVATION reader written here in Python.

    python3 -m venv venv && venv/bin/pip install ephem
    c++ -std=c++17 -O2 -o test_sky test_sky.cpp
    venv/bin/python check.py            # uses the live Open-Meteo and NOAA feeds
"""
import json, math, os, random, subprocess, sys, tempfile, time, urllib.request
import ephem

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.join(HERE, "test_sky")
SITES = {"Auckland": (-36.85, 174.76), "Wellington": (-41.29, 174.78), "Christchurch": (-43.53, 172.64),
         "Tekapo": (-44.00, 170.48), "Dunedin": (-45.87, 170.50), "Invercargill": (-46.41, 168.35),
         "Yorkshire Dales": (54.2, -2.1)}
random.seed(1)
fails = 0


def run(*args, stdin=None):
    return subprocess.run([BIN, *map(str, args)], input=stdin, capture_output=True, text=True, check=True).stdout.split()


def observer(lat, lon, t):
    o = ephem.Observer()
    o.lat, o.lon, o.elevation, o.pressure = str(lat), str(lon), 0, 0  # pressure 0 = no refraction
    o.date = ephem.Date(t / 86400.0 + 25567.5)  # Unix time -> Dublin Julian date
    return o


def sun_alt(lat, lon, t):
    return math.degrees(ephem.Sun(observer(lat, lon, t)).alt)


def moon_ref(lat, lon, t):
    m = ephem.Moon(observer(lat, lon, t))
    return math.degrees(m.alt), m.phase


def check(name, ok, detail):
    global fails
    fails += not ok
    print(("PASS " if ok else "FAIL ") + name + ": " + detail)


# 1 and 2: Sun and Moon against PyEphem, 3000 random moments from 2026 to 2030.
t0, t1 = 1767225600, 1893456000
worst_sun = worst_moon = worst_lit = 0
for _ in range(3000):
    lat, lon = random.choice(list(SITES.values()))
    t = random.randint(t0, t1)
    worst_sun = max(worst_sun, abs(float(run("sun", lat, lon, t)[0]) - sun_alt(lat, lon, t)))
    alt, lit = run("moon", lat, lon, t)
    ralt, rlit = moon_ref(lat, lon, t)
    worst_moon = max(worst_moon, abs(float(alt) - ralt))
    worst_lit = max(worst_lit, abs(int(lit) - rlit))
check("sun altitude", worst_sun < 0.05, f"worst error {worst_sun:.3f} deg over 3000 moments")
check("moon altitude", worst_moon < 0.6, f"worst error {worst_moon:.2f} deg")
check("moon percent lit", worst_lit < 2.0, f"worst error {worst_lit:.2f} points")


# 3: the go rule. Reference implementation: PyEphem for the Sun and Moon, plain loops for the runs.
def judge_ref(hours, now, lat, lon, min_h, max_cloud, dark_alt):
    """Returns the verdict tuple, or None when a Sun or Moon value sits too close to a
    threshold for two different ephemerides to be expected to agree."""
    dark = []
    for t, lo, mi, hi in hours:
        a, b = sun_alt(lat, lon, t), sun_alt(lat, lon, t + 3600)
        if min(abs(a - dark_alt), abs(b - dark_alt)) < 0.05:
            return None
        dark.append(t + 3600 > now and a < dark_alt and b < dark_alt)
    if True not in dark:
        return (0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    a = dark.index(True)
    b = a
    while b < len(hours) and dark[b]:
        b += 1
    clear = [max(lo, mi, hi // 2) <= max_cloud for _, lo, mi, hi in hours]
    best, best_len, i = -1, 0, a
    while i < b:
        j = i
        while j < b and clear[j]:
            j += 1
        if j - i > best_len:
            best, best_len = i, j - i
        i = j + 1
    out = [0, 0, b - a, best_len, hours[a][0], hours[b - 1][0] + 3600, 0, 0, 0, 0]
    if best_len:
        cf, ct = hours[best][0], hours[best + best_len - 1][0] + 3600
        lit = moon_ref(lat, lon, (cf + ct) / 2)[1]
        alts = [moon_ref(lat, lon, hours[k][0] + 1800)[0] for k in range(best, best + best_len)]
        if abs(lit - 50) < 2.5 or any(abs(x) < 0.6 for x in alts):
            return None
        up = sum(x > 0 for x in alts)
        go = best_len >= min_h
        out = [int(go), int(go and lit >= 50 and up * 2 > best_len), b - a, best_len, hours[a][0], hours[b - 1][0] + 3600,
               cf, ct, round(lit), up]
    return tuple(out)


def judge_cpp(hours, now, lat, lon, min_h, max_cloud, dark_alt):
    text = "".join(f"{t} {lo} {mi} {hi}\n" for t, lo, mi, hi in hours)
    return tuple(int(x) for x in run("judge", lat, lon, now, min_h, max_cloud, dark_alt, stdin=text))


def same(a, b):  # the lit percentage may differ by a point between the two ephemerides
    return a[:8] == b[:8] and abs(a[8] - b[8]) <= 2 and a[9] == b[9]


compared = skipped = bad = 0
for _ in range(1500):
    lat, lon = random.choice(list(SITES.values()))
    start = random.randint(t0, t1) // 3600 * 3600
    style = random.random()
    hours = []
    for i in range(36):
        if style < 0.3:
            c = [random.choice([0, 5, 20, 25, 26, 40, 100]) for _ in range(3)]
        elif style < 0.6:
            c = [random.choice([0, 0, 0, 10, 60]), random.choice([0, 0, 20, 30]), random.choice([0, 40, 50, 52, 100])]
        else:
            c = [0, 0, 0] if (i // random.choice([3, 5, 9])) % 2 else [random.randint(0, 100)] * 3
        hours.append((start + i * 3600, *c))
    now = start + random.randint(0, 3 * 3600)
    args = (hours, now, lat, lon, random.choice([1, 3, 3, 5]), random.choice([25, 25, 40]), random.choice([-18, -18, -12]))
    ref = judge_ref(*args)
    if ref is None:
        skipped += 1
        continue
    compared += 1
    got = judge_cpp(*args)
    if not same(got, ref):
        bad += 1
        if bad <= 3:
            print("  mismatch", args[1:], got, ref)
check("go rule, random forecasts", bad == 0 and compared > 1000,
      f"{compared} cases agree with the reference, {skipped} skipped as too close to a threshold" if bad == 0 else f"{bad} mismatches")


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "night-sky-check"})
    return urllib.request.urlopen(req, timeout=60).read()


def local(t):
    return time.strftime("%a %H:%M", time.localtime(t)) if t else "-"


os.environ["TZ"] = "Pacific/Auckland"
time.tzset()
now = int(time.time())
print(f"\nLive forecast, {time.strftime('%Y-%m-%d %H:%M %Z', time.localtime(now))} (times in NZ time):")
bad = 0
for name, (lat, lon) in SITES.items():
    d = json.loads(get(f"http://api.open-meteo.com/v1/forecast?latitude={lat}&longitude={lon}"
                       "&hourly=cloud_cover_low,cloud_cover_mid,cloud_cover_high&timeformat=unixtime&timezone=GMT&forecast_hours=36"))["hourly"]
    hours = list(zip(d["time"], d["cloud_cover_low"], d["cloud_cover_mid"], d["cloud_cover_high"]))
    for dark_alt in (-18, -12):
        got, ref = judge_cpp(hours, now, lat, lon, 3, 25, dark_alt), judge_ref(hours, now, lat, lon, 3, 25, dark_alt)
        if ref is not None and not same(got, ref):
            bad += 1
        go, moonlit, dark_h, clear_h, df, dt, cf, ct, pct, up = got
        print(f"  {name:16s} sun<{dark_alt}: dark {dark_h} h ({local(df)}-{local(dt)}), longest clear run {clear_h} h "
              f"({local(cf)}-{local(ct)}), Moon {pct}% up {up} h -> {'GO' if go else 'no'}{' (moonlit)' if moonlit else ''}"
              f"{'' if ref is not None else '  [reference skipped: near a threshold]'}")
check("go rule, live forecast", bad == 0, "matches the reference for every site" if bad == 0 else f"{bad} mismatches")


# 4: the OVATION scanner against json.loads, on the live file and on a made-up storm.
def ovation_ref(doc, lat, lon, reach=9, half=3):
    la0, lo0, here, pole = round(lat), round(lon) % 360, -1, -1
    for lo, la, v in doc["coordinates"]:
        dlon = (lo - lo0 + 540) % 360 - 180
        if abs(dlon) > half:
            continue
        if dlon == 0 and la == la0:
            here = v
        towards = la0 - la if la0 < 0 else la - la0
        if 0 <= towards <= reach:
            pole = max(pole, v)
    return here, pole, len(doc["coordinates"])


live = get("https://services.swpc.noaa.gov/json/ovation_aurora_latest.json")
doc = json.loads(live)
storm = {"Observation Time": "2026-01-01T00:00:00Z", "Forecast Time": "2026-01-01T00:45:00Z", "Data Format": "[Longitude, Latitude, Aurora]",
         "coordinates": [[lo, la, max(0, 95 - 12 * abs(abs(la) - 56) - (lo % 7))] for lo in range(360) for la in range(-90, 91)], "type": "MultiPoint"}
bad = n = 0
for label, blob, parsed in (("live", live, doc), ("made-up storm", json.dumps(storm).encode(), storm)):
    with tempfile.NamedTemporaryFile(suffix=".json", delete=False) as f:
        f.write(blob)
    for name, (lat, lon) in SITES.items():
        ref = ovation_ref(parsed, lat, lon)
        for chunk in (1, 7, 1460, 65536):
            n += 1
            bad += tuple(int(x) for x in run("ovation", lat, lon, chunk, f.name)) != ref
        print(f"  {label:14s} {name:16s} overhead {ref[0]}%, towards the pole {ref[1]}%")
    os.unlink(f.name)
print(f"  live file: {len(live)} bytes, observed {doc['Observation Time']}, forecast for {doc['Forecast Time']}")
check("OVATION scanner", bad == 0 and len(doc["coordinates"]) == 65160, f"{n} runs (4 chunk sizes) match json.loads, {len(doc['coordinates'])} grid points")

sys.exit(1 if fails else 0)
