"""Compare the C front-end + INT8 model (host/check_c.c, same headers as the sketch) with the
Python reference on test-set clips. Usage: python check_c.py <data_dir> [n_clips]"""
import os, sys, subprocess, pickle
import numpy as np, pandas as pd, soundfile as sf
import quantize  # noqa: F401 (for unpickling)
from features import features, N_SAMPLES, SR
from make_dataset import CLASSES
here = os.path.dirname(os.path.abspath(__file__))
d = sys.argv[1]; n = int(sys.argv[2]) if len(sys.argv) > 2 else 450
exe = os.path.join(d, "check_c")
subprocess.run(["cc", "-O2", "-ffp-contract=off", "-o", exe, os.path.join(here, "check_c.c"), "-lm"], check=True)
df = pd.read_csv(os.path.join(d, "frames.csv")); te = df[df.split == "test"].sample(n=min(n, (df.split == "test").sum()), random_state=5)
qm = pickle.load(open(os.path.join(d, "qmodel_deploy.pkl"), "rb"))
clips = []
for r in te.itertuples():
    a, _ = sf.read(os.path.join(d, r.path), dtype="int16"); s = int(round(r.start * SR)); x = a[s:s + N_SAMPLES]
    clips.append(np.pad(x, (0, N_SAMPLES - len(x))))
raw = np.stack(clips).astype("<i2").tobytes()
out = subprocess.run([exe], input=raw, capture_output=True, check=True).stdout
rec = 64 * 297 * 4 + 64 * 297 + len(CLASSES) * 4
assert len(out) == rec * len(clips)
fd, qd, same_cls, same_q, same_logit = [], [], 0, 0, 0
for i, x in enumerate(clips):
    b = out[i * rec:(i + 1) * rec]
    fc = np.frombuffer(b[:64 * 297 * 4], np.float32).reshape(64, 297)
    qc = np.frombuffer(b[64 * 297 * 4:64 * 297 * 5], np.uint8).reshape(64, 297)
    lc = np.frombuffer(b[64 * 297 * 5:], np.float32)
    fp = features(x)
    fd.append(np.abs(fc - fp).max() / max(1e-9, np.abs(fp).max()))
    qp = qm.quant_input(fp)
    qd.append(int((qp != qc).sum()))
    lp = qm.forward_q(qp); lq = qm.forward_q(qc.astype(np.int64))
    same_logit += np.array_equal(lq.astype(np.float32), lc)       # C model == Python model on the same input
    same_cls += lp.argmax() == lc.argmax()                         # end to end, C vs Python
print(f"clips {len(clips)}")
print(f"features: max relative difference {max(fd):.2e}, median {np.median(fd):.2e}")
print(f"quantised input: clips with any differing value {sum(1 for v in qd if v)}, max differing values in a clip {max(qd)} of {64*297}")
print(f"INT8 model, same input: logits bit-identical in {same_logit}/{len(clips)}")
print(f"end to end (C front-end + C model vs Python): same top class in {same_cls}/{len(clips)}")
