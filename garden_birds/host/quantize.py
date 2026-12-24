"""Post-training INT8 quantisation of the DS-CNN and the bit-exact integer reference.

Activations after ReLU are uint8 (0..255, zero point 0); the depthwise outputs, which have
no ReLU, are int8 (-127..127). Weights are int8 per output channel with batch norm folded
in; biases int32. Each layer rescales its int32 sums with a 32-bit multiplier and a right
shift (round half up), exactly as garden_birds/bird_model.h does.
Usage: python quantize.py <data_dir> [width]  -> writes model_data.h next to the sketch.
"""
import os, sys
import numpy as np, pandas as pd, torch
from train import DSCNN, WIDTHS
from make_dataset import CLASSES
from features import export_constants


def fold(model):
    sd = {k: v.double().numpy() for k, v in model.state_dict().items()}
    def bn(p):
        g, b, m, v = sd[p + ".weight"], sd[p + ".bias"], sd[p + ".running_mean"], sd[p + ".running_var"]
        s = g / np.sqrt(v + 1e-5); return s, b - m * s
    s, t = bn("bn1")
    L = {"c1_w": sd["conv1.weight"][:, 0] * s[:, None, None], "c1_b": sd["conv1.bias"] * s + t}
    for i in range(len(WIDTHS)):
        s, t = bn(f"bn.{i}")
        L[f"dw{i}"] = sd[f"dw.{i}.weight"][:, 0]                       # C x 3 x 3
        L[f"pw{i}_w"] = sd[f"pw.{i}.weight"][:, :, 0, 0] * s[:, None]  # Cout x Cin
        L[f"pw{i}_b"] = t
    L["fc_w"], L["fc_b"] = sd["fc.weight"], sd["fc.bias"]
    return L


def conv3x3(x, w, stride, groups_dw):
    """x: H x W x C (float or int64); w: (Cout,3,3) for conv1 (Cin=1) or (C,3,3) depthwise."""
    H, W, C = x.shape
    Ho, Wo = (H + 2 - 3) // stride + 1, (W + 2 - 3) // stride + 1
    xp = np.zeros((H + 2, W + 2, C), x.dtype); xp[1:-1, 1:-1] = x
    out = None
    for ky in range(3):
        for kx in range(3):
            patch = xp[ky:ky + stride * (Ho - 1) + 1:stride, kx:kx + stride * (Wo - 1) + 1:stride]
            if groups_dw: term = patch * w[:, ky, kx][None, None, :]
            else: term = patch[..., :1] * w[:, ky, kx][None, None, :]
            out = term if out is None else out + term
    return out


def float_forward(L, f, keep=False):
    acts = {}
    x = np.maximum(conv3x3(f[:, :, None].astype(np.float64), L["c1_w"], 1, False) + L["c1_b"], 0); acts["a0"] = x
    for i in range(len(WIDTHS)):
        d = conv3x3(x, L[f"dw{i}"], 2, True); acts[f"d{i}"] = d
        x = np.maximum(d @ L[f"pw{i}_w"].T + L[f"pw{i}_b"], 0); acts[f"a{i+1}"] = x
    return x.mean((0, 1)) @ L["fc_w"].T + L["fc_b"], acts


def qmult(real):
    """real multiplier (0 < real < 1) -> (m, shift) with real ~= m / 2**shift, 2**30 <= m < 2**31."""
    real = np.atleast_1d(real); m = np.zeros(real.shape, np.int64); sh = np.zeros(real.shape, np.int64)
    for i, r in enumerate(real):
        e = int(np.floor(np.log2(r))); s = 30 - e
        mm = int(round(r * 2.0 ** s))
        if mm >= 2 ** 31: mm //= 2; s -= 1
        assert 2 ** 30 <= mm < 2 ** 31 and 0 < s < 63, (r, mm, s)
        m[i], sh[i] = mm, s
    return m, sh


def requant(acc, m, sh, lo, hi):
    return np.clip((acc.astype(np.int64) * m + (np.int64(1) << (sh - 1))) >> sh, lo, hi)


