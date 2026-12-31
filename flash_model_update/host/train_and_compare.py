"""Compare four ways of updating a spoken-digit network that lives in NOR flash, and write the update series
the board installs.

  python3 train_and_compare.py <fsdd folder> <results folder> [seeds]

Update sequence per seed (Free Spoken Digit Dataset, 6 speakers): the first model learns digits 0-7 from
3 speakers; updates 1-3 each adapt it to one new speaker; updates 4 and 5 add the digits 8 and 9.
Every method trains with replay of all earlier data (16 new + 16 replayed examples per batch).

Methods (after arXiv:2612.48998, Section V):
  inplace   10 trial passes pick at most 10 % of the weights, then those are retrained with every
            forward pass using the closest value reachable by clearing bits. No weight block is erased.
  full      any weight may take any value; every block with a 0 -> 1 bit has to be erased.
  rounding  trained like full, then rounded to the closest reachable value, then the aux params retrained.
  auxonly   the main weights stay as they are; only the aux params are retrained.
"""
import copy, json, os, sys, time
import numpy as np
import torch
import torch.nn.functional as F
from inplace_core import *

torch.set_num_threads(4)
FRACTION = 0.10
PASSES = dict(inplace_trial=10, inplace=40, full=80, rounding=80, rounding_aux=20, auxonly=80, initial_float=40, initial_qat=20)
LR = dict(inplace=0.003, rounding=0.001, full=0.0003, aux=0.03, initial=0.003)


def batches(new, replay, rng):
    Xn, yn = new
    order = rng.permutation(len(yn))
    for s in range(0, len(order), 16):
        idx = order[s:s + 16]
        xb, yb = Xn[idx], yn[idx]
        if replay is not None:
            r = rng.integers(0, len(replay[1]), 16)
            xb, yb = np.concatenate([xb, replay[0][r]]), np.concatenate([yb, replay[1][r]])
        yield torch.tensor(xb), torch.tensor(yb)


def train(net, groups, passes, new, replay, n_active, rng, mask=None, track=False):
    """groups: [(params, lr)]. mask: bool array over the main weights that may move (None = all).
    track: return the summed estimate of the loss reduction, -g * dw, per main weight."""
    opt = torch.optim.Adam([{"params": p, "lr": lr} for p, lr in groups])
    score = [torch.zeros_like(w) for w in net.w] if track else None
    masks = None
    if mask is not None:
        masks = [torch.as_tensor(mask[OFFSETS[l]:OFFSETS[l] + SIZES[l]]).view_as(net.w[l]).float() for l in range(len(LAYERS))]
    net.train()
    for _ in range(passes):
        for xb, yb in batches(new, replay, rng):
            before = [w.detach().clone() for w in net.w] if track else None
            loss = F.cross_entropy(net(xb, n_active), yb)
            opt.zero_grad()
            loss.backward()
            if masks is not None:
                for w, m in zip(net.w, masks):
                    if w.grad is not None:
                        w.grad *= m
            grads = [w.grad.detach().clone() if w.grad is not None else None for w in net.w] if track else None
            opt.step()
            if track:
                for l, w in enumerate(net.w):
                    if grads[l] is not None:
                        score[l] -= grads[l] * (w.detach() - before[l])
    return score


def accuracy(net, stored, X, y, n_active):
    if len(y) == 0:
        return float("nan")
    net.stored, net.free = stored, np.zeros(N_WEIGHTS, dtype=bool)
    net.eval()
    with torch.no_grad():
        p = net(torch.tensor(X), n_active).argmax(1).numpy()
    return float((p == y).mean() * 100)


