"""Is it just louder? AUC of a loudness-only detector on the same clips as study.py (seed 0):
score = largest |log(rms / commissioning rms)| over 3-second runs (the same vote as the detector).
usage: python loudness_check.py WORK_DIR"""
import sys, json, pathlib
import numpy as np
work = pathlib.Path(sys.argv[1])
def auc(s, y):
    o = np.argsort(s); r = np.empty(len(s)); r[o] = np.arange(1, len(s) + 1)
    p = y.sum(); return float((r[y == 1].sum() - p * (p + 1) / 2) / (p * (len(y) - p)))
print("| pump | 6 dB | 0 dB | -6 dB |\n|---|---|---|---|")
res = {}
for snr in ["6", "0", "-6"]:
    meta = json.loads((work / f"pump_{snr}dB.json").read_text())
    pcm = np.memmap(work / f"pump_{snr}dB.pcm", dtype="<i2", mode="r").reshape(len(meta), 10, 16000)
    lab = np.array([m["label"] for m in meta]); pid = np.array([m["pump"] for m in meta])
    rng = np.random.default_rng(1000)
    for pu in sorted(set(pid)):
        normal = rng.permutation(np.where((pid == pu) & (lab == 0))[0]); fault = np.where((pid == pu) & (lab == 1))[0]
        test = np.concatenate([fault, normal[:len(fault)]]); cal = normal[len(fault):len(fault) + 3]
        rms = lambda idx: np.sqrt((pcm[idx].astype(np.float64) ** 2).mean(-1))
        ref = np.log(rms(cal).mean()); d = np.abs(np.log(rms(test)) - ref)
        vs = np.max(np.minimum(np.minimum(d[:, :-2], d[:, 1:-1]), d[:, 2:]), axis=1)
        res.setdefault(pu, {})[snr] = auc(vs, lab[test])
for pu, v in res.items():
    print(f"| {pu} | " + " | ".join(f"{v[s]:.3f}" for s in ["6", "0", "-6"]) + " |")
