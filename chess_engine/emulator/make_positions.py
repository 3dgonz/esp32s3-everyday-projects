#!/usr/bin/env python3
"""Build the test position list: a 60-ply self-play game by the PC engine plus 30 FENs from ref/test.fen.
Writes positions.txt (one UCI 'position ...' command per line)."""
import subprocess, sys
pc, blob, fens, out = sys.argv[1:5]
moves = []
p = subprocess.Popen([pc, blob], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
p.stdout.readline()
for ply in range(60):
    p.stdin.write("position startpos" + (" moves " + " ".join(moves) if moves else "") + "\ngo\n"); p.stdin.flush()
    while True:
        l = p.stdout.readline().strip()
        if l.startswith("bestmove"):
            m = l.split()[1]; break
    if m == "0000": break
    moves.append(m)
p.stdin.write("quit\n"); p.stdin.close(); p.wait()
cmds = ["position startpos" + (" moves " + " ".join(moves[:i]) if i else "") for i in range(len(moves))]
lines = [l.strip() for l in open(fens) if l.strip()]
cmds += ["position fen " + lines[i] for i in range(17, len(lines), len(lines) // 30)][:30]
open(out, "w").write("\n".join(cmds) + "\n")
print(len(cmds), "positions; self-play game:", " ".join(moves))
