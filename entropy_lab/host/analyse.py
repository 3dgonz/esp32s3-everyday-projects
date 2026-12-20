"""Summarise the entropy_lab data: python3 analyse.py data [--ea path/to/ea_non_iid]

Statistical screens use John Walker's `ent` and NIST's SP 800-90B non-IID tool
(github.com/usnistgov/SP800-90B_EntropyAssessment) if they are on the PATH or
given with --ea. Two controls are made on the computer: /dev/urandom, and
Python's Mersenne Twister seeded with a fixed number (completely predictable,
yet it passes the same screens).
"""
import argparse, hashlib, json, os, random, re, shutil, statistics, struct, subprocess, sys

import numpy as np

from board import parse_window, WINDOW_FMT

WIN = struct.calcsize(WINDOW_FMT)
STATES = ["rfoff", "sar", "idle", "scan", "stream"]


def ent(path):
    t = subprocess.run(["ent", path], capture_output=True, text=True).stdout
    g = lambda p: float(re.search(p, t).group(1))  # noqa: E731
    return {"entropy": g(r"Entropy = ([\d.]+)"), "chi2": g(r"is ([\d.]+), and"),
            "chi2_exceed_pct": g(r"exceed this value (?:less than )?([\d.]+) percent"),
            "mean": g(r"bytes is ([\d.]+)"), "pi_err_pct": g(r"error ([\d.]+) percent"),
            "serial_corr": g(r"coefficient is (-?[\d.]+)")}


def ea_non_iid(ea, path, tmpdir):
    chunk = os.path.join(tmpdir, "chunk1m.bin")
    with open(path, "rb") as f, open(chunk, "wb") as g:
        g.write(f.read(1_000_000))
    t = subprocess.run([ea, chunk, "8"], capture_output=True, text=True).stdout
    m = re.search(r"min\(H_original, 8 X H_bitstring\): ([\d.]+)", t)
    return float(m.group(1)) if m else None


def bits_diff(a, b):
    x = np.bitwise_xor(np.frombuffer(a, np.uint8), np.frombuffer(b, np.uint8))
    return int(np.unpackbits(x).sum()) / (len(a) * 8)


def corr(a, b):
    return float(np.corrcoef(np.frombuffer(a, np.uint8).astype(float), np.frombuffer(b, np.uint8).astype(float))[0, 1])


def window_stats(wins):
    Ws = [w["W"] for w in wins]
    hd = [bits_diff(Ws[i], Ws[i + 1]) for i in range(len(Ws) - 1)]
    cc = [corr(Ws[i], Ws[i + 1]) for i in range(len(Ws) - 1)]
    rx = sum(w["received"] for w in wins); exp = sum(w["expected"] for w in wins)
    dur = [w["window_us"] / 1000 for w in wins if w["received"] == w["expected"]]
    deltas = [d for w in wins for d in w["J"][1:]]
    return {"windows": len(wins), "complete": sum(w["received"] == w["expected"] for w in wins),
            "packets": f"{rx}/{exp}", "distinct_W": len({hashlib.sha256(x).hexdigest() for x in Ws}),
            "distinct_seed": len({w["seed"] for w in wins}),
            "mean_hamming_pct": 100 * statistics.mean(hd), "mean_byte_corr": statistics.mean(cc),
            "window_ms_mean": statistics.mean(dur) if dur else None, "window_ms_sd": statistics.pstdev(dur) if dur else None,
            "delta_us_median": statistics.median(deltas) if deltas else None,
            "delta_us_p5_p95": [float(np.percentile(deltas, 5)), float(np.percentile(deltas, 95))] if deltas else None}


def load_windows(path):
    b = open(path, "rb").read()
    return [parse_window(b[i:i + WIN]) for i in range(0, len(b) - WIN + 1, WIN)]


