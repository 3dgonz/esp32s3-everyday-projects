#!/usr/bin/env python3
"""Turn the benchmark's serial log into Markdown tables.

usage: summarise.py run.log
Prints median handshake time (ms), peak wolfSSL heap (bytes) and bytes on the
wire for each key exchange x certificate combination.
"""
import sys

KEX = ["ECDHE-P256", "X25519", "ML-KEM-512", "ML-KEM-768", "ML-KEM-1024", "X25519MLKEM768"]
AUTH = ["RSA-2048", "ECDSA-P256", "Ed25519", "ML-DSA-44", "ML-DSA-65", "ML-DSA-87"]

rows = {}
for line in open(sys.argv[1], errors="replace"):
    parts = line.strip().split(",")
    if parts[0] == "TLS":
        rows[(parts[1], parts[2])] = dict(p.split("=") for p in parts[4:])
    elif parts[0] in ("INFO", "PRIM", "FAIL", "DONE"):
        print(line.strip())

def table(title, cell):
    print(f"\n{title}\n")
    print("| Key exchange | " + " | ".join(AUTH) + " |")
    print("|---|" + "---:|" * len(AUTH))
    for k in KEX:
        print(f"| {k} | " + " | ".join(cell(rows[(k, a)]) if (k, a) in rows else "-" for a in AUTH) + " |")

table("Median handshake, ms", lambda r: r["median_ms"])
table("95th percentile, ms", lambda r: r["p95_ms"])
table("Peak wolfSSL heap, bytes", lambda r: r["peak_heap"])
table("Bytes sent / received during the handshake", lambda r: f'{r["tx"]} / {r["rx"]}')
