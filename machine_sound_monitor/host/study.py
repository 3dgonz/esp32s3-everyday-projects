"""Reproduce the detector of Zewail et al. (arXiv:2611.15465) on the pump recordings of the
MIMII dataset (Purohit et al. 2019, CC BY-SA 4.0) and compare it with simpler options.

Features come from the C front end (extract.py), so they are the board's features.
For every noise level (6, 0, -6 dB), seed and pump (MIMII ids 00, 02, 04, 06):
  * test clips: every faulty clip of that pump plus as many of its normal clips
  * 3 normal clips (30 one-second windows) are the "commissioning" audio the board hears
    after you press the button, 3 more set the 'dev' threshold; the rest train the encoder
  * encoders: 'paper'  - Dense(64,ReLU)-Dense(32), loss = mean 1/2 ||f(x) - p||^2 with p the
                         batch centroid, exactly as eq. (2)-(3) are written
              'svdd'   - same shape, no biases, fixed centre from the untrained net
                         (Deep SVDD, Ruff et al. 2018), our fix for the collapse of 'paper'
              'lopo'   - 'svdd' trained on the other three pumps only (a new pump it never heard)
              'random' - the untrained network (is training doing anything?)
              'mean'   - no network: distance of the raw 2107 features to their mean
  * prototype on the board: eq. (5) over the 30 commissioning windows
  * thresholds: eq. (4) 95th percentile of training distances; Table I's fixed 0.7;
                'dev' (ours) = 1.5 x the largest distance over 30 more commissioning windows
  * a clip (10 windows) is anomalous if 3 windows in a row exceed tau (Algorithm 1)
usage: python study.py WORK_DIR OUT_DIR [--seeds 5] [--snrs 6,0,-6] [--export]
"""
import sys, json, pathlib, argparse, subprocess
import numpy as np, torch

ap = argparse.ArgumentParser()
ap.add_argument("work"); ap.add_argument("out")
ap.add_argument("--seeds", type=int, default=5)
ap.add_argument("--snrs", default="6,0,-6")
ap.add_argument("--epochs", type=int, default=30)
ap.add_argument("--export", action="store_true", help="also write int8 models and check them with msm_host")
args = ap.parse_args()
WORK, OUT = pathlib.Path(args.work), pathlib.Path(args.out)
OUT.mkdir(parents=True, exist_ok=True)
HOST = pathlib.Path(__file__).resolve().parent / "msm_host"
NF, W = 2107, 10
torch.set_num_threads(4)

def load(snr):
    meta = json.loads((WORK / f"pump_{snr}dB.json").read_text())
    f = np.fromfile(WORK / f"pump_{snr}dB.f32", dtype="<f4").reshape(-1, NF)
    assert all(x["secs"] == W for x in meta) and len(f) == W * len(meta)
    return meta, f.reshape(len(meta), W, NF)

class Enc(torch.nn.Module):
    def __init__(self, bias):
        super().__init__()
        self.l1 = torch.nn.Linear(NF, 64, bias=bias)
        self.l2 = torch.nn.Linear(64, 32, bias=bias)
    def forward(self, x):
        return self.l2(torch.relu(self.l1(x)))

def train(kind, X, seed):
    torch.manual_seed(seed)
    net = Enc(bias=(kind == "paper"))
    if kind == "random":
        return net
    Xt = torch.from_numpy(X)
    opt = torch.optim.Adam(net.parameters(), lr=1e-3, weight_decay=1e-6 if kind == "svdd" else 0.0)
    if kind == "svdd":
        with torch.no_grad():
            c = net(Xt).mean(0)
            c[(c.abs() < 0.1) & (c < 0)] = -0.1   # Ruff et al.: keep the centre away from 0
            c[(c.abs() < 0.1) & (c >= 0)] = 0.1
    g = torch.Generator().manual_seed(seed)
    for ep in range(args.epochs):
        perm = torch.randperm(len(Xt), generator=g)
        for i in range(0, len(Xt), 256):
            z = net(Xt[perm[i:i + 256]])
            if kind == "paper":
                p = z.mean(0)                       # eq. (2), batch centroid
                loss = 0.5 * ((z - p) ** 2).sum(1).mean()   # eq. (3)
            else:
                loss = ((z - c) ** 2).sum(1).mean()
            opt.zero_grad(); loss.backward(); opt.step()
    return net

def embed(net, X):
    with torch.no_grad():
        return net(torch.from_numpy(X.reshape(-1, NF))).numpy().reshape(*X.shape[:-1], -1)

def device_proto(E):              # eq. (5)
    p = E[0].copy()
    for e in E[1:]:
        p = 0.5 * (e + p)
    return p

def vote_score(d):                 # smallest tau at which the 3-in-a-row rule does NOT fire
    return np.max(np.minimum(np.minimum(d[:, :-2], d[:, 1:-1]), d[:, 2:]), axis=1)

