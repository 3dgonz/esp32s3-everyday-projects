#!/usr/bin/env python3
"""Check the board's speech against the same voice run on this computer.

For each test sentence: make the phoneme ids, have the board synthesise them (quietly), run
the numpy reference of the same voice here, and compare the two waveforms sample by sample.
Prints the correlation, the largest difference and the board's real-time factor (RTF).

    pip install "sanotts[piper]"
    python check.py --host talker.local
"""
import argparse
import io
import urllib.request
import wave

import numpy as np

from say import CACHE, sentences

TEXTS = [
    "Hello world.",
    "Dinner's ready.",
    "The washing machine has finished.",
    "It's bin night. Put the recycling out.",
    "She sells sea shells by the sea shore.",
    "The quick brown fox jumps over the lazy dog.",
    "It is seven forty five and the temperature is twenty one degrees.",
    "Kia ora, and welcome to Auckland.",
    "Please remember to take your keys, your wallet, and your phone before you leave the house this morning.",
]
GAP = 24000 * 250 // 1000  # the sketch's GAP_MS between sentences


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="talker.local")
    ap.add_argument("--save", help="folder to keep the board's WAV files in")
    a = ap.parse_args()
    from sanotts import nano_tiny

    w = nano_tiny.parse_blob((CACHE / "tiny_f16.bin").read_bytes())
    total_audio = total_ms = 0.0
    worst = 1.0
    print(f"{'ids':>4} {'audio s':>8} {'board ms':>9} {'RTF':>6} {'corr':>10} {'max diff':>9}  text")
    for n, text in enumerate(TEXTS):
        sents = sentences(text)
        body = ";".join(",".join(map(str, s)) for s in sents)
        req = urllib.request.Request(f"http://{a.host}/say?quiet=1", data=body.encode(),
                                     headers={"Content-Type": "text/plain"})
        with urllib.request.urlopen(req, timeout=180) as r:
            raw = r.read()
            ms, secs = float(r.headers["X-Synth-Ms"]), float(r.headers["X-Audio-S"])
        if a.save:
            open(f"{a.save}/board_{n}.wav", "wb").write(raw)
        with wave.open(io.BytesIO(raw)) as f:
            assert (f.getframerate(), f.getnchannels(), f.getsampwidth()) == (24000, 1, 2)
            board = np.frombuffer(f.readframes(f.getnframes()), dtype="<i2").astype(np.float64) / 32767
        parts = []
        for i, s in enumerate(sents):
            if i:
                parts.append(np.zeros(GAP))
            parts.append(np.clip(np.asarray(nano_tiny.synthesize_ids(w, s), dtype=np.float64), -1, 1))
        ref = np.concatenate(parts)
        if len(ref) != len(board):
            print(f"LENGTH MISMATCH board {len(board)} vs computer {len(ref)}: {text}")
            worst = 0.0
            continue
        corr = float(np.corrcoef(board, ref)[0, 1])
        diff = float(np.abs(board - ref).max())
        worst = min(worst, corr)
        total_audio += secs
        total_ms += ms
        print(f"{sum(map(len, sents)):>4} {secs:>8.2f} {ms:>9.0f} {ms / 1000 / secs:>6.3f} {corr:>10.7f} {diff:>9.5f}  {text}")
    print(f"total: {total_audio:.2f} s of speech in {total_ms / 1000:.2f} s, RTF {total_ms / 1000 / total_audio:.3f}, "
          f"lowest correlation {worst:.7f}")
    return 0 if worst > 0.999 else 1


if __name__ == "__main__":
    raise SystemExit(main())
