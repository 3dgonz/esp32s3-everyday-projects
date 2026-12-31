#!/usr/bin/env python3
"""Run every position through the PC engine; print one result line per position."""
import subprocess, sys
pc, blob, pos = sys.argv[1:4]
p = subprocess.Popen([pc, blob], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
cmds = [l.strip() for l in open(pos) if l.strip()]
p.stdin.write("".join(c + "\ngo\n" for c in cmds) + "quit\n"); p.stdin.close()
for l in p.stdout:
    l = l.strip()
    if l.startswith(("info depth", "info string winprob", "info string forced", "bestmove", "info string error")):
        print(l)
