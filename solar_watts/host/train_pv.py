"""Retrain the paper's 32 KB pv_chain6 KAN table and the 32 KB grid baselines, export the KAN as C arrays."""
import json, os, sys, time
from pathlib import Path
import numpy as np, torch
SRC = Path(os.environ["KANLOOKUP"])  # a kan-lookup checkout (github.com/enthropy7/kan-lookup)
sys.path.insert(0, str(SRC))
from kantab.data import physics
from kantab import training
from kantab.experiments import structure_rule
from kantab.maps import fit_grid, eval_grid
from kantab.export import int_parts
from kantab.tables import edge_tables

torch.set_num_threads(1); torch.use_deterministic_algorithms(True)
OUT = Path(__file__).parent / "out"; OUT.mkdir(exist_ok=True)
SHAPE = os.environ.get("SHAPE", "kan2_w8_g5"); LEVELS = int(os.environ.get("LEVELS", "128"))
LR = os.environ.get("LR", "0.01")
seeds = [int(s) for s in sys.argv[1:]] or [0]
t0 = time.time()
data = physics.split("pv_chain6")
x, y, train, val, test = physics._parts("pv_chain6")
print(f"data {time.time()-t0:.1f}s  y mean {y[train].mean():.3f} std {y[train].std():.3f} max {y.max():.1f}", flush=True)
res = {}
for lam, (r, _) in fit_grid(data, 5, (1e-2,)).items():
    res["grid_n5_lsq"] = {"val": r["val"]["i16"], "test": r["test"]["i16"], "bytes": r["n_bytes"]}
r = eval_grid(data, 5, physics.node_values("pv_chain6", 5))
res["gridnode_n5"] = {"val": r["val"]["i16"], "test": r["test"]["i16"], "bytes": r["n_bytes"]}
print("grids", json.dumps(res), f"{time.time()-t0:.1f}s", flush=True)
for seed in seeds:
    t1 = time.time()
    r, model = training.train_nn(data, SHAPE, float(LR), seed, steps=30_000, lut_variants=structure_rule.VARIANTS)
    res[f"{SHAPE}_lr{LR}_s{seed}"] = r
    print(f"seed {seed}: {time.time()-t1:.0f}s best_step {r['best_step']} test {json.dumps(r['test'])}", flush=True)
    torch.save(model.state_dict(), OUT / f"{SHAPE}_lr{LR}_s{seed}.pt")
    # export lin7_i16_m5 exactly as LutKAN builds it (5 % margin on hidden layers)
    xtr = torch.from_numpy(data[0][0])
    from kantab.tables import layer_ranges
    lows, highs = layer_ranges(model, xtr)
    levels, margin = LEVELS, 0.05
    layers = []
    for i, layer in enumerate(model.layers):
        if i == 0:
            lo = torch.full((layer.in_features,), -1.0); hi = torch.full((layer.in_features,), 1.0)
        else:
            lo, hi = lows[i], highs[i]; hi = torch.where(hi > lo, hi, lo + 1e-6)
            lo, hi = lo - margin * (hi - lo), hi + margin * (hi - lo)
        grid = lo.unsqueeze(1) + (hi - lo).unsqueeze(1) * torch.linspace(0, 1, levels).unsqueeze(0)
        with torch.no_grad():
            q, scale = int_parts(edge_tables(layer, grid), 16)
        layers.append(dict(n_in=layer.in_features, n_out=layer.out_features, lo=lo.tolist(), hi=hi.tolist(),
                           scale=scale.tolist(), q=q.to(torch.int32).tolist()))
    xlo, xhi = x[train].min(0), x[train].max(0)
    meta = dict(levels=levels, layers=layers, x_lo=xlo.tolist(), x_hi=xhi.tolist(),
                y_mean=float(y[train].mean()), y_std=float(y[train].std()))
    (OUT / f"{SHAPE}_lr{LR}_L{LEVELS}_s{seed}.json").write_text(json.dumps(meta))
(OUT / f"results_{SHAPE}_lr{LR}.json").write_text(json.dumps(res, indent=1))
print(f"done {time.time()-t0:.0f}s", flush=True)
