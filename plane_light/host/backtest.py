"""Replays recorded aircraft positions and asks: did the light warn before the plane was overhead?
usage: backtest.py <core binary> <folder of replies named <unix time>.json> <lat> <lon> <radius km> <homes> [lead] [minElev]"""
import glob, json, math, os, random, statistics as st, subprocess, sys
from collections import defaultdict
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

core, folder, LAT, LON, RAD, HOMES = sys.argv[1], sys.argv[2], *map(float, sys.argv[3:6]), int(sys.argv[6])
LEAD, ELEV = (int(sys.argv[7]) if len(sys.argv) > 7 else 90), (float(sys.argv[8]) if len(sys.argv) > 8 else 30)
files = sorted(glob.glob(folder + "/*.json"))
T = [float(os.path.basename(f)[:-5]) for f in files]
start, end = T[0], T[-1]

tracks = defaultdict(dict)          # what the planes really did: every position fix, by the time it was measured
for f, t in zip(files, T):
    for a in json.load(open(f))["ac"]:
        if "lat" not in a or a.get("alt_baro") == "ground": continue
        h = a.get("alt_geom", a.get("alt_baro"))
        if h is None or a.get("seen_pos", 99) > 30: continue
        tracks[a["hex"][:7]][round(t - a["seen_pos"], 1)] = (a["lat"], a["lon"], h * .0003048)

def seconds(tr):                    # straight lines between fixes, no guessing across gaps over 30 s
    ks = sorted(tr); out = {}
    for a, b in zip(ks, ks[1:]):
        if not 0 < b - a <= 30: continue
        for s in range(math.ceil(a - start), math.floor(b - start) + 1):
            w = (s + start - a) / (b - a)
            out[s] = tuple(p + (q - p) * w for p, q in zip(tr[a], tr[b]))
    return out
TRUTH = {h: seconds(tr) for h, tr in tracks.items() if len(tr) > 3}

def runs(ss, gap):
    out = []
    for s in sorted(ss):
        if out and s - out[-1][1] <= gap: out[-1][1] = s
        else: out.append([s, s])
    return out

def one(home):
    la, lo = home; cos = math.cos(math.radians(la)); tan = math.tan(math.radians(ELEV))
    text = "".join(f"{f} {la} {lo} 0 {min(59, max(0, int((T[i+1] if i+1 < len(T) else t) - t) - 1))} 1 {LEAD} {ELEV}\n" for i, (f, t) in enumerate(zip(files, T)))
    alerts, i = defaultdict(set), -1
    for l in subprocess.run([core], input=text, capture_output=True, text=True).stdout.splitlines():
        if l.startswith("planes"): i += 1; continue
        p = l.split()
        if int(p[7]) >= 0: alerts[p[0]].add(round(T[i] - start) + int(p[11]))
    leads, missed, false, good = [], 0, [], 0
    for h, tr in TRUTH.items():
        up, peak = [], {}
        for s, (a, b, z) in tr.items():
            d = math.hypot((b - lo) * 111.320 * cos, (a - la) * 111.133)
            if d * tan < 20: peak[s] = math.degrees(math.atan2(z, d))
            if z >= d * tan: up.append(s)
        real, warn = runs(up, 20), runs(alerts.get(h, ()), 12)
        for a, b in real:
            if not all(s in tr for s in range(a - LEAD - 10, a)): continue     # only score passes we saw coming from the start
            hit = [w for w in warn if w[0] <= a and w[1] >= a - 3]
            if hit and a - hit[0][0] > 0: leads.append(a - hit[0][0])
            else: missed += 1
        for a, b in warn:
            if not all(s in tr for s in range(a, b + LEAD, 5)): continue
            if any(x <= b + 15 and y >= a for x, y in real): good += 1
            else: false.append((b - a + 1, max(peak.get(s, 0) for s in range(a, b + LEAD))))
    return leads, missed, false, good

if __name__ == "__main__":
    random.seed(7); homes = []
    while len(homes) < HOMES:
        e, n = random.uniform(-RAD, RAD), random.uniform(-RAD, RAD)
        if math.hypot(e, n) < RAD: homes.append((round(LAT + n / 111.133, 4), round(LON + e / 111.32 / math.cos(math.radians(LAT)), 4)))
    with Pool(6) as pool: res = pool.map(one, homes)
    leads = [x for r in res for x in r[0]]; missed = sum(r[1] for r in res); false = [x for r in res for x in r[2]]; good = sum(r[3] for r in res)
    n = len(leads) + missed
    print(f"{(end-start)/60:.0f} min, {len(files)} replies, {len(TRUTH)} aircraft, {HOMES} homes, warn {LEAD} s ahead at {ELEV:.0f} deg")
    if n:
        q = sorted(leads)
        print(f"real passes {n}; warned before {len(leads)} ({100*len(leads)/n:.1f}%); no warning {missed}")
        print(f"warning time: median {st.median(q):.0f} s, shortest tenth under {q[len(q)//10]} s; 60 s or more for {100*sum(x>=60 for x in q)/n:.0f}% of passes")
    if good + len(false):
        print(f"alerts {good+len(false)}: real {good}, false {len(false)} ({100*len(false)/(good+len(false)):.0f}%)", end="")
        if false: print(f"; false ones lasted a median {st.median(x[0] for x in false):.0f} s and the plane peaked at a median {st.median(x[1] for x in false):.0f} deg")
        else: print()
