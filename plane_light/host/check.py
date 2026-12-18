"""Checks plane_logic.h against a separate Python version that uses proper WGS84 geometry.
usage: check.py <core binary> <folder of saved adsb.fi or adsb.lol replies>"""
import glob, json, math, random, subprocess, sys

core, folder = sys.argv[1:3]
random.seed(1)
A, F = 6378137.0, 1 / 298.257223563
E2 = F * (2 - F)

def ecef(lat, lon, h):
    la, lo = math.radians(lat), math.radians(lon)
    n = A / math.sqrt(1 - E2 * math.sin(la) ** 2)
    return (n + h) * math.cos(la) * math.cos(lo), (n + h) * math.cos(la) * math.sin(lo), (n * (1 - E2) + h) * math.sin(la)

def look(lat0, lon0, lat, lon, h):
    """East, north, up (km), elevation and bearing (degrees) on the real ellipsoid."""
    la, lo = math.radians(lat0), math.radians(lon0)
    d = [a - b for a, b in zip(ecef(lat, lon, h), ecef(lat0, lon0, 0))]
    e = -math.sin(lo) * d[0] + math.cos(lo) * d[1]
    n = -math.sin(la) * math.cos(lo) * d[0] - math.sin(la) * math.sin(lo) * d[1] + math.cos(la) * d[2]
    u = math.cos(la) * math.cos(lo) * d[0] + math.cos(la) * math.sin(lo) * d[1] + math.sin(la) * d[2]
    return e / 1000, n / 1000, math.degrees(math.atan2(u, math.hypot(e, n))), math.degrees(math.atan2(e, n)) % 360

def expected(path, lat0, lon0):
    out = {}
    for a in json.load(open(path))["ac"]:
        if "lat" not in a or "lon" not in a or a.get("alt_baro") == "ground": continue
        h = a.get("alt_geom", a.get("alt_baro"))
        if h is None or a.get("seen_pos", 0) > 30: continue
        v, tr = a.get("gs", 0) * 0.514444, math.radians(a.get("track", 0))
        climb = a.get("geom_rate", a.get("baro_rate", 0)) * 0.3048 / 60
        t = a.get("seen_pos", 0)
        lat = a["lat"] + v * math.cos(tr) * t / 111133
        lon = a["lon"] + v * math.sin(tr) * t / (111320 * math.cos(math.radians(a["lat"])))
        out[a["hex"][:7]] = look(lat0, lon0, lat, lon, max(0, h * 0.3048 + climb * t))
    return out

files = sorted(glob.glob(folder + "/*.json"))
jobs = []
for f in random.sample(files, min(60, len(files))):
    ac = [a for a in json.load(open(f))["ac"] if "lat" in a and a.get("alt_baro") != "ground"]
    if not ac: continue
    a = random.choice(ac)                       # stand somewhere within about 15 km of a real plane
    jobs.append((f, round(a["lat"] + random.uniform(-.13, .13), 4), round(a["lon"] + random.uniform(-.18, .18), 4)))
text = "".join(f"{f} {la} {lo} 0 0 1 90 30\n" for f, la, lo in jobs)
lines = subprocess.run([core], input=text, capture_output=True, text=True, check=True).stdout.splitlines()
i = seen = near = 0
worst_e = worst_b = worst_d = 0.0
for f, la, lo in jobs:
    want = expected(f, la, lo)
    n = int(lines[i].split()[1]); i += 1
    assert n == min(80, len(want)), (f, n, len(want))
    for _ in range(n):
        p = lines[i].split(); i += 1
        e, nn, el, be = want[p[0]]
        seen += 1
        if math.hypot(e, nn) > 30: continue     # only compare what the page shows and the light uses
        near += 1
        worst_d = max(worst_d, math.hypot(float(p[1]) - e, float(p[2]) - nn))
        if math.hypot(e, nn) > 0.5:
            worst_b = max(worst_b, abs((float(p[5]) - be + 180) % 360 - 180)); worst_e = max(worst_e, abs(float(p[4]) - el))
print(f"{len(jobs)} replies, {seen} aircraft parsed the same; {near} within 30 km: worst position {worst_d*1000:.0f} m, "
      f"elevation {worst_e:.2f} deg, bearing {worst_b:.2f} deg")
