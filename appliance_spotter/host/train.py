"""Train and test the appliance spotter on REDD, then write ../model_data.h.

Steps (run from this folder, after `python3 get_redd.py`):
  1. turn each house's mains column into data/b<N>_mains.f32 (0.25 W steps,
     the same numbers the board replays);
  2. run ./events (nilm_core.h compiled for the desktop) to find paired
     on/off events and their 21 features;
  3. label each event from REDD's per-appliance meters (fridge, microwave or
     other) - the board never sees these;
  4. train two Tsetlin Machines with the paper's settings (286 clauses per
     class, 196 states, T=20, s=6, 10 epochs, 8 bits per feature):
       TM2  fridge vs microwave, events already known to be one of the two
            (the paper's Table II set-up)
       TM3  fridge / microwave / other, every event the detector finds
            (what a box on a real switchboard faces);
  5. train on houses 1, 2, 4, 5, 6 and test on house 3, as in the paper;
  6. write ../model_data.h (cut points + clause masks) and
     ../replay_data.h (house 3 mains for the board's replay mode).

Needs numpy. Our own code (MIT); the Tsetlin Machine follows Granmo (2018).
"""
import csv
import os
import statistics
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "data")
TRAIN_HOUSES = [1, 2, 4, 5, 6]
TEST_HOUSE = 3
NAMES3 = ["fridge", "microwave", "other"]
N_FEAT = 21
N_BITS = 8
CTX = 32

# paper settings (Section III)
N_CLAUSE, N_STATE, T, S, EPOCHS = 286, 196, 20, 6.0, 10


def load_house(h):
    path = os.path.join(DATA, f"building_{h}_combined.csv")
    with open(path) as f:
        r = csv.reader(f)
        head = next(r)
        rows = np.array([[float(v) for v in row] for row in r], dtype=np.float64)
    cols = {name: rows[:, i] for i, name in enumerate(head)}
    q = np.clip(np.round(cols["main"] * 4), 0, 65535).astype(np.uint16)
    mains = (q.astype(np.float32) * np.float32(0.25)).astype(np.float32)
    return q, mains, cols


def events_for(h, mains):
    f32 = os.path.join(DATA, f"b{h}_mains.f32")
    mains.tofile(f32)
    out = subprocess.run([os.path.join(HERE, "events"), f32], capture_output=True, text=True, check=True)
    sys.stderr.write(f"house {h}: {out.stderr.strip()}\n")
    lines = out.stdout.strip().splitlines()[1:]
    ev = np.array([[float(v) for v in ln.split(",")] for ln in lines], dtype=np.float64)
    return ev  # start, end, pos, neg, f0..f20


def label(ev, cols):
    """fridge / microwave / other, from the per-appliance meters.

    An event belongs to an appliance if that appliance's own meter rose by at
    least half the step seen on the mains during the on-period (compared with
    the 32 samples before) and dropped back by at least half of that within
    the 32 samples after."""
    labels = []
    apps = [a for a in cols if a != "main"]
    for row in ev:
        a, b, pos = int(row[0]), int(row[1]), row[2]
        best, best_rise = "other", 0.0
        for app in apps:
            x = cols[app]
            pre = x[max(0, a - CTX):a].mean()
            inside = x[a + 1:max(a + 2, b - 1)].mean()
            post = x[b + 1:b + 1 + CTX].mean() if b + 1 < len(x) else inside
            rise = inside - pre
            if rise >= 0.5 * pos and rise >= 30 and inside - post >= 0.5 * rise and rise > best_rise:
                best, best_rise = app, rise
        labels.append(best if best in ("fridge", "microwave") else "other")
    return labels


def cut_points(F):
    mean = F.mean(axis=0)
    sd = F.std(axis=0)
    nd = statistics.NormalDist()
    cuts = np.zeros((N_FEAT, 255))
    for j in range(N_FEAT):
        for k in range(1, 256):
            if sd[j] > 0:
                cuts[j, k - 1] = mean[j] + sd[j] * nd.inv_cdf((k - 0.5) / 255)
            else:  # constant feature: Phi(0) = 0.5 -> q = 128
                cuts[j, k - 1] = -1e300 if k <= 128 else 1e300
    return cuts