def overlap(a, b, k=16):
    """Does any 16-byte run of b (at a 4-byte step) also appear in a?"""
    seen = {a[i:i + k] for i in range(0, len(a) - k, 4)}
    return sum(b[i:i + k] in seen for i in range(0, len(b) - k, 4))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("data")
    ap.add_argument("--ea", default=shutil.which("ea_non_iid"))
    a = ap.parse_args()
    d = a.data
    out = {}

    # --- RNG states ---------------------------------------------------------
    size = min(os.path.getsize(os.path.join(d, s + ".bin")) for s in STATES if os.path.exists(os.path.join(d, s + ".bin")))
    ctrl = os.path.join(d, "ctrl_urandom.bin"); mt = os.path.join(d, "ctrl_mt19937_seed2026.bin")
    with open(ctrl, "wb") as f:
        f.write(os.urandom(size))
    with open(mt, "wb") as f:
        f.write(random.Random(2026).randbytes(size))
    rows = {}
    meta = [json.loads(l) for l in open(os.path.join(d, "states.json"))]
    rounds = [r for m in meta for r in m]
    for s in STATES + ["ctrl_urandom", "ctrl_mt19937_seed2026"]:
        p = os.path.join(d, s + ".bin")
        if not os.path.exists(p):
            continue
        row = {"bytes": os.path.getsize(p), **ent(p)}
        if a.ea:
            row["sp800_90b_min"] = ea_non_iid(a.ea, p, d)
        if s in STATES:
            us = []
            for r in rounds:
                v = r[s]
                us.append(int(re.search(r"us=(\d+)", v).group(1)) if isinstance(v, str) else v["us"])
            row["bytes_per_s"] = round(3 * 1024 * 1024 / statistics.mean(us) * 1e6)
        rows[s] = row
        print(s, row, flush=True)
    out["states"] = rows

    # repeated runs in the radio-off stream across boots?
    rf = open(os.path.join(d, "rfoff.bin"), "rb").read()
    slot = 3 * 1024 * 1024
    parts = [rf[i:i + slot] for i in range(0, len(rf), slot)]
    out["rfoff_cross_boot_16B_matches"] = sum(overlap(parts[0], p) for p in parts[1:]) if len(parts) > 1 else None

    # --- first RNG words of every boot ---------------------------------------
    boots = [json.loads(l) for l in open(os.path.join(d, "boots.jsonl"))]
    firsts = [b["first"] for b in boots]
    out["boots"] = len(boots)
    out["distinct_first_words"] = len(set(firsts))
    out["distinct_first_word0"] = len({f[:8] for f in firsts})

    # --- burst windows -------------------------------------------------------
    for name in ("windows", "resets"):
        p = os.path.join(d, name + ".bin")
        if os.path.exists(p):
            out[name] = window_stats(load_windows(p))
            print(name, out[name], flush=True)

    # --- .noinit SRAM --------------------------------------------------------
    p = os.path.join(d, "sram.jsonl")
    if os.path.exists(p):
        recs = [json.loads(l) for l in open(p)]
        res = {}
        for how in ("en_reset", "esp_restart"):
            rr = [r for r in recs if r["how"] == how]
            agree = {}
            for pat in ("00", "ff", "aa", "55"):
                vals = [1 - bits_diff(bytes.fromhex(r["dump"]), bytes([int(pat, 16)]) * 4096) for r in rr if r["pattern"] == pat]
                agree[pat] = round(100 * statistics.mean(vals), 2)
            dumps = [bytes.fromhex(r["dump"]) for r in rr]
            pair = [bits_diff(dumps[i], dumps[j]) for i in range(len(dumps)) for j in range(i + 1, len(dumps))]
            res[how] = {"captures": len(rr), "reset_reasons": sorted({r["reset"] for r in rr}),
                        "mean_agreement_with_pattern_pct": agree,
                        "mean_pairwise_hamming_pct": round(100 * statistics.mean(pair), 2),
                        "distinct": len({hashlib.sha256(x).hexdigest() for x in dumps})}
        out["sram"] = res
        print("sram", res)

    with open(os.path.join(d, "summary.json"), "w") as f:
        json.dump(out, f, indent=1)
    print(json.dumps({k: v for k, v in out.items() if k != "states"}, indent=1))


if __name__ == "__main__":
    sys.exit(main())
