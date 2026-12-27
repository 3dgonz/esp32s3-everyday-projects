"""Float64 reference for per-sensor Ridge + RLS traffic forecasting
(Purini, Narwadkar, Gangadharan 2026, arXiv:2606.17613), written from the paper's
description. Usage: python tools/reference.py PEMS08.npz [feature_set] [rls_start]
feature_set: full (12r+12d+12w, d=36) or lean (12r+1d+12w, d=25)
rls_start: val (RLS runs through validation then test) or test (RLS starts at test)
"""
import sys, json, time
import numpy as np

DAY, WEEK, LAGS, H = 288, 2016, 12, 12
ALPHA = 1.0


def feature_offsets(fs):
    rec = [(0, j) for j in range(LAGS)]  # x[t - j]
    nd = LAGS if fs == "full" else 1
    day = [(DAY, j) for j in range(nd)]  # x[t + h - 288 - j]
    week = [(WEEK, j) for j in range(LAGS)]  # x[t + h - 2016 - j]
    return rec, day, week


def build(x, ts, h, fs):
    """x: (T, N). ts: array of current times t. Returns Z (len(ts), N, d), y (len(ts), N)."""
    rec, day, week = feature_offsets(fs)
    cols = [x[ts - j] for _, j in rec]
    cols += [x[ts + h - p - j] for p, j in day + week]
    return np.stack(cols, axis=-1), x[ts + h]


def metrics(pred, true):
    err = pred - true
    mae = np.mean(np.abs(err))
    rmse = np.sqrt(np.mean(err ** 2))
    m = true > 5
    mape = np.mean(np.abs(err[m]) / true[m]) * 100
    return mae, rmse, mape


def run(x, fs, lam, rls_start, use_rls=True):
    T, N = x.shape
    n_tr, n_va = int(T * 0.6), int(T * 0.8)
    t0 = WEEK + LAGS - 1  # first t with a full weekly block for h >= 1
    preds = {"val": [], "test": []}
    trues = {"val": [], "test": []}
    for h in range(1, H + 1):
        ts_tr = np.arange(t0, n_tr - h)  # targets t+h < n_tr
        Z, y = build(x, ts_tr, h, fs)
        mu, sd = Z.mean(0), Z.std(0) + 1e-6  # (N, d) per-sensor per-feature
        my, sy = y.mean(0), y.std(0) + 1e-6
        Zs = (Z - mu) / sd
        Zs = np.concatenate([Zs, np.ones(Zs.shape[:2] + (1,))], -1)
        ys = (y - my) / sy
        G = np.einsum("tni,tnj->nij", Zs, Zs) + ALPHA * np.eye(Zs.shape[-1])
        b = np.einsum("tni,tn->ni", Zs, ys)
        w = np.linalg.solve(G, b[..., None])[..., 0]  # (N, d+1)
        P = np.linalg.inv(G)
        # walk forward: at step t, predict x[t+h]; then update with (z(t-h), x[t])
        start = (n_tr if rls_start == "val" else n_va) - h
        ts_all = np.arange(start, T - h)
        Zw, yw = build(x, ts_all, h, fs)
        Zw = np.concatenate([(Zw - mu) / sd, np.ones(Zw.shape[:2] + (1,))], -1)
        p_out = np.empty_like(yw)
        for k, t in enumerate(ts_all):
            if use_rls and k >= h:  # sample k-h has target x[t], observed now
                z = Zw[k - h]
                yt = (yw[k - h] - my) / sy
                Pz = np.einsum("nij,nj->ni", P, z)
                den = lam + np.einsum("ni,ni->n", z, Pz)
                kg = Pz / den[:, None]
                e = yt - np.einsum("ni,ni->n", w, z)
                w = w + kg * e[:, None]
                P = (P - np.einsum("ni,nj->nij", kg, Pz)) / lam
            p_out[k] = np.einsum("ni,ni->n", w, Zw[k]) * sy + my  # update first, then predict
        tgt = ts_all + h
        for part, lo, hi in (("val", n_tr, n_va), ("test", n_va, T)):
            m = (tgt >= lo) & (tgt < hi)
            if m.any():
                preds[part].append(p_out[m])
                trues[part].append(yw[m])
    return preds, trues


def run_all(x, fs, lam, rls_start, use_rls=True, chunk=34):
    P, Tr = {"val": [], "test": []}, {"val": [], "test": []}
    for c in range(0, x.shape[1], chunk):
        p, t = run(x[:, c:c + chunk], fs, lam, rls_start, use_rls)
        for part in P:
            P[part] += [a.ravel() for a in p[part]]
            Tr[part] += [a.ravel() for a in t[part]]
    return {part: metrics(np.concatenate(P[part]), np.concatenate(Tr[part]))
            for part in P if P[part]}


if __name__ == "__main__":
    x = np.load(sys.argv[1])["data"][:, :, 0].astype(np.float64)
    fs = sys.argv[2] if len(sys.argv) > 2 else "full"
    rs = sys.argv[3] if len(sys.argv) > 3 else "val"
    t = time.time()
    res = {"static": run_all(x, fs, 1.0, "test", use_rls=False)}
    for lam in (0.998, 0.999, 0.9995):
        res[f"rls_{lam}"] = run_all(x, fs, lam, rs)
    for k, v in res.items():
        print(fs, rs, k, {p: tuple(round(a, 2) for a in m) for p, m in v.items()})
    print("seconds", round(time.time() - t, 1))