def run_seed(seed, data, out_dir, export=False):
    X, digit, speaker, index = data
    rng = np.random.default_rng(seed)
    torch.manual_seed(seed)
    spk = rng.permutation(sorted(set(speaker)))
    test = index < 10                                  # 10 of 50 recordings per speaker and digit
    first = np.isin(speaker, spk[:3]) & (digit < 8)
    mean, std = X[first & ~test].mean(axis=(0, 2)), X[first & ~test].std(axis=(0, 2))
    Xq = quantise_features(X, mean, std)
    Xf = Xq.astype(np.float32) * INPUT_SCALE

    steps = [("initial", first, 8)]
    for k in range(3):
        steps.append((f"speaker {spk[3 + k]}", (speaker == spk[3 + k]) & (digit < 8), 8))
    steps.append(("digit 8", digit == 8, 9))
    steps.append(("digit 9", digit == 9, 10))

    # ---- first model: float, then the step per layer is fixed, then quantisation-aware passes
    sel = steps[0][1]
    net = Net()
    train(net, [(net.main_params(), LR["initial"]), (net.aux_params(), LR["initial"])], PASSES["initial_float"],
          (Xf[sel & ~test], digit[sel & ~test]), None, 8, rng)
    net.scale = [float(w.detach().abs().max()) / 127 for w in net.w]
    train(net, [(net.main_params(), LR["initial"] / 3), (net.aux_params(), LR["initial"] / 3)], PASSES["initial_qat"],
          (Xf[sel & ~test], digit[sel & ~test]), None, 8, rng)
    B0 = net.target_bytes(None)                        # from blank flash every byte is reachable
    net.set_from_bytes(B0)
    seen = sel.copy()
    acc0 = accuracy(net, B0, Xf[seen & test], digit[seen & test], 8)
    print(f"seed {seed}: first model {acc0:.1f} % on its test data", flush=True)

    methods = ["inplace", "full", "rounding", "auxonly"]
    state = {m: (copy.deepcopy(net), B0.copy()) for m in methods}
    rows = []
    series = dict(bytes=[B0.copy()], aux=[aux_blob(net)], n_active=[8], name=["initial"],
                  test_x=[Xq[sel & test]], test_y=[digit[sel & test]])
    for u, (name, sel, n_active) in enumerate(steps[1:], start=1):
        new = (Xf[sel & ~test], digit[sel & ~test])
        replay = (Xf[seen & ~test], digit[seen & ~test])
        seen_after = seen | sel
        for m in methods:
            t0 = time.time()
            prev_net, B = state[m]
            n = copy.deepcopy(prev_net)
            n.set_from_bytes(B)
            if m == "inplace":
                n.stored, n.free = B, None
                saved = copy.deepcopy(n.state_dict())
                score = train(n, [(n.main_params(), LR["inplace"]), (n.aux_params(), LR["aux"])],
                              PASSES["inplace_trial"], new, replay, n_active, rng, track=True)
                cand = n.target_bytes(B) != B
                s = np.concatenate([sc.flatten().numpy() for sc in score])
                s[~cand] = -np.inf
                k = int(FRACTION * N_WEIGHTS)
                order = np.argsort(-s)[:k]
                free = np.zeros(N_WEIGHTS, dtype=bool)
                free[order[s[order] > 0]] = True
                n.load_state_dict(saved)
                n.free = free
                train(n, [(n.main_params(), LR["inplace"]), (n.aux_params(), LR["aux"])],
                      PASSES["inplace"], new, replay, n_active, rng, mask=free)
                B2 = np.where(free, n.target_bytes(B), B).astype(np.uint8)
            elif m in ("full", "rounding"):
                n.stored, n.free = None, None
                train(n, [(n.main_params(), LR[m]), (n.aux_params(), LR["aux"])], PASSES[m], new, replay, n_active, rng)
                if m == "full":
                    B2 = n.target_bytes(None)
                else:
                    B2 = n.target_bytes(B)
                    n.set_from_bytes(B2)
                    n.stored, n.free = B2, np.zeros(N_WEIGHTS, dtype=bool)
                    train(n, [(n.aux_params(), LR["aux"])], PASSES["rounding_aux"], new, replay, n_active, rng)
            else:
                n.stored, n.free = B, np.zeros(N_WEIGHTS, dtype=bool)
                train(n, [(n.aux_params(), LR["aux"])], PASSES["auxonly"], new, replay, n_active, rng)
                B2 = B.copy()
            n.set_from_bytes(B2)
            aux = aux_blob(n)
            row = dict(seed=seed, update=u, name=name, method=m,
                       all_seen=accuracy(n, B2, Xf[seen_after & test], digit[seen_after & test], n_active),
                       current=accuracy(n, B2, Xf[sel & test], digit[sel & test], n_active),
                       changed=int((B2 != B).sum()), erase_blocks=blocks_needing_erase(B, B2),
                       only_clears=bool(((B2 & B) == B2).all()), download=download_size(B, B2, aux),
                       seconds=round(time.time() - t0, 1))
            rows.append(row)
            print(json.dumps(row), flush=True)
            state[m] = (n, B2)
            if m == "inplace" and export:
                series["bytes"].append(B2.copy()); series["aux"].append(aux); series["n_active"].append(n_active)
                series["name"].append(name); series["test_x"].append(Xq[sel & test]); series["test_y"].append(digit[sel & test])
        seen = seen_after
    if export:
        np.savez_compressed(os.path.join(out_dir, f"series_seed{seed}.npz"),
                            bytes=np.stack(series["bytes"]), aux=np.array(series["aux"], dtype=object),
                            n_active=np.array(series["n_active"]), name=np.array(series["name"]),
                            test_x=np.array(series["test_x"], dtype=object), test_y=np.array(series["test_y"], dtype=object),
                            mean=mean, std=std, allow_pickle=True)
    return rows


if __name__ == "__main__":
    fsdd, out = sys.argv[1], sys.argv[2]
    seeds = [int(s) for s in sys.argv[3].split(",")] if len(sys.argv) > 3 else [0, 1, 2, 3, 4]
    os.makedirs(out, exist_ok=True)
    cache = os.path.join(out, ".fsdd_features.npz")
    if os.path.exists(cache):
        z = np.load(cache)
        data = (z["X"], z["digit"], z["speaker"], z["index"])
    else:
        data = load_fsdd(fsdd)
        np.savez_compressed(cache, X=data[0], digit=data[1], speaker=data[2], index=data[3])
    print("features", data[0].shape, "main weights", N_WEIGHTS, "aux floats", AUX_FLOATS, flush=True)
    all_rows = []
    for s in seeds:
        all_rows += run_seed(s, data, out, export=(s == seeds[0]))
        with open(os.path.join(out, "comparison.jsonl"), "w") as f:
            f.writelines(json.dumps(r) + "\n" for r in all_rows)
