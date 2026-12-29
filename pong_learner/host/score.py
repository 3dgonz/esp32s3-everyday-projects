"""Win rate in the first and last 50,000 steps, and per 10,000-step bin,
the way Appendix E.5 of the paper reports it. Usage: score.py run1.txt [run2.txt ...]
Reads lines 'EP <end_step> <scored> <conceded>' (desktop) or the board's log."""
import sys, re

def episodes(path):
    out = []
    for line in open(path, errors="replace"):
        m = re.match(r"\s*EP\s+(\d+)\s+(\d+)\s+(\d+)", line)
        if m:
            out.append(tuple(int(x) for x in m.groups()))
    return out

def rate(eps, lo, hi):
    sel = [e for e in eps if lo < e[0] <= hi]
    return (sum(1 for e in sel if e[1] > e[2]) / len(sel) if sel else float("nan")), len(sel)

runs = [episodes(p) for p in sys.argv[1:]]
first = [rate(e, 0, 50000) for e in runs]
last = [rate(e, 450000, 500000) for e in runs]
for p, e, f, l in zip(sys.argv[1:], runs, first, last):
    pts = [x for x in e if x[0] > 450000]
    margin = sum(x[1] - x[2] for x in pts) / len(pts) if pts else float("nan")
    print(f"{p}: games {len(e)}, first 50k win {f[0]*100:.1f}% ({f[1]} games), last 50k win {l[0]*100:.1f}% ({l[1]} games), last 50k mean score margin {margin:+.1f}")
if len(runs) > 1:
    mf = sum(f[0] for f in first) / len(first); ml = sum(l[0] for l in last) / len(last)
    print(f"mean over {len(runs)} runs: first 50k {mf*100:.1f}%, last 50k {ml*100:.1f}%")
    bins = []
    for b in range(0, 500000, 10000):
        rs = [rate(e, b, b + 10000)[0] for e in runs]
        rs = [r for r in rs if r == r]
        bins.append(sum(rs) / len(rs) if rs else float("nan"))
    print("per 10k bin (mean of runs):", " ".join(f"{x*100:.0f}" for x in bins))