def booleanise(F, cuts):
    X = np.zeros((len(F), N_FEAT * N_BITS), dtype=np.uint8)
    for j in range(N_FEAT):
        q = np.searchsorted(cuts[j], F[:, j], side="right")
        for b in range(N_BITS):
            X[:, j * N_BITS + b] = (q >> (N_BITS - 1 - b)) & 1
    return X


class TM:
    """Multi-class Tsetlin Machine, N_CLAUSE clauses per class, even = +, odd = -."""

    def __init__(self, n_class, n_lit, rng):
        self.n_class, self.rng = n_class, rng
        self.half = N_STATE // 2
        choice = rng.integers(0, 2, size=(n_class, N_CLAUSE, n_lit))
        self.st = np.concatenate([self.half + choice, self.half + 1 - choice], axis=2).astype(np.int16)
        self.pol = np.where(np.arange(N_CLAUSE) % 2 == 0, 1, -1)

    def outputs(self, c, L):
        inc = self.st[c] > self.half
        return ~np.any(inc & (L == 0), axis=1)  # empty clause -> 1

    def votes(self, X):
        L = np.concatenate([X, 1 - X], axis=1).astype(np.uint8)
        V = np.zeros((len(X), self.n_class), dtype=np.int64)
        for c in range(self.n_class):
            inc = self.st[c] > self.half  # K x 2F
            # clause fires if no included literal is 0
            miss = (1 - L).astype(np.int32) @ inc.T.astype(np.int32)  # N x K
            V[:, c] = ((miss == 0) * self.pol).sum(axis=1)
        return V

    def predict(self, X):
        return np.argmax(self.votes(X), axis=1)

    def _feedback(self, c, L, out, pick1, pick2):
        """Type I feedback for clauses in pick1, Type II for clauses in pick2."""
        st = self.st[c]
        r = self.rng.random(st.shape)
        L1 = (L == 1)[None, :]
        o = out[:, None]
        up = pick1[:, None] & o & L1 & (r <= (S - 1) / S) & (st < N_STATE)
        dn = pick1[:, None] & ((o & ~L1) | ~o) & (r <= 1 / S) & (st > 1)
        up2 = pick2[:, None] & o & ~L1 & (st <= self.half)
        st += up.astype(np.int16) + up2.astype(np.int16) - dn.astype(np.int16)

    def step(self, x, y):
        L = np.concatenate([x, 1 - x]).astype(np.uint8)
        other = self.rng.choice([k for k in range(self.n_class) if k != y])
        for c, sign in ((y, 1), (other, -1)):
            out = self.outputs(c, L)
            v = int(np.clip((out * self.pol).sum(), -T, T))
            p = (T - v) / (2 * T) if sign > 0 else (T + v) / (2 * T)
            pick = self.rng.random(N_CLAUSE) <= p
            pos, neg = pick & (self.pol > 0), pick & (self.pol < 0)
            if sign > 0:
                self._feedback(c, L, out, pos, neg)
            else:
                self._feedback(c, L, out, neg, pos)

    def fit(self, X, y, seed_order):
        for ep in range(EPOCHS):
            for i in seed_order.permutation(len(X)):
                self.step(X[i], int(y[i]))
            acc = (self.predict(X) == y).mean()
            sys.stderr.write(f"  epoch {ep + 1}: train accuracy {acc:.3f}\n")

    def masks(self):
        n_lit = self.st.shape[2] // 2
        words = (n_lit + 31) // 32
        out = np.zeros((self.n_class, N_CLAUSE, 2, words), dtype=np.uint32)
        inc = self.st > self.half
        for c in range(self.n_class):
            for k in range(N_CLAUSE):
                for half in range(2):
                    for j in np.where(inc[c, k, half * n_lit:(half + 1) * n_lit])[0]:
                        out[c, k, half, j // 32] |= np.uint32(1 << (j % 32))
        return out


def report(name, y_true, y_pred, names):
    print(f"\n{name}")
    print(f"{'class':<10} {'n':>5} {'precision':>9} {'recall':>7} {'F1':>5}")
    for k, nm in enumerate(names):
        tp = int(((y_pred == k) & (y_true == k)).sum())
        fp = int(((y_pred == k) & (y_true != k)).sum())
        fn = int(((y_pred != k) & (y_true == k)).sum())
        p = tp / (tp + fp) if tp + fp else 0.0
        r = tp / (tp + fn) if tp + fn else 0.0
        f1 = 2 * p * r / (p + r) if p + r else 0.0
        print(f"{nm:<10} {int((y_true == k).sum()):>5} {p:>9.2f} {r:>7.2f} {f1:>5.2f}")
    print(f"accuracy {(y_true == y_pred).mean():.3f} on {len(y_true)} events")
    cm = np.zeros((len(names), len(names)), dtype=int)
    for t, p in zip(y_true, y_pred):
        cm[t, p] += 1
    print("confusion (rows = truth, cols = predicted):", names)
    print(cm)


def c_array(name, ctype, values, per_line=8, fmt="{}"):
    body = ",".join(fmt.format(v) for v in values)
    return f"static const {ctype} {name}[{len(values)}] = {{{body}}};\n"


def write_model(path, models):
    with open(path, "w") as f:
        f.write("// Generated by host/train.py - Tsetlin Machines trained on REDD houses 1,2,4,5,6.\n")
        f.write("#pragma once\n#include \"nilm_core.h\"\n\n")
        for name, (tm, cuts, names) in models.items():
            m = tm.masks()
            f.write(f"// {name}: classes " + ", ".join(names) + "\n")
            f.write(c_array(f"{name}_CUTS", "double", cuts.ravel().tolist(), fmt="{!r}"))
            f.write(c_array(f"{name}_MASKS", "uint32_t", m.ravel().tolist(), fmt="0x{:08x}u"))
            f.write(f"static const char *const {name}_NAMES[{len(names)}] = {{"
                    + ",".join(f'"{n}"' for n in names) + "};\n")
            f.write(f"static const nilm_tm_t {name} = {{{len(names)}, {N_CLAUSE}, {m.shape[3]}, "
                    f"{name}_CUTS, {name}_MASKS}};\n\n")
            used = int((m != 0).sum())
            sys.stderr.write(f"{name}: {m.nbytes} bytes of masks, {cuts.nbytes} bytes of cut points, "
                             f"{used} non-zero words\n")


def episodes(x, thr):
    """On-periods of one appliance meter: runs above thr of 3+ samples, gaps of 2 or less merged."""
    on = x >= thr
    out, i, n = [], 0, len(x)
    while i < n:
        if not on[i]:
            i += 1
            continue
        j = i
        while j < n and (on[j] or (j + 2 < n and on[j + 1:j + 3].any())):
            j += 1
        if j - i >= 3:
            out.append((i, j))
        i = j + 1
    return out


def coverage(ev, labs, cols, h):
    """How many of the appliance's real on-periods became a correctly labelled event."""
    for app, thr in (("fridge", 50.0), ("microwave", 300.0)):
        if app not in cols:
            continue
        eps = episodes(cols[app], thr)
        found = sum(1 for (a, b) in eps
                    if any(l == app and abs(e[0] - a) <= 3 for e, l in zip(ev, labs)))
        sys.stderr.write(f"  house {h} {app}: {len(eps)} on-periods in its own meter, "
                         f"{found} found as {app} events by the detector and pairing\n")


def scores(y_true, y_pred, k):
    tp = int(((y_pred == k) & (y_true == k)).sum())
    fp = int(((y_pred == k) & (y_true != k)).sum())
    fn = int(((y_pred != k) & (y_true == k)).sum())
    p = tp / (tp + fp) if tp + fp else 0.0
    r = tp / (tp + fn) if tp + fn else 0.0
    return p, r


def main():
    n_seeds = int(os.environ.get("SEEDS", "1"))
    feats, labs, houses, frac = [], [], [], []
    test_q = None
    for h in TRAIN_HOUSES + [TEST_HOUSE]:
        q, mains, cols = load_house(h)
        ev = events_for(h, mains)
        lb = label(ev, cols)
        feats.append(ev)
        labs += lb
        houses += [h] * len(ev)
        frac += list(ev[:, 0] / len(mains))
        sys.stderr.write(f"  labels {({n: lb.count(n) for n in NAMES3})}\n")
        coverage(ev, lb, cols, h)
        if h == TEST_HOUSE:
            test_q = q
            half = len(mains) // 2
    ev = np.vstack(feats)
    F = ev[:, 4:]
    y3 = np.array([NAMES3.index(l) for l in labs])
    houses, frac = np.array(houses), np.array(frac)
    other, h3 = houses != TEST_HOUSE, houses == TEST_HOUSE
    two = y3 < 2
    first = h3 & (ev[:, 0] < half)
    second = h3 & (ev[:, 0] >= half)

    # name: (n_class, train rows, test rows)
    setups = {
        "TM2": (2, other & two, h3 & two,
                "fridge vs microwave, trained on houses 1,2,4,5,6, tested on house 3 (paper set-up)"),
        "TM3x": (3, other, h3,
                 "fridge / microwave / other, every event, trained on houses 1,2,4,5,6, tested on house 3"),
        "TM3": (3, first, second,
                "fridge / microwave / other, every event, trained on house 3's first half, tested on its second half"),
    }
    keep = {}
    summary = {k: [] for k in setups}
    for seed in range(1, n_seeds + 1):
        for name, (nc, tr, te, desc) in setups.items():
            rng = np.random.default_rng(seed)
            cuts = cut_points(F[tr])
            X = booleanise(F, cuts)
            tm = TM(nc, N_FEAT * N_BITS, rng)
            sys.stderr.write(f"seed {seed} {name}: training on {int(tr.sum())} events\n")
            tm.fit(X[tr], y3[tr], rng)
            pred = tm.predict(X[te])
            if seed == 1:
                report(f"{name} - {desc}", y3[te], pred, NAMES3[:nc])
                keep[name] = (tm, cuts, NAMES3[:nc], X)
            summary[name].append([v for k in range(nc) for v in scores(y3[te], pred, k)])
    if n_seeds > 1:
        print(f"\nmean (min-max) over seeds 1-{n_seeds}, precision / recall")
        for name, rows in summary.items():
            a = np.array(rows)
            nc = setups[name][0]
            parts = []
            for k in range(nc):
                pp, rr = a[:, 2 * k], a[:, 2 * k + 1]
                parts.append(f"{NAMES3[k]} P {pp.mean():.2f} ({pp.min():.2f}-{pp.max():.2f}) "
                             f"R {rr.mean():.2f} ({rr.min():.2f}-{rr.max():.2f})")
            print(f"{name}: " + "; ".join(parts))

    if os.environ.get("NO_WRITE"):
        return
    models = {k: keep[k][:3] for k in ("TM2", "TM3")}
    write_model(os.path.join(HERE, "..", "model_data.h"), models)

    # what the board must print for house 3, plus the truth (checked by compare.py)
    idx = np.where(h3)[0]
    v2 = keep["TM2"][0].votes(keep["TM2"][3][idx])
    v3 = keep["TM3"][0].votes(keep["TM3"][3][idx])
    with open(os.path.join(DATA, "house3_expected.txt"), "w") as f:
        f.write(f"# start end p2 v2a v2b p3 v3a v3b v3c truth   (TM3 test = start >= {half})\n")
        for n, i in enumerate(idx):
            f.write(f"{int(ev[i, 0])} {int(ev[i, 1])} {int(np.argmax(v2[n]))} {v2[n, 0]} {v2[n, 1]} "
                    f"{int(np.argmax(v3[n]))} {v3[n, 0]} {v3[n, 1]} {v3[n, 2]} {labs[i]}\n")
    with open(os.path.join(HERE, "..", "replay_data.h"), "w") as f:
        f.write("// Generated by host/train.py - REDD house 3 mains (Kolter & Johnson 2011), 0.25 W steps.\n")
        f.write("// REDD is for research use; not stored in the repository.\n")
        f.write("#pragma once\n#include <stdint.h>\n")
        f.write(f"#define REPLAY_N {len(test_q)}\n#define REPLAY_HALF {half}\n")
        f.write("static const uint16_t REPLAY[REPLAY_N] = {")
        for i in range(0, len(test_q), 32):
            f.write(",".join(str(int(v)) for v in test_q[i:i + 32]))
            f.write(",\n" if i + 32 < len(test_q) else "")
        f.write("};\n")
    sys.stderr.write("wrote ../model_data.h, ../replay_data.h, data/house3_expected.txt\n")


if __name__ == "__main__":
    main()
