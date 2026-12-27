import sys, numpy as np
sys.path.insert(0, sys.argv[0].rsplit('/',1)[0])
import reference as ref
x = np.load(sys.argv[1])["data"][:, :, 0].astype(np.float64)
s = int(sys.argv[2]); fs = sys.argv[3] if len(sys.argv) > 3 else "lean"
xs = x[:, [s]]
for lam in (0.0, 0.998, 0.999, 0.9995):
    p, t = ref.run(xs, fs, lam, "val", use_rls=lam > 0)
    for part in ("val", "test"):
        P = np.concatenate([a.ravel() for a in p[part]]); Tt = np.concatenate([a.ravel() for a in t[part]])
        mae, rmse, mape = ref.metrics(P, Tt)
        extra = f" n={len(P)} pred_sum {P.sum():.4f}" if part == "test" else ""
        print(f"sensor {s} {fs} lambda={lam} {part} MAE {mae:.3f} RMSE {rmse:.3f} MAPE {mape:.3f}%{extra}")
    print("  first_test_pred", " ".join(f"{p['test'][h][h].ravel()[0]:.4f}" for h in range(12)))
