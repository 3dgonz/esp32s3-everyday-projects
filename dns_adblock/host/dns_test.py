#!/usr/bin/env python3
"""Desktop checks for the dns_adblock sketch. Standard library only.

  python3 dns_test.py list   hosts.txt                 # hash the list the way the board does, look for collisions
  python3 dns_test.py check  <board-ip> hosts.txt      # compare the board's answers with the list
  python3 dns_test.py time   <board-ip> hosts.txt [other-resolver ...]   # reply times
  python3 dns_test.py spaced <board-ip> [count]        # one blocked lookup a second
  python3 dns_test.py burst  <board-ip> [count]        # many lookups at once

hosts.txt is a copy of https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts
"""
import random, select, socket, statistics, struct, sys, time

SITES = """google.com youtube.com wikipedia.org github.com apple.com microsoft.com amazon.com netflix.com
stuff.co.nz nzherald.co.nz rnz.co.nz trademe.co.nz metservice.com govt.nz ird.govt.nz anz.co.nz asb.co.nz
westpac.co.nz kiwibank.co.nz spark.co.nz 2degrees.nz countdown.co.nz paknsave.co.nz mitre10.co.nz bunnings.co.nz
pbtech.co.nz airnewzealand.co.nz at.govt.nz tvnz.co.nz neon.co.nz bbc.co.uk theguardian.com reddit.com
stackoverflow.com cloudflare.com mozilla.org python.org arduino.cc espressif.com 3dgo.co.nz""".split()

