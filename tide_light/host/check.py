#!/usr/bin/env python3
"""Second implementation of tide_logic.h in Python, to catch mistakes in the first.
  c++ -std=c++17 -O2 -o check check.cpp && python3 check.py data/linz/*.csv"""
import bisect, csv, math, os, random, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta
from zoneinfo import ZoneInfo
NZ, HERE = ZoneInfo("Pacific/Auckland"), os.path.dirname(os.path.abspath(__file__))

def turns(files):
    out = []
    for f in files:
        for r in csv.reader(open(f, encoding="utf-8-sig")):
            if not r[0].strip().isdigit() or len(r) < 5 or not r[2].isdigit(): continue
            for i in range(4, len(r) - 1, 2):
                if not r[i].strip(): continue
                hh, mm = map(int, r[i].split(":"))
                options = [datetime(int(r[3]), int(r[2]), int(r[0]), hh, mm, tzinfo=NZ, fold=k).timestamp() for k in (0, 1)]
                t = min(options, key=lambda o: abs(o - out[-1][0] - 6.2 * 3600)) if out else options[0]
                out.append((int(t), float(r[i + 1])))
    return out

def height(v, t):
    i = bisect.bisect_right(v, (t, 1e9)) - 1
    (t1, h1), (t2, h2) = v[i], v[i + 1]
    A = math.pi * ((t - t1) / (t2 - t1) + 1)             # as printed in the almanac
    return h1 + (h2 - h1) * (math.cos(A) + 1) / 2

def run(mode, files, args=(), stdin=""):
    return subprocess.run([HERE + "/check", mode, *files, *map(str, args)], input=stdin, capture_output=True, text=True, check=True).stdout.split("\n")[:-1]

def port(name_files):
    name, files = name_files
    rnd, v = random.Random(name), turns(files)
    theirs = [(int(a), float(b)) for a, b in (l.split() for l in run("turns", files))]
    gaps = [(b[0] - a[0]) / 3600 for a, b in zip(v, v[1:])]
    bad_turns = sum(a != b for a, b in zip(v, theirs)) + abs(len(v) - len(theirs))
    ts = [rnd.randrange(v[0][0], v[-1][0] - 9 * 86400) for _ in range(2000)]
    worst_h = max(abs(height(v, t) - float(x)) for t, x in zip(ts, run("height", files, stdin="\n".join(map(str, ts)))))
    # Good times: step through a week minute by minute and see when the rule holds inside the hours we're up.
    worst_w = checked = wrong = 0
    levels = sorted(h for _, h in v)
    for _ in range(6):
        above, lev = rnd.random() < .5, round(rnd.uniform(levels[len(v) // 10], levels[-len(v) // 10]), 1)
        a, b = rnd.choice([(6, 21), (8, 18), (0, 24)])
        starts = rnd.sample(ts, 4)
        for t0, line in zip(starts, run("times", files, ["above" if above else "below", lev, a, b], "\n".join(map(str, starts)))):
            mine, since = [], None
            day0 = datetime.fromtimestamp(t0, NZ).replace(hour=0, minute=0, second=0)
            t = int(day0.timestamp()); last = int((day0 + timedelta(days=7)).timestamp())
            while t <= last:
                hr = datetime.fromtimestamp(t, NZ).hour
                ok = t < last and t >= v[0][0] and a <= hr < b and ((height(v, t) >= lev) if above else (height(v, t) <= lev))
                new_day = datetime.fromtimestamp(t, NZ).strftime("%H:%M") == "00:00"
                if since is not None and (not ok or new_day): mine.append((since, t)); since = None
                if ok and since is None: since = t
                t += 60
            # Every spell of 22 minutes or more must appear in both lists (the sketch drops those under 20).
            got = [tuple(map(int, w.split("-"))) for w in line.split()[1:]]
            long = lambda L: [x for x in L if x[1] - x[0] >= 1320 and x[1] > t0 + 60]
            gap = lambda x, L: min([max(abs(x[0] - y[0]), abs(x[1] - y[1])) for y in L] or [9e9])
            checked += len(long(mine))
            off = max([gap(m, got) for m in long(mine)] + [gap(g, mine) for g in long(got)] + [0])
            if off > 61: wrong += 1
            else: worst_w = max(worst_w, off)
    return name, len(v), bad_turns, worst_h, checked, wrong, worst_w, sum(not 5 <= g <= 7 for g in gaps), min(gaps), max(gaps)

if __name__ == "__main__":
    ports = {}
    for f in sorted(sys.argv[1:]): ports.setdefault(os.path.basename(f).rsplit("_", 1)[0], []).append(f)
    with ThreadPoolExecutor(4) as ex: res = list(ex.map(port, ports.items()))
    print("port, turns, turns that differ, worst height gap m, spells checked, weeks that differ, worst edge gap s, gaps outside 5-7 h, shortest, longest h")
    for r in res: print(*[f"{x:.4f}" if isinstance(x, float) else x for x in r], sep=", ")
    n = [sum(r[k] for r in res) for k in (1, 2, 4, 5, 7)]
    print(f"TOTAL {len(res)} ports: {n[0]} turns, {n[1]} differ; worst height gap {max(r[3] for r in res):.4f} m; {n[2]} spells, {n[3]} weeks differ, worst edge {max(r[6] for r in res)} s; {n[4]} gaps outside 5-7 h")
