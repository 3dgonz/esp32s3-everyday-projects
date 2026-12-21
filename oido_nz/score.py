#!/usr/bin/env python3
"""Score a board run written by Oído's esp32/tools/board_bench.py.

usage: python3 score.py board_run.json [-v]
Prints, per group of clips (the file-name prefix before the first digit or underscore), the word error rate of the
board's transcripts and of the desktop build's, how many board transcripts equal the desktop build's, and the
real-time factor (seconds of computing per second of audio; below 1 is faster than speech).
In a stream-only build (TASR_EXTRA_CFG=sdkconfig.streamonly) the transcript is the streaming one (SHYP), and
board_bench.py's own "!=host" flags compare the empty HYP line; this script uses SHYP.
Text is lower-cased and stripped of punctuation before scoring, like Oído's own scripts.
"""
import json, os, re, sys


def words(t):
    return re.sub(r"[^a-z0-9' ]+", " ", t.lower()).split()


def edits(a, b):
    d = list(range(len(b) + 1))
    for i, x in enumerate(a, 1):
        p, d[0] = d[0], i
        for j, y in enumerate(b, 1):
            p, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, p + (x != y))
    return d[-1]


def group(path):
    n = os.path.basename(path)
    return re.split(r"[_\d]", n, 1)[0] or n


run = json.load(open(sys.argv[1]))
verbose = "-v" in sys.argv
g = {}
for c in run["clips"]:
    r = words(c["ref"])
    hyp = c.get("shyp") or c.get("hyp", "")   # stream-only builds print the transcript on the SHYP line and leave HYP empty
    s = g.setdefault(group(c["path"]), dict(n=0, words=0, board=0, host=0, same=0, audio=0.0, compute=0.0))
    s["n"] += 1
    s["words"] += len(r)
    s["board"] += edits(r, words(hyp))
    s["host"] += edits(r, words(c.get("host_hyp", "")))
    s["same"] += hyp == c.get("host_hyp")
    s["audio"] += c["audio"]
    s["compute"] += c["rtf"] * c["audio"]
    if verbose:
        print(f"{os.path.basename(c['path']):24s} RTF {c['rtf']:.2f} {'==' if hyp == c.get('host_hyp') else '!='}host | {hyp}")
print(f"{'group':10s} {'clips':>5s} {'words':>5s} {'WER board':>9s} {'WER desktop':>11s} {'same text':>9s} {'audio s':>7s} {'RTF':>5s}")
tot = dict(n=0, words=0, board=0, host=0, same=0, audio=0.0, compute=0.0)
for k, s in sorted(g.items()):
    for f in tot:
        tot[f] += s[f]
    g[k] = s
for k, s in sorted(g.items()) + [("all", tot)]:
    print(f"{k:10s} {s['n']:5d} {s['words']:5d} {100 * s['board'] / s['words']:8.1f}% {100 * s['host'] / s['words']:10.1f}% "
          f"{s['same']:4d}/{s['n']:<4d} {s['audio']:7.1f} {s['compute'] / s['audio']:5.2f}")
