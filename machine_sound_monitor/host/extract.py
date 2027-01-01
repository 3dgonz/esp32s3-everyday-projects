"""Unpack the MIMII pump recordings into raw 16-bit PCM, then run the C front end
(msm_host feat) so training and testing use exactly the board's features.

usage: python extract.py MIMII_PARQUET_DIR WORK_DIR
MIMII_PARQUET_DIR holds raw_audio_data/*.parquet from the Hugging Face mirror
huggingface.co/datasets/stdt1/mimii_pump_datasets (one channel per clip, floats).
The recordings are the MIMII dataset, H. Purohit et al. 2019, doi:10.5281/zenodo.3384388,
CC BY-SA 4.0. They are not included in this repository.
"""
import sys, re, json, glob, pathlib, subprocess
import numpy as np, pyarrow.parquet as pq

src, work = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
work.mkdir(parents=True, exist_ok=True)
host = pathlib.Path(__file__).resolve().parent / "msm_host"
# Stream clips to disk in arrival order (all of them would need ~4 GB of RAM), then
# write them out again sorted by (pump, normal/abnormal, number) for a stable order.
tmp, keys = {}, {}
for f in sorted(glob.glob(str(src / "*.parquet"))):
    for batch in pq.ParquetFile(f).iter_batches(batch_size=16, columns=["path", "data"]):
        paths = batch.column("path").to_pylist()
        flat = batch.column("data").flatten().flatten().to_numpy()
        per = len(flat) // len(paths)
        for i, path in enumerate(paths):
            m = re.search(r"(-?\d+)_dB_pump/pump/id_(\d+)/(normal|abnormal)/(\d+)\.wav", path.replace("\\", "/"))
            snr, pump, kind, num = m.groups()
            assert per == 160000, per
            pcm = np.clip(np.round(flat[i * per:(i + 1) * per] * 32768.0), -32768, 32767).astype("<i2")
            if snr not in tmp:
                tmp[snr] = open(work / f"pump_{snr}dB.unsorted", "wb"); keys[snr] = []
            tmp[snr].write(pcm.tobytes()); keys[snr].append((pump, kind, num))
for snr, fh in tmp.items():
    fh.close()
    raw = np.memmap(work / f"pump_{snr}dB.unsorted", dtype="<i2", mode="r").reshape(-1, 160000)
    order = sorted(range(len(keys[snr])), key=lambda i: keys[snr][i])
    with open(work / f"pump_{snr}dB.pcm", "wb") as out:
        for i in order:
            out.write(raw[i].tobytes())
    del raw
    (work / f"pump_{snr}dB.unsorted").unlink()
    meta = [{"pump": keys[snr][i][0], "label": int(keys[snr][i][1] == "abnormal"),
             "file": f"id_{keys[snr][i][0]}/{keys[snr][i][1]}/{keys[snr][i][2]}.wav", "secs": 10} for i in order]
    (work / f"pump_{snr}dB.json").write_text(json.dumps(meta))
    subprocess.run([str(host), "feat", str(work / f"pump_{snr}dB.pcm"), str(work / f"pump_{snr}dB.f32")], check=True)
    print(snr, "dB:", len(meta), "clips,", sum(m["label"] for m in meta), "faulty", flush=True)
