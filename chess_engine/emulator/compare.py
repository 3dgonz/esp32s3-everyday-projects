#!/usr/bin/env python3
"""Compare the engine's answers in an emulator (or board) log with the PC build's answers.
  python3 compare.py pc_results.txt emulator.log
Each position gives 'info depth 1 score cp N ... pv M', 'info string winprob W legal L' and 'bestmove M'
(or 'info string forced move' + 'bestmove'). Times are left out of the comparison."""
import re, sys

def results(path):
    out, cur = [], []
    for line in open(path, errors="replace"):
        line = line.strip()
        if line.startswith("info depth"):
            cur.append(re.sub(r" time \d+", "", line))
        elif line.startswith(("info string winprob", "info string forced")):
            cur.append(line)
        elif line.startswith("bestmove"):
            cur.append(line); out.append(" | ".join(cur)); cur = []
    return out

def times(path):
    return [int(m) for m in re.findall(r"info depth 1 .* time (\d+) ", open(path, errors="replace").read())]

pc, emu = results(sys.argv[1]), results(sys.argv[2])
same = sum(a == b for a, b in zip(pc, emu))
print(f"positions: PC {len(pc)}, emulator {len(emu)}; identical answers: {same}/{min(len(pc), len(emu))}")
for i, (a, b) in enumerate(zip(pc, emu)):
    if a != b:
        print(f"position {i + 1} differs:\n  PC  {a}\n  emu {b}")
t = times(sys.argv[2])
if t:
    print(f"emulated think time (not real board speed): {min(t)}-{max(t)} ms over {len(t)} searches")
