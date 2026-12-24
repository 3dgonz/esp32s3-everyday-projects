"""Pick BirdNET-confirmed 3 s windows and compute their features.

Usage: python make_dataset.py <data_dir>
<data_dir> has wav/<class>/<sound_id>.wav, attribution.csv and birdnet_scores.csv.gz.
Writes feats.f16 (N x 64 x 297 float16 memmap) and frames.csv.
Labelling rule from Pyck et al. (2026): a window takes the recording's species if BirdNET
scores that species >= 0.8 and highest among the targets; it is noise if every target
scores < 0.1; otherwise it is dropped. At most MAX_BIRD bird and MAX_NOISE noise windows
per recording. Recordings are split by iNaturalist observation, stratified by species.
"""
import csv, os, sys
import numpy as np, pandas as pd, soundfile as sf
from features import features, N_SAMPLES, SR, N_MELS, N_FRAMES

CLASSES = ["tui", "bellbird", "fantail", "silvereye", "grey_warbler", "morepork", "blackbird",
           "song_thrush", "house_sparrow", "chaffinch", "noise"]
SCI = {"tui": "Prosthemadera novaeseelandiae", "bellbird": "Anthornis melanura", "fantail": "Rhipidura fuliginosa",
       "silvereye": "Zosterops lateralis", "grey_warbler": "Gerygone igata", "morepork": "Ninox novaeseelandiae",
       "blackbird": "Turdus merula", "song_thrush": "Turdus philomelos", "house_sparrow": "Passer domesticus",
       "chaffinch": "Fringilla coelebs"}
MAX_BIRD, MAX_NOISE = 50, 10


def main(d):
    att = pd.read_csv(os.path.join(d, "attribution.csv"))
    obs_of = {int(r.sound_id): int(r.observation_id) for r in att.itertuples()}
    sc = pd.read_csv(os.path.join(d, "birdnet_scores.csv.gz"))
    sc["sci"] = sc.species_name.str.split("_").str[0]
    sc = sc[(sc.end_time - sc.start_time) > 2.999]
    wide = sc.pivot_table(index=["input", "start_time"], columns="sci", values="confidence", aggfunc="max").fillna(0.0)
    rng = np.random.default_rng(7)
    picks = []
    for path, g in wide.groupby(level=0):
        cls = os.path.basename(os.path.dirname(path)); own = SCI[cls]
        g = g.droplevel(0)
        tgt = g[[c for c in SCI.values() if c in g.columns]]
        if own not in tgt.columns:
            tgt = tgt.assign(**{own: 0.0})
        bird = tgt.index[(tgt[own] >= 0.8) & (tgt[own] >= tgt.max(axis=1))].tolist()
        noise = tgt.index[(tgt.max(axis=1) < 0.1)].tolist()
        bird = sorted(rng.choice(bird, min(len(bird), MAX_BIRD), replace=False).tolist()) if bird else []
        noise = sorted(rng.choice(noise, min(len(noise), MAX_NOISE), replace=False).tolist()) if noise else []
        sid = int(os.path.basename(path)[:-4])
        for t in bird: picks.append((path, cls, sid, obs_of[sid], float(t), cls))
        for t in noise: picks.append((path, cls, sid, obs_of[sid], float(t), "noise"))
    # split by observation, stratified by the recording's species
    split = {}
    for cls in SCI:
        obs = sorted({p[3] for p in picks if p[1] == cls})
        rng.shuffle(obs); n = len(obs)
        for i, o in enumerate(obs):
            split[o] = "train" if i < 0.7 * n else ("val" if i < 0.85 * n else "test")
    N = len(picks)
    print("frames", N, flush=True)
    feats = np.lib.format.open_memmap(os.path.join(d, "feats.npy"), mode="w+", dtype=np.float16, shape=(N, N_MELS, N_FRAMES))
    cache = {}
    with open(os.path.join(d, "frames.csv"), "w", newline="") as f:
        w = csv.writer(f); w.writerow(["i", "path", "rec_class", "sound_id", "obs", "start", "label", "split"])
        for i, (path, cls, sid, obs, t, lab) in enumerate(picks):
            if path not in cache:
                cache.clear(); a, sr = sf.read(path, dtype="int16"); assert sr == SR; cache[path] = a
            a = cache[path]; s = int(round(t * SR)); x = a[s:s + N_SAMPLES]
            if len(x) < N_SAMPLES: x = np.pad(x, (0, N_SAMPLES - len(x)))
            feats[i] = features(x).astype(np.float16)
            w.writerow([i, os.path.relpath(path, d), cls, sid, obs, t, lab, split[obs]])
            if i % 2000 == 0: print(i, "/", N, flush=True)
    feats.flush()
    df = pd.read_csv(os.path.join(d, "frames.csv"))
    print(df.groupby(["split", "label"]).size().unstack(0))
    print(df.groupby("split").sound_id.nunique())


if __name__ == "__main__":
    main(sys.argv[1])
