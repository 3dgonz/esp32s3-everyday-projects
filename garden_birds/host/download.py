# Download CC0 / CC BY iNaturalist sounds, convert to 16 kHz mono 16-bit WAV (first 60 s), keep attribution.
import json, os, subprocess, sys, csv, random
from concurrent.futures import ThreadPoolExecutor
SPECIES = {"Prosthemadera novaeseelandiae":"tui","Anthornis melanura":"bellbird","Rhipidura fuliginosa":"fantail",
           "Zosterops lateralis":"silvereye","Gerygone igata":"grey_warbler","Ninox novaeseelandiae":"morepork",
           "Turdus merula":"blackbird","Turdus philomelos":"song_thrush","Passer domesticus":"house_sparrow",
           "Fringilla coelebs":"chaffinch"}
CAP = 100
meta = json.load(open("meta.json"))
jobs = []
random.seed(1)
for sp, code in SPECIES.items():
    ok = [x for x in meta[sp] if x["lic"] in ("cc0", "cc-by") and x["url"]]
    # round-robin over recordists so a few prolific users do not dominate
    by = {}
    for x in ok: by.setdefault(x["user"], []).append(x)
    users = sorted(by); pick = []
    while len(pick) < CAP and any(by.values()):
        for u in users:
            if by[u] and len(pick) < CAP: pick.append(by[u].pop(0))
    for x in pick: jobs.append((code, x))
os.makedirs("wav", exist_ok=True); os.makedirs("raw", exist_ok=True)
def run(j):
    code, x = j
    out = f"wav/{code}/{x['sound']}.wav"
    if os.path.exists(out): return (code, x, True)
    os.makedirs(f"wav/{code}", exist_ok=True)
    ext = x["url"].split("?")[0].rsplit(".", 1)[-1]
    raw = f"raw/{x['sound']}.{ext}"
    r = subprocess.run(["curl", "-sL", "-m", "120", "-A", "3dgo-article-research", "-o", raw, x["url"]])
    ok = False
    if r.returncode == 0:
        r2 = subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-i", raw, "-t", "60", "-ac", "1",
                             "-ar", "16000", "-sample_fmt", "s16", out], capture_output=True)
        ok = r2.returncode == 0 and os.path.exists(out) and os.path.getsize(out) > 16000 * 2 * 3
        if not ok and os.path.exists(out): os.remove(out)
    if os.path.exists(raw): os.remove(raw)
    return (code, x, ok)
rows = []; done = 0
with ThreadPoolExecutor(4) as ex:
    for code, x, ok in ex.map(run, jobs):
        done += 1
        if ok: rows.append([code, x["sound"], x["obs"], x["user"], x["lic"], f"https://www.inaturalist.org/observations/{x['obs']}"])
        if done % 50 == 0: print(f"{done}/{len(jobs)} ok={len(rows)}", flush=True)
with open("attribution.csv", "w", newline="") as f:
    w = csv.writer(f); w.writerow(["class", "sound_id", "observation_id", "recordist", "licence", "url"]); w.writerows(rows)
print("done", len(rows), "of", len(jobs))