def auc(score, y):
    o = np.argsort(score, kind="mergesort"); r = np.empty(len(score)); r[o] = np.arange(1, len(score) + 1)
    # average ranks for ties
    s = score[o]; i = 0
    while i < len(s):
        j = i
        while j + 1 < len(s) and s[j + 1] == s[i]: j += 1
        r[o[i:j + 1]] = (i + j + 2) / 2; i = j + 1
    npos, nneg = y.sum(), (1 - y).sum()
    return float((r[y == 1].sum() - npos * (npos + 1) / 2) / (npos * nneg))

def metrics(flag, y):
    tp = int((flag & (y == 1)).sum()); tn = int((~flag & (y == 0)).sum())
    fp = int((flag & (y == 0)).sum()); fn = int((~flag & (y == 1)).sum())
    prec = tp / (tp + fp) if tp + fp else 0.0; rec = tp / (tp + fn)
    return {"acc": (tp + tn) / len(y), "prec": prec, "rec": rec,
            "f1": 2 * prec * rec / (prec + rec) if prec + rec else 0.0, "tp": tp, "tn": tn, "fp": fp, "fn": fn}

def continual(Etest, p0, tau, order, alpha=0.1):   # eq. (6), test clips streamed in random order
    p = p0.copy(); flags = np.zeros(len(Etest), bool)
    for ci in order:
        streak = 0
        for e in Etest[ci]:
            d = np.linalg.norm(e - p)
            streak = streak + 1 if d > tau else 0
            flags[ci] |= streak >= 3
            if d <= tau:
                p = (1 - alpha) * p + alpha * e
    return flags

def evaluate(Etrain, Ecal, Echk, Etest, y, dom, rng):
    ptrain = Etrain.reshape(-1, Etrain.shape[-1]).mean(0)
    dtrain = np.linalg.norm(Etrain.reshape(-1, Etrain.shape[-1]) - ptrain, axis=1)
    p = device_proto(Ecal.reshape(-1, Ecal.shape[-1]))
    dchk = np.linalg.norm(Echk.reshape(-1, Echk.shape[-1]) - p, axis=1)
    taus = {"pct95": float(np.percentile(dtrain, 95)), "fixed0.7": 0.7, "dev": float(1.5 * dchk.max())}
    d = np.linalg.norm(Etest - p, axis=2)                   # clips x 10
    vs = vote_score(d)
    r = {"auc": auc(vs, y), "auc_source": auc(vs[dom == 0], y[dom == 0]), "auc_target": auc(vs[dom == 1], y[dom == 1]),
         "auc_mean": auc(d.mean(1), y), "train_dist_median": float(np.median(dtrain)),
         "test_dist_median": float(np.median(d)), "taus": taus}
    for name, tau in taus.items():
        r[name] = metrics(vs > tau, y)
    order = rng.permutation(len(Etest))
    r["continual_pct95"] = metrics(continual(Etest, p, taus["pct95"], order), y)
    r["continual_dev"] = metrics(continual(Etest, p, taus["dev"], order), y)
    return r

def quantize(net, Xtrain):
    """int8 export in the layout msm_host / the sketch read (see msm_dsp.h)."""
    W1 = net.l1.weight.detach().numpy().astype(np.float64); b1 = (net.l1.bias.detach().numpy() if net.l1.bias is not None else np.zeros(64))
    W2 = net.l2.weight.detach().numpy().astype(np.float64); b2 = (net.l2.bias.detach().numpy() if net.l2.bias is not None else np.zeros(32))
    lo, hi = float(Xtrain.min()), float(Xtrain.max())
    s_in = np.float32((hi - lo) / 255.0); zp = int(-128 - round(lo / float(s_in)))
    sw1 = np.maximum(np.abs(W1).max(1), 1e-12) / 127.0; w1q = np.clip(np.round(W1 / sw1[:, None]), -127, 127).astype(np.int8)
    s1 = (np.float32(s_in) * sw1).astype(np.float32)
    b1q = np.round(b1 / s1).astype(np.int32)
    with torch.no_grad():
        h = torch.relu(net.l1(torch.from_numpy(Xtrain[::7]))).numpy()
    h_scale = np.float32(np.percentile(h[h > 0], 99.9) / 255.0) if (h > 0).any() else np.float32(1.0)  # all-dead hidden layer (collapsed net)
    sw2 = np.maximum(np.abs(W2).max(1), 1e-12) / 127.0; w2q = np.clip(np.round(W2 / sw2[:, None]), -127, 127).astype(np.int8)
    s2 = (h_scale * sw2).astype(np.float32)
    blob = (np.float32(s_in).tobytes() + np.int32(zp).tobytes() + np.float32(h_scale).tobytes() + w1q.tobytes()
            + b1q.astype("<i4").tobytes() + s1.astype("<f4").tobytes() + w2q.tobytes()
            + s2.astype("<f4").tobytes() + b2.astype("<f4").tobytes())
    return blob

def host_embed(blob, X, tag):
    mb, fi, fo = OUT / f"{tag}.bin", OUT / f"{tag}.in.f32", OUT / f"{tag}.out.f32"
    mb.write_bytes(blob); X.reshape(-1, NF).astype("<f4").tofile(fi)
    subprocess.run([str(HOST), "embed", str(mb), str(fi), str(fo)], check=True)
    E = np.fromfile(fo, dtype="<f4").reshape(*X.shape[:-1], 32)
    fi.unlink(); fo.unlink()
    return E


