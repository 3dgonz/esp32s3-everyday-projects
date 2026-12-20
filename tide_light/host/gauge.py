#!/usr/bin/env python3
"""How far does the real sea stray from the tide table? Compares the sketch's maths with GeoNet's coastal
gauges for 2026. Gauge zero isn't the table's zero, and at Auckland and Napier it wanders by about half a
metre over the year, so each month's middle difference is taken out first. That also hides any slow change in
the sea itself. Gisborne's gauge
jumped by several metres in 2026, so it isn't used.
  python3 gauge.py data/linz data/gauge"""
import glob, json, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
HERE = os.path.dirname(os.path.abspath(__file__))
PAIRS = {"AUCT": "Auckland", "WLGT": "Wellington", "TAUT": "Tauranga", "TPTT": "Port_Taranaki", "NAPT": "Napier",
         "OTAT": "Port_Chalmers", "MNKT": "Paratutae_Island", "CPIT": "Castlepoint", "JBTT": "Jackson_Bay"}
linz, gauge = sys.argv[1:3]
pct = lambda v, p: sorted(v)[min(len(v) - 1, int(p * len(v)))]

import warnings; warnings.filterwarnings('ignore', category=DeprecationWarning)
def station(code):
    table = [f"{linz}/{PAIRS[code]}_{y}.csv" for y in (2026, 2027)]
    obs = {}
    for f in sorted(glob.glob(f"{gauge}/{code}_*.json")):
        try: series = json.load(open(f))
        except ValueError: continue
        for s in series:
            if not isinstance(s, dict): continue
            for d in s.get("data", []):
                if d["val"] is not None: obs[int(datetime.fromisoformat(d["ts"].replace("Z", "+00:00")).timestamp())] = d["val"]
    ts = sorted(obs)
    out = subprocess.run([HERE + "/check", "height", *table], input="\n".join(map(str, ts)), capture_output=True, text=True).stdout.split()
    both = [(t, obs[t], float(h)) for t, h in zip(ts, out) if h != "nan"]
    month = lambda t: datetime.utcfromtimestamp(t).month
    by = {}
    for t, o, p in both: by.setdefault(month(t), []).append(o - p)
    zero = {m: pct(v, .5) for m, v in by.items()}
    both = [(t, o - zero[month(t)], p) for t, o, p in both]
    size = [abs(o - p) for _, o, p in both]
    worst = max(both, key=lambda b: abs(b[1] - b[2]))
    # Timing: the top (or bottom) of the measured curve, smoothed over 25 minutes, near each predicted turn.
    level = {t: o for t, o, _ in both}
    turns = [l.split() for l in subprocess.run([HERE + "/check", "turns", *table], capture_output=True, text=True).stdout.splitlines()]
    late = []
    for k in range(1, len(turns) - 1):
        t, h = int(turns[k][0]), float(turns[k][1])
        high = h > float(turns[k - 1][1])
        best = None
        for q in range(t // 300 * 300 - 5400, t + 5401, 300):
            near = [level.get(q + j * 300) for j in range(-2, 3)]
            if None in near: best = None; break
            m = sum(near) / 5
            if best is None or (m > best[0] if high else m < best[0]): best = (m, q)
        if best: late.append((best[1] - t) / 60)
    return code, PAIRS[code], len(both), pct(size, .5), pct(size, .95), abs(worst[1] - worst[2]), worst[1] - worst[2], \
        datetime.fromtimestamp(worst[0]).strftime("%d %b %H:%M"), len(late), pct([abs(x) for x in late], .5), pct([abs(x) for x in late], .95), pct(late, .5)

with ThreadPoolExecutor(4) as ex:
    print("gauge, table, readings, typical gap m, 95% within m, worst m, signed, when (NZ), turns, typical time gap min, 95% within min, median late min")
    for r in ex.map(station, PAIRS): print(*[f"{x:.2f}" if isinstance(x, float) else x for x in r], sep=", ")