def fnv(name):
    h = 14695981039346656037
    for c in name.encode():
        h = ((h ^ c) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h

def read_list(path):
    """Same rules as domainFromLine() in the sketch."""
    names = set()
    for line in open(path, encoding="utf-8", errors="replace"):
        parts = line.split("#")[0].split()
        if not parts: continue
        if len(parts) > 1:
            if parts[0] != "0.0.0.0": continue
            parts = parts[1:]
        d = parts[0].lower()
        if "." not in d or all(c in "0123456789.:" for c in d): continue
        names.add(d)
    return names

def blocked_by(name, hashes, subdomains=True):
    s, first = name, True
    while "." in s:
        if (first or subdomains) and fnv(s) in hashes: return s
        s, first = s.split(".", 1)[1], False
    return None

def query(name, qtype=1):
    q = struct.pack(">HHHHHH", random.getrandbits(16), 0x0100, 1, 0, 0, 0)
    for label in name.split("."): q += bytes([len(label)]) + label.encode()
    return q + b"\0" + struct.pack(">HH", qtype, 1)

def ask(sock, server, name, qtype=1, timeout=2.0):
    """Returns (ms, rcode, answer count, first address or None); ms is None on timeout."""
    q = query(name, qtype); t0 = time.perf_counter()
    sock.sendto(q, (server, 53)); sock.settimeout(timeout)
    try:
        while True:
            r, _ = sock.recvfrom(2048)
            if r[:2] == q[:2]: break
    except socket.timeout:
        return None, None, 0, None
    ms = (time.perf_counter() - t0) * 1000
    an = struct.unpack(">H", r[6:8])[0]; first = None
    if an and r[len(q):len(q) + 2] == b"\xc0\x0c":
        rd = struct.unpack(">H", r[len(q) + 10:len(q) + 12])[0]
        first = r[len(q) + 12:len(q) + 12 + rd]
    return ms, r[3] & 15, an, first

def summary(label, ms, sent):
    ms = sorted(ms)
    if not ms: print(f"{label:34s} no replies"); return
    print(f"{label:34s} n={len(ms):4d}/{sent}  median {statistics.median(ms):6.1f}  mean {statistics.mean(ms):6.1f}  "
          f"p95 {ms[int(len(ms) * .95) - 1]:6.1f}  max {ms[-1]:6.1f} ms")

def main():
    if len(sys.argv) < 3: sys.exit(__doc__)
    mode = sys.argv[1]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    random.seed(1)
    if mode == "list":
        names = sorted(read_list(sys.argv[2])); print(len(names), "names")
        for bits in (32, 40, 64):
            seen = {}; clash = 0
            for n in names:
                h = fnv(n) >> (64 - bits) if bits < 64 else fnv(n)
                clash += h in seen; seen[h] = n
            print(f"{bits}-bit hashes: {clash} pairs of listed names share a hash; "
                  f"chance an unlisted name matches by accident: 1 in {2 ** bits / len(names):,.0f}")
        hashes = {fnv(n) for n in names}
        for n in SITES + ["www." + x for x in SITES]:
            hit = blocked_by(n, hashes)
            if hit: print("would block", n, "because of", hit)
    elif mode == "check":
        board = sys.argv[2]; names = sorted(read_list(sys.argv[3])); hashes = {fnv(n) for n in names}
        sample = random.sample(names, 500); bad = 0
        for n in sample:
            ms, rc, an, a = ask(s, board, n)
            bad += not (rc == 0 and a == b"\0\0\0\0")
        print(f"listed names answered 0.0.0.0: {500 - bad}/500")
        bad = 0
        for n in sample[:200]:
            ms, rc, an, a = ask(s, board, "zz9." + n, 28)
            bad += not (rc == 0 and a == bytes(16))
        print(f"subdomains of listed names answered :: (AAAA): {200 - bad}/200")
        bad = 0
        for n in sample[:100]:
            ms, rc, an, a = ask(s, board, n, 65)
            bad += not (rc == 0 and an == 0)
        print(f"HTTPS-record lookups for listed names answered empty: {100 - bad}/100")
        same = 0; ref = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for n in SITES:
            if blocked_by(n, hashes): print("  (listed, skipped)", n); same += 1; continue
            b = ask(s, board, n); d = ask(ref, "1.1.1.1", n)
            ok = b[1] == d[1] and (b[2] > 0) == (d[2] > 0) and b[3] != b"\0\0\0\0"
            same += ok
            if not ok: print("  differs:", n, b, d)
        print(f"ordinary sites resolved like 1.1.1.1 does: {same}/{len(SITES)}")
        ms, rc, an, a = ask(s, board, "use-application-dns.net"); print("Firefox canary rcode:", rc, "(3 = no such name)")
    elif mode == "time":
        board = sys.argv[2]; names = sorted(read_list(sys.argv[3])); sample = random.sample(names, 300)
        t = [ask(s, board, n)[0] for n in sample]
        summary("board, blocked name", [x for x in t if x], len(t))
        for server in [board] + sys.argv[4:] + ["1.1.1.1"]:
            for n in SITES: ask(s, server, n)  # warm the caches so every resolver is compared on the same footing
            t = [ask(s, server, SITES[i % len(SITES)])[0] for i in range(300)]
            summary(("board, passed on" if server == board else "direct to " + ("1.1.1.1" if server == "1.1.1.1" else "other resolver")),
                    [x for x in t if x], len(t))
    elif mode == "spaced":  # one lookup a second, the way an idle house behaves
        board = sys.argv[2]; n = int(sys.argv[3]) if len(sys.argv) > 3 else 40; t = []
        for i in range(n):
            t.append(ask(s, board, f"s{i}.doubleclick.net")[0]); time.sleep(1)
        summary("board, blocked, 1 s apart", [x for x in t if x], n)
    elif mode == "burst":
        board = sys.argv[2]; count = int(sys.argv[3]) if len(sys.argv) > 3 else 1000
        s.setblocking(False); sent = {}; got = 0; t0 = time.perf_counter(); i = 0; lat = []
        while (i < count or sent) and time.perf_counter() - t0 < 30:
            while i < count and len(sent) < 40:
                name = (f"b{i}.doubleclick.net" if i % 2 else SITES[i % len(SITES)]); q = query(name)
                s.sendto(q, (board, 53)); sent[q[:2]] = time.perf_counter(); i += 1
            if select.select([s], [], [], 0.05)[0]:
                while True:
                    try: r, _ = s.recvfrom(2048)
                    except BlockingIOError: break
                    if r[:2] in sent: lat.append((time.perf_counter() - sent.pop(r[:2])) * 1000); got += 1
            for k in [k for k, v in sent.items() if time.perf_counter() - v > 3]: del sent[k]
        dt = time.perf_counter() - t0
        summary(f"burst, 40 in flight", lat, count); print(f"{got}/{count} answered in {dt:.1f} s = {got / dt:.0f} lookups/s")

if __name__ == "__main__":
    main()
