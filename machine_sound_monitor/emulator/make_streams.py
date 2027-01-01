"""Build the emulator test recordings from make_model.py's output (OUT_DIR/stream.pcm etc.).
  stream2.wav: the 260 s test stream, 20 s of silence (pump off), 2 normal clips,
               6 normal clips (relearning after BOOT), 2 faulty clips            = 380 s
  stream3.wav: after a reboot with the saved profile: 2 normal, then 2 faulty clips
usage: python make_streams.py WORK_DIR OUT_DIR"""
import sys, json, wave, pathlib
import numpy as np
work, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
meta = json.loads((work / "pump_6dB.json").read_text())
pcm = np.memmap(work / "pump_6dB.pcm", dtype="<i2", mode="r").reshape(len(meta), 160000)
used = {m["file"] for m in json.loads((out / "stream.json").read_text())}
normal = [i for i, m in enumerate(meta) if m["pump"] == "00" and m["label"] == 0 and m["file"] not in used]
fault = [i for i, m in enumerate(meta) if m["pump"] == "00" and m["label"] == 1 and m["file"] not in used]
rng = np.random.default_rng(5)
normal = list(rng.permutation(normal)); fault = list(rng.permutation(fault))
base = np.fromfile(out / "stream.pcm", dtype="<i2")
parts2 = [base, np.zeros(20 * 16000, "<i2")] + [pcm[i] for i in normal[:8]] + [pcm[i] for i in fault[:2]]
parts3 = [pcm[i] for i in normal[8:10]] + [pcm[i] for i in fault[2:4]]
for name, parts, files in (("stream2", parts2, ["(stream)", "(silence 20 s)"] + [meta[i]["file"] for i in normal[:8] + fault[:2]]),
                           ("stream3", parts3, [meta[i]["file"] for i in normal[8:10] + fault[2:4]])):
    x = np.concatenate(parts).astype("<i2"); x.tofile(out / f"{name}.pcm")
    with wave.open(str(out / f"{name}.wav"), "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(16000); w.writeframes(x.tobytes())
    (out / f"{name}.json").write_text(json.dumps(files, indent=1))
    print(name, len(x) // 16000, "s")
