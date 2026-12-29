"""Summarise many runs: last-50k win rate per run, mean, median, range.
usage: summary.py label file1 file2 ..."""
import sys, statistics as st
def last50(p):
    e = [tuple(map(int, l.split()[1:4])) for l in open(p, errors="replace") if l.startswith("EP ")]
    f = [x for x in e if x[0] <= 50000]; l = [x for x in e if x[0] > 450000]
    w = lambda s: 100 * sum(x[1] > x[2] for x in s) / len(s)
    return w(f), w(l)
r = [last50(p) for p in sys.argv[2:]]
L = sorted(x[1] for x in r)
print(f"{sys.argv[1]:14s} n={len(r)} first50k mean {st.mean(x[0] for x in r):.1f}%  last50k mean {st.mean(L):.1f}% median {st.median(L):.1f}% "
      f"min {L[0]:.0f}% max {L[-1]:.0f}%  runs>=90%: {sum(x>=90 for x in L)}/{len(L)}")