class QModel:
    def __init__(self, L, calib):
        """calib: list of feature arrays (64 x 297) used to set activation ranges."""
        mx = {}
        for f in calib:
            _, a = float_forward(L, f)
            for k, v in a.items(): mx.setdefault(k, []).append(np.abs(v).max())
        rng = {k: float(np.percentile(v, 99.5)) for k, v in mx.items()}
        self.s_in = float(np.percentile([f.max() for f in calib], 99.5)) / 255.0
        self.n = len(WIDTHS); Q = {}
        def wq(w):  # per output channel (axis 0)
            s = np.abs(w.reshape(w.shape[0], -1)).max(1) / 127.0; s[s == 0] = 1e-12
            return np.clip(np.round(w / s.reshape((-1,) + (1,) * (w.ndim - 1))), -127, 127).astype(np.int64), s
        s_prev = self.s_in
        w, sw = wq(L["c1_w"]); s_out = rng["a0"] / 255.0
        Q["c1"] = dict(w=w, b=np.round(L["c1_b"] / (s_prev * sw)).astype(np.int64), mult=qmult(s_prev * sw / s_out))
        s_prev = s_out
        for i in range(self.n):
            w, sw = wq(L[f"dw{i}"]); s_d = rng[f"d{i}"] / 127.0
            Q[f"dw{i}"] = dict(w=w, mult=qmult(s_prev * sw / s_d))
            w, sw = wq(L[f"pw{i}_w"]); s_out = rng[f"a{i+1}"] / 255.0
            Q[f"pw{i}"] = dict(w=w, b=np.round(L[f"pw{i}_b"] / (s_d * sw)).astype(np.int64), mult=qmult(s_d * sw / s_out))
            s_prev = s_out
        w, sw = wq(L["fc_w"])
        n_pos = float(np.prod(self._final_hw()))
        Q["fc"] = dict(w=w, scale=(s_prev * sw / n_pos).astype(np.float32), b=L["fc_b"].astype(np.float32))
        self.Q = Q

    @staticmethod
    def _final_hw():
        h, w = 64, 297
        for _ in WIDTHS: h, w = (h - 1) // 2 + 1, (w - 1) // 2 + 1
        return h, w

    def quant_input(self, f):
        return np.clip(np.floor(f.astype(np.float32) / np.float32(self.s_in) + np.float32(0.5)), 0, 255).astype(np.int64)

    def forward_q(self, q):
        """q: 64 x 297 uint8 input (as int64). Returns float32 logits."""
        Q = self.Q
        acc = conv3x3(q[:, :, None], Q["c1"]["w"], 1, False) + Q["c1"]["b"]
        x = requant(acc, *Q["c1"]["mult"], 0, 255)
        for i in range(self.n):
            d = requant(conv3x3(x, Q[f"dw{i}"]["w"], 2, True), *Q[f"dw{i}"]["mult"], -127, 127)
            x = requant(d @ Q[f"pw{i}"]["w"].T + Q[f"pw{i}"]["b"], *Q[f"pw{i}"]["mult"], 0, 255)
        ssum = x.sum((0, 1))                                        # int sums over positions
        acc = (Q["fc"]["w"] @ ssum).astype(np.float32)
        return acc * Q["fc"]["scale"] + Q["fc"]["b"]

    def export(self, path):
        Q = self.Q; o = []
        a = o.append
        a("// Generated by host/quantize.py. Do not edit.\n#pragma once\n#include <stdint.h>")
        a(export_constants())
        a(f"#define BM_N_CLASSES {len(CLASSES)}")
        a("static const char *const BM_CLASSES[BM_N_CLASSES] = {" + ", ".join(f'"{c}"' for c in CLASSES) + "};")
        a(f"#define BM_INPUT_SCALE {self.s_in:.9g}f")
        def arr(name, typ, v):
            v = np.asarray(v).ravel(); a(f"static const {typ} {name}[{len(v)}] = {{" + ", ".join(str(int(t)) for t in v) + "};")
        def farr(name, v):
            v = np.asarray(v, np.float32).ravel(); a(f"static const float {name}[{len(v)}] = {{" + ", ".join(f"{float(t):.9g}f" for t in v) + "};")
        arr("BM_C1_W", "int8_t", Q["c1"]["w"].transpose(1, 2, 0))   # [ky][kx][cout]
        arr("BM_C1_B", "int32_t", Q["c1"]["b"]); arr("BM_C1_M", "int32_t", Q["c1"]["mult"][0]); arr("BM_C1_S", "uint8_t", Q["c1"]["mult"][1])
        ch = [len(Q["c1"]["b"])] + [len(Q[f"pw{i}"]["b"]) for i in range(self.n)]
        a("static const uint16_t BM_CH[%d] = {%s};" % (len(ch), ", ".join(map(str, ch))))
        for i in range(self.n):
            arr(f"BM_DW{i}_W", "int8_t", Q[f"dw{i}"]["w"].transpose(1, 2, 0))  # [ky][kx][c]
            arr(f"BM_DW{i}_M", "int32_t", Q[f"dw{i}"]["mult"][0]); arr(f"BM_DW{i}_S", "uint8_t", Q[f"dw{i}"]["mult"][1])
            arr(f"BM_PW{i}_W", "int8_t", Q[f"pw{i}"]["w"])                     # [cout][cin]
            arr(f"BM_PW{i}_B", "int32_t", Q[f"pw{i}"]["b"]); arr(f"BM_PW{i}_M", "int32_t", Q[f"pw{i}"]["mult"][0]); arr(f"BM_PW{i}_S", "uint8_t", Q[f"pw{i}"]["mult"][1])
        arr("BM_FC_W", "int8_t", Q["fc"]["w"]); farr("BM_FC_SCALE", Q["fc"]["scale"]); farr("BM_FC_B", Q["fc"]["b"])
        a("static const int8_t *const BM_DW_W[5] = {BM_DW0_W, BM_DW1_W, BM_DW2_W, BM_DW3_W, BM_DW4_W};")
        for k in ("DW", "PW"):
            a(f"static const int32_t *const BM_{k}_M[5] = {{BM_{k}0_M, BM_{k}1_M, BM_{k}2_M, BM_{k}3_M, BM_{k}4_M}};")
            a(f"static const uint8_t *const BM_{k}_S[5] = {{BM_{k}0_S, BM_{k}1_S, BM_{k}2_S, BM_{k}3_S, BM_{k}4_S}};")
        a("static const int8_t *const BM_PW_W[5] = {BM_PW0_W, BM_PW1_W, BM_PW2_W, BM_PW3_W, BM_PW4_W};")
        a("static const int32_t *const BM_PW_B[5] = {BM_PW0_B, BM_PW1_B, BM_PW2_B, BM_PW3_B, BM_PW4_B};")
        open(path, "w").write("\n".join(o) + "\n")
        nbytes = sum(v["w"].size for v in Q.values()) + 4 * sum(len(v.get("b", [])) for v in Q.values())
        return nbytes


