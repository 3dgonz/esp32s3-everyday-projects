"""Test-set results in the paper's terms: frame accuracy, macro F1, recording-level accuracy
(softmax averaged over each test recording, its bird and noise frames as separate groups),
INT8 accuracy, errors involving noise, and the 70 % confidence rule.
Usage: python evaluate.py <data_dir> [width]"""
import os, sys, pickle, json
import numpy as np, pandas as pd, torch
from train import DSCNN, evaluate
from make_dataset import CLASSES
import quantize  # noqa: F401 (for unpickling)
d = sys.argv[1]; mult = float(sys.argv[2]) if len(sys.argv) > 2 else 1.0; seed = int(sys.argv[3]) if len(sys.argv) > 3 else 0
tag = f"x{mult:g}_s{seed}"
X = np.load(os.path.join(d, "feats.npy"), mmap_mode="r"); df = pd.read_csv(os.path.join(d, "frames.csv"))
y = df.label.map({c: i for i, c in enumerate(CLASSES)}).values
te = np.where(df.split == "test")[0]; NOISE = CLASSES.index("noise")
m = DSCNN(mult=mult); m.load_state_dict(torch.load(os.path.join(d, f"dscnn_{tag}.pt"), map_location="cpu"))
p = evaluate(m, X, te, y, "cpu"); pred = p.argmax(1); yt = y[te]
def macro_f1(yt, pr):
    f = []
    for k in range(len(CLASSES)):
        tp = np.sum((pr == k) & (yt == k)); fp = np.sum((pr == k) & (yt != k)); fn = np.sum((pr != k) & (yt == k))
        f.append(2 * tp / max(1, 2 * tp + fp + fn))
    return float(np.mean(f))
res = {"params": sum(q.numel() for q in m.parameters()), "test_frames": int(len(te)),
       "test_recordings": int(df.iloc[te].sound_id.nunique()),
       "frame_acc": float(np.mean(pred == yt)), "macro_f1": macro_f1(yt, pred)}
g = df.iloc[te].assign(grp=lambda t: t.sound_id.astype(str) + "_" + (t.label == "noise").map({True: "n", False: "b"}))
gp = {k: p[np.where(g.grp.values == k)[0]].mean(0) for k in g.grp.unique()}
gl = {k: y[te][np.where(g.grp.values == k)[0][0]] for k in g.grp.unique()}
res["groups"] = len(gp)
res["group_acc"] = float(np.mean([gp[k].argmax() == gl[k] for k in gp]))
bird_groups = [k for k in gp if k.endswith("_b")]
res["bird_recordings_correct"] = f"{sum(gp[k].argmax() == gl[k] for k in bird_groups)}/{len(bird_groups)}"
err = pred != yt
res["errors_involving_noise"] = float(np.mean((pred[err] == NOISE) | (yt[err] == NOISE))) if err.any() else 0.0
res["noise_called_bird"] = float(np.mean(pred[yt == NOISE] != NOISE))
res["bird_called_noise"] = float(np.mean(pred[yt != NOISE] == NOISE))
bp = (yt != NOISE) & (pred != NOISE)
res["species_right_when_bird_predicted_for_bird"] = float(np.mean(pred[bp] == yt[bp]))
conf = p.max(1)
res["mean_conf_correct"] = float(conf[~err].mean()); res["mean_conf_wrong"] = float(conf[err].mean()) if err.any() else None
gconf = np.array([gp[k].max() for k in gp]); gok = np.array([gp[k].argmax() == gl[k] for k in gp])
res["groups_passing_0.7"] = f"{int((gconf >= 0.7).sum())}/{len(gp)}"; res["acc_of_groups_passing_0.7"] = float(gok[gconf >= 0.7].mean())
qp = os.path.join(d, f"qmodel_{tag}.pkl")
if os.path.exists(qp):
    qm = pickle.load(open(qp, "rb")); rng = np.random.default_rng(3); sub = rng.choice(te, min(2000, len(te)), replace=False)
    res["int8_frame_acc"] = float(np.mean([qm.forward_q(qm.quant_input(X[i])).argmax() == y[i] for i in sub]))
    res["int8_frames"] = int(len(sub))
cm = np.zeros((len(CLASSES), len(CLASSES)), int)
for a, b in zip(yt, pred): cm[a, b] += 1
res["confusion"] = {CLASSES[i]: cm[i].tolist() for i in range(len(CLASSES))}
res["per_class_recall"] = {CLASSES[i]: round(float(cm[i, i] / max(1, cm[i].sum())), 3) for i in range(len(CLASSES))}
print(json.dumps({k: v for k, v in res.items() if k != "confusion"}, indent=1))
json.dump(res, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results", f"test_{tag}.json"), "w"), indent=1)