def per_pump(E, Xfit_e, Xcal, Xchk, Xte, y):
    """Calibrate on one pump's 3 + 3 clips and score its test clips."""
    Efit = Xfit_e.reshape(-1, Xfit_e.shape[-1])
    ptrain = Efit.mean(0); dtrain = np.linalg.norm(Efit - ptrain, axis=1)
    p = device_proto(E(Xcal).reshape(-1, Efit.shape[1]))
    dchk = np.linalg.norm(E(Xchk).reshape(-1, Efit.shape[1]) - p, axis=1)
    Ete = E(Xte); d = np.linalg.norm(Ete - p, axis=2); vs = vote_score(d)
    taus = {"pct95": float(np.percentile(dtrain, 95)), "fixed0.7": 0.7, "dev": float(1.5 * dchk.max())}
    r = {"auc": auc(vs, y), "auc_mean": auc(d.mean(1), y), "taus": taus,
         "train_dist_median": float(np.median(dtrain)), "cal_dist_max": float(dchk.max()),
         "test_dist_median_normal": float(np.median(d[y == 0])), "test_dist_median_fault": float(np.median(d[y == 1]))}
    for name, tau in taus.items():
        r[name] = metrics(vs > tau, y)
    order = np.random.default_rng(7).permutation(len(y))
    r["continual_dev"] = metrics(continual(Ete, p, taus["dev"], order), y)
    r["continual_pct95"] = metrics(continual(Ete, p, taus["pct95"], order), y)
    return r

def main():
    results = []
    for snr in args.snrs.split(","):
        meta, X = load(snr)
        pumps = sorted({x["pump"] for x in meta})
        lab = np.array([x["label"] for x in meta]); pid = np.array([x["pump"] for x in meta])
        for seed in range(args.seeds):
            rng = np.random.default_rng(1000 + seed)
            split = {}
            for pu in pumps:
                normal = rng.permutation(np.where((pid == pu) & (lab == 0))[0]); fault = np.where((pid == pu) & (lab == 1))[0]
                split[pu] = {"test": np.concatenate([fault, normal[:len(fault)]]), "cal": normal[len(fault):len(fault) + 3],
                             "chk": normal[len(fault) + 3:len(fault) + 6], "fit": normal[len(fault) + 6:]}
            fit_all = np.concatenate([split[pu]["fit"] for pu in pumps])
            nets = {}
            for kind in ["mean", "random", "paper", "svdd"]:
                nets[kind] = None if kind == "mean" else train(kind, X[fit_all].reshape(-1, NF), seed)
            for pu in pumps:
                sp = split[pu]; y = lab[sp["test"]]
                for kind in ["mean", "random", "paper", "svdd", "lopo"]:
                    if kind == "lopo":
                        fit = np.concatenate([split[q]["fit"] for q in pumps if q != pu])
                        net = train("svdd", X[fit].reshape(-1, NF), seed)
                    else:
                        fit = fit_all; net = nets[kind]
                    E = (lambda A: A) if net is None else (lambda A, net=net: embed(net, A))
                    r = per_pump(E, E(X[fit[::4]]), X[sp["cal"]], X[sp["chk"]], X[sp["test"]], y)
                    r.update(snr=snr, seed=seed, pump=pu, kind=kind, precision="float", n_test=int(len(y)), n_fault=int(y.sum()))
                    results.append(r)
                    print(f"{snr}dB s{seed} id{pu} {kind:6s} auc {r['auc']:.3f} | dev acc {r['dev']['acc']:.3f} p {r['dev']['prec']:.2f} r {r['dev']['rec']:.2f}"
                          f" | 95 acc {r['pct95']['acc']:.3f} | 0.7 acc {r['fixed0.7']['acc']:.3f} | cont {r['continual_dev']['acc']:.3f} | medd {r['train_dist_median']:.3g}", flush=True)
                    if args.export and kind in ("svdd", "lopo", "paper") and seed == 0:
                        blob = quantize(net, X[fit[::4]].reshape(-1, NF))
                        tag = f"pump{pu}_{snr}dB_{kind}"
                        Eq = lambda A, blob=blob, tag=tag: host_embed(blob, A, tag)
                        rq = per_pump(Eq, Eq(X[fit[::4]]), X[sp["cal"]], X[sp["chk"]], X[sp["test"]], y)
                        rq.update(snr=snr, seed=seed, pump=pu, kind=kind, precision="int8", n_test=int(len(y)), n_fault=int(y.sum()))
                        results.append(rq); (OUT / f"{tag}.bin").write_bytes(blob)
                        print(f"   int8 auc {rq['auc']:.3f} dev acc {rq['dev']['acc']:.3f}", flush=True)
            (OUT / "results.json").write_text(json.dumps(results, indent=1))
        del X


if __name__ == "__main__":
    main()
