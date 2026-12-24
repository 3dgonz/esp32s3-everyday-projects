"""Train the DS-CNN of Pyck et al. (2026) on the NZ garden-bird frames.

Conv 3x3 (16) + BN + ReLU, then five separable 3x3 convolutions (24, 48, 96, 128, 160 channels,
stride 2, no bias) each followed by BN + ReLU, global average pooling, dropout, dense.
Adam, cosine learning rate from 1e-3, early stopping on validation loss, balanced class
weights with noise x3, SpecAugment.  Usage: python train.py <data_dir> [width]
"""
import os, sys, time, json
import numpy as np, pandas as pd, torch, torch.nn as nn, torch.nn.functional as F
from make_dataset import CLASSES

WIDTHS = [24, 48, 96, 128, 160]


class DSCNN(nn.Module):
    def __init__(self, n_cls=len(CLASSES), mult=1.0):
        super().__init__()
        c0 = int(16 * mult)
        self.conv1 = nn.Conv2d(1, c0, 3, padding=1, bias=True); self.bn1 = nn.BatchNorm2d(c0)
        self.dw, self.pw, self.bn = nn.ModuleList(), nn.ModuleList(), nn.ModuleList()
        cin = c0
        for c in WIDTHS:
            c = int(c * mult)
            self.dw.append(nn.Conv2d(cin, cin, 3, stride=2, padding=1, groups=cin, bias=False))
            self.pw.append(nn.Conv2d(cin, c, 1, bias=False)); self.bn.append(nn.BatchNorm2d(c)); cin = c
        self.drop = nn.Dropout(0.3); self.fc = nn.Linear(cin, n_cls)

    def forward(self, x):
        x = F.relu(self.bn1(self.conv1(x)))
        for dw, pw, bn in zip(self.dw, self.pw, self.bn):
            x = F.relu(bn(pw(dw(x))))
        return self.fc(self.drop(x.mean(dim=(2, 3))))


def spec_augment(x):
    B, _, H, W = x.shape
    for _ in range(2):
        f = torch.randint(0, 9, (B,)); f0 = (torch.rand(B) * (H - f)).long()
        t = torch.randint(0, 31, (B,)); t0 = (torch.rand(B) * (W - t)).long()
        hi = torch.arange(H)[None, :]; wi = torch.arange(W)[None, :]
        fm = (hi >= f0[:, None]) & (hi < (f0 + f)[:, None]); tm = (wi >= t0[:, None]) & (wi < (t0 + t)[:, None])
        x = x.masked_fill(fm[:, None, :, None], 0.0).masked_fill(tm[:, None, None, :], 0.0)
    return x


def evaluate(model, X, idx, y, dev, bs=256):
    model.eval(); out = []
    with torch.no_grad():
        for i in range(0, len(idx), bs):
            xb = torch.from_numpy(X[idx[i:i + bs]].astype(np.float32))[:, None].to(dev)
            out.append(F.softmax(model(xb), 1).cpu().numpy())
    return np.concatenate(out)


def main(d, mult=1.0, seed=0):
    torch.manual_seed(seed); np.random.seed(seed)
    dev = "mps" if torch.backends.mps.is_available() else "cpu"
    X = np.load(os.path.join(d, "feats.npy"), mmap_mode="r")
    df = pd.read_csv(os.path.join(d, "frames.csv"))
    y = df.label.map({c: i for i, c in enumerate(CLASSES)}).values
    tr = np.where(df.split == "train")[0]; va = np.where(df.split == "val")[0]
    print("train", len(tr), "val", len(va), "device", dev, flush=True)
    cnt = np.bincount(y[tr], minlength=len(CLASSES)).astype(np.float64)
    wts = cnt.sum() / (len(CLASSES) * np.maximum(cnt, 1)); wts[CLASSES.index("noise")] *= 3
    wts_t = torch.tensor(wts, dtype=torch.float32, device=dev)
    model = DSCNN(mult=mult).to(dev)
    print("params", sum(p.numel() for p in model.parameters()), flush=True)
    EPOCHS, BS, PATIENCE = 40, 64, 7
    opt = torch.optim.Adam(model.parameters(), 1e-3)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, EPOCHS * ((len(tr) + BS - 1) // BS))
    best, bad, tag = 1e9, 0, f"x{mult:g}_s{seed}"
    Xva = None
    for ep in range(EPOCHS):
        model.train(); t0 = time.time(); perm = np.random.permutation(tr); tl = 0
        for i in range(0, len(perm), BS):
            b = np.sort(perm[i:i + BS])
            xb = spec_augment(torch.from_numpy(X[b].astype(np.float32))[:, None]).to(dev)
            yb = torch.from_numpy(y[b]).to(dev)
            loss = F.cross_entropy(model(xb), yb, weight=wts_t)
            opt.zero_grad(); loss.backward(); opt.step(); sched.step(); tl += loss.item() * len(b)
        p = evaluate(model, X, va, y, dev)
        vl = float(F.nll_loss(torch.log(torch.from_numpy(p) + 1e-9), torch.from_numpy(y[va]), weight=torch.tensor(wts, dtype=torch.float32)))
        acc = (p.argmax(1) == y[va]).mean()
        print(f"ep {ep} train {tl/len(tr):.3f} val {vl:.3f} acc {acc:.3f} {time.time()-t0:.0f}s", flush=True)
        if vl < best:
            best, bad = vl, 0; torch.save(model.state_dict(), os.path.join(d, f"dscnn_{tag}.pt"))
        else:
            bad += 1
            if bad >= PATIENCE: print("early stop", flush=True); break
    json.dump({"best_val_loss": best}, open(os.path.join(d, f"dscnn_{tag}.json"), "w"))
    print("best val loss", round(best, 4), flush=True)


if __name__ == "__main__":
    main(sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 1.0, int(sys.argv[3]) if len(sys.argv) > 3 else 0)