def main(d, mult=1.0, seed=0, export=True):
    model = DSCNN(mult=mult); model.load_state_dict(torch.load(os.path.join(d, f"dscnn_x{mult:g}_s{seed}.pt"), map_location="cpu")); model.eval()
    L = fold(model)
    X = np.load(os.path.join(d, "feats.npy"), mmap_mode="r"); df = pd.read_csv(os.path.join(d, "frames.csv"))
    y = df.label.map({c: i for i, c in enumerate(CLASSES)}).values
    tr = np.where(df.split == "train")[0]; te = np.where(df.split == "test")[0]
    rng = np.random.default_rng(3)
    calib = [X[i].astype(np.float32) for i in rng.choice(tr, 300, replace=False)]
    # check folding against torch on a few frames
    with torch.no_grad():
        for i in te[:3]:
            f = X[i].astype(np.float32); t = model(torch.from_numpy(f)[None, None]).numpy()[0]
            assert np.allclose(float_forward(L, f)[0], t, atol=1e-3), "BN folding mismatch"
    qm = QModel(L, calib)
    sub = rng.choice(te, min(2000, len(te)), replace=False)
    fl = np.array([float_forward(L, X[i].astype(np.float32))[0].argmax() for i in sub])
    qa = np.array([qm.forward_q(qm.quant_input(X[i])).argmax() for i in sub])
    print(f"float acc {np.mean(fl == y[sub]):.4f}  int8 acc {np.mean(qa == y[sub]):.4f} on {len(sub)} random test frames")
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "model_data.h")
    if export: print("weights+biases bytes", qm.export(out), "->", os.path.normpath(out))
    import pickle; pickle.dump(qm, open(os.path.join(d, f"qmodel_x{mult:g}_s{seed}.pkl"), "wb"))


if __name__ == "__main__":
    import quantize  # so the pickled QModel is quantize.QModel
    quantize.main(sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 1.0, int(sys.argv[3]) if len(sys.argv) > 3 else 0)
