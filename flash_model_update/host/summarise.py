"""Table of the comparison in comparison.jsonl: accuracy averaged over the updates that add digits (4 and 5),
as in Table III of arXiv:2612.48998, with 95 % bootstrap intervals over seeds.

  python3 summarise.py <results folder>
"""
import json, sys
import numpy as np

rows = [json.loads(l) for l in open(sys.argv[1] + "/comparison.jsonl")]
seeds = sorted({r["seed"] for r in rows})
methods = ["inplace", "rounding", "auxonly", "full"]
rng = np.random.default_rng(0)


def per_seed(m, key, updates):
    return np.array([np.mean([r[key] for r in rows if r["seed"] == s and r["method"] == m and r["update"] in updates]) for s in seeds])


def ci(x):
    b = [rng.choice(x, len(x)).mean() for _ in range(10000)]
    return np.percentile(b, 2.5), np.percentile(b, 97.5)


print(f"{len(seeds)} seeds, 5 updates each\n")
print(f"{'method':<10} {'all seen %':>11} {'current %':>10} {'all, upd 1-5':>12} {'changed':>8} {'download KB':>12} {'erased blocks/seq':>18}")
for m in methods:
    a, c = per_seed(m, "all_seen", {4, 5}), per_seed(m, "current", {4, 5})
    a15 = per_seed(m, "all_seen", {1, 2, 3, 4, 5})
    ch = per_seed(m, "changed", {1, 2, 3, 4, 5})
    dl = per_seed(m, "download", {1, 2, 3, 4, 5}) / 1024
    er = np.array([sum(r["erase_blocks"] for r in rows if r["seed"] == s and r["method"] == m) for s in seeds])
    print(f"{m:<10} {a.mean():>11.2f} {c.mean():>10.2f} {a15.mean():>12.2f} {ch.mean():>8.0f} {dl.mean():>12.1f} {er.mean():>18.1f}")
print("\nInPlace minus each method, all seen data, updates 4-5 (95 % bootstrap interval over seeds):")
for m in ["full", "rounding", "auxonly"]:
    d = per_seed("inplace", "all_seen", {4, 5}) - per_seed(m, "all_seen", {4, 5})
    lo, hi = ci(d)
    print(f"  vs {m:<9} {d.mean():+.2f} points ({lo:+.2f} to {hi:+.2f})")
bad = [r for r in rows if r["method"] == "inplace" and (not r["only_clears"] or r["erase_blocks"])]
print("\nInPlace updates that would set a bit or need an erase:", len(bad))
