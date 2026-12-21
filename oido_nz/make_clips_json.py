#!/usr/bin/env python3
"""Write the clips list that Oído's esp32/tools/board_bench.py reads, with the desktop build's transcripts for comparison.

usage: python3 make_clips_json.py clips_dir host.tsv refs.tsv > clips.json
  host.tsv: the output of esp32/host/tasr_cli (path <tab> transcript), run with the same model and decoder settings as the board
  refs.tsv: name <tab> reference text (name = WAV file name without .wav)
"""
import json, os, sys, wave, glob
clips_dir, host_tsv, refs_tsv = sys.argv[1:4]
host = {os.path.basename(l.split('\t')[0])[:-4]: l.rstrip('\n').split('\t', 1)[1] for l in open(host_tsv) if '\t' in l}
refs = dict(l.rstrip('\n').split('\t', 1) for l in open(refs_tsv) if '\t' in l)
out = []
for f in sorted(glob.glob(os.path.join(clips_dir, '*.wav'))):
    k = os.path.basename(f)[:-4]
    w = wave.open(f)
    assert w.getframerate() == 16000 and w.getnchannels() == 1 and w.getsampwidth() == 2, f
    out.append({"path": os.path.abspath(f), "ref": refs[k], "dur": round(w.getnframes() / 16000, 3), "host_hyp": host.get(k, "")})
json.dump(out, sys.stdout, indent=1)
