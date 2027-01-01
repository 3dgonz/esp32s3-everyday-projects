"""Tables from study.py's results.json.  usage: python summarise.py results.json > summary.md"""
import sys, json, collections, statistics as st
R = json.load(open(sys.argv[1]))
def agg(rows, key):
    return st.mean(key(r) for r in rows)
def sums(rows, tau):
    tp = sum(r[tau]["tp"] for r in rows); fp = sum(r[tau]["fp"] for r in rows)
    fn = sum(r[tau]["fn"] for r in rows); tn = sum(r[tau]["tn"] for r in rows)
    return tp / (tp + fn), fp / (fp + tn), (tp + tn) / (tp + tn + fp + fn)
kinds = ["paper", "svdd", "lopo", "random", "mean"]
names = {"paper": "paper's loss as written", "svdd": "fixed (Deep SVDD)", "lopo": "fixed, pump not in training",
         "random": "untrained network", "mean": "no network (raw features)"}
print("## Float models, mean over 5 seeds x 4 pumps\n")
for snr in ["6", "0", "-6"]:
    print(f"### {snr} dB\n")
    print("| encoder | AUC | recall / false alarms (ours: 1.5 x max) | recall / false alarms (eq. 4: 95th pct) | acc, fixed 0.7 | acc, continual (ours) |")
    print("|---|---|---|---|---|---|")
    for k in kinds:
        rows = [r for r in R if r["snr"] == snr and r["kind"] == k and r["precision"] == "float"]
        if not rows: continue
        a = agg(rows, lambda r: r["auc"])
        rd, fd, _ = sums(rows, "dev"); r9, f9, _ = sums(rows, "pct95")
        _, _, a7 = sums(rows, "fixed0.7"); _, _, ac = sums(rows, "continual_dev")
        print(f"| {names[k]} | {a:.3f} | {rd:.0%} / {fd:.1%} | {r9:.0%} / {f9:.1%} | {a7:.1%} | {ac:.1%} |")
    print()
print("## Per pump, fixed (Deep SVDD), float, AUC mean (min-max) over 5 seeds\n")
print("| pump | 6 dB | 0 dB | -6 dB | 6 dB recall / false alarms (ours) |")
print("|---|---|---|---|---|")
for pu in ["00", "02", "04", "06"]:
    cells = []
    for snr in ["6", "0", "-6"]:
        a = [r["auc"] for r in R if r["snr"] == snr and r["kind"] == "svdd" and r["pump"] == pu and r["precision"] == "float"]
        cells.append(f"{st.mean(a):.3f} ({min(a):.2f}-{max(a):.2f})")
    rows = [r for r in R if r["snr"] == "6" and r["kind"] == "svdd" and r["pump"] == pu and r["precision"] == "float"]
    rd, fd, _ = sums(rows, "dev")
    print(f"| {pu} | " + " | ".join(cells) + f" | {rd:.0%} / {fd:.1%} |")
print("\n## int8 (the board's numbers, via msm_host) against float, seed 0\n")
print("| encoder | SNR | pump | AUC float | AUC int8 | same decisions (ours) |")
print("|---|---|---|---|---|---|")
for r in R:
    if r["precision"] != "int8": continue
    f = [x for x in R if x["precision"] == "float" and all(x[k] == r[k] for k in ("snr", "seed", "pump", "kind"))][0]
    same = all(f["dev"][k] == r["dev"][k] for k in ("tp", "fp", "fn", "tn"))
    print(f"| {r['kind']} | {r['snr']} | {r['pump']} | {f['auc']:.3f} | {r['auc']:.3f} | {'yes' if same else 'no: ' + str(f['dev']['tp']) + '/' + str(f['dev']['fp']) + ' vs ' + str(r['dev']['tp']) + '/' + str(r['dev']['fp'])} |")
print("\n## Distance scale (median distance of training windows to their centroid)\n")
for k in kinds:
    v = [r["train_dist_median"] for r in R if r["kind"] == k and r["precision"] == "float"]
    print(f"- {names[k]}: {st.median(v):.3g}")
