"""Install the update series on the board (or the emulator), check every byte and every prediction, and
optionally interrupt installs on purpose.

  python3 board.py <port or socket://host:port> <series_seed0.npz> [--chaos N] [--rounds R] [--log file]

  port      /dev/cu.usbserial-XXXX (USB-serial COM port of the board) or socket://127.0.0.1:4000 (esp32sim --uart-tcp)
  --chaos   number of installs to interrupt per round (default 0): before an install the board is told to
            restart at a random flash operation; the script then sends the same package again
  --rounds  erase everything and install the whole series this many times (default 1)

Needs pyserial and numpy. The series file comes from train_and_compare.py.
"""
import argparse, base64, random, struct, sys, time, zlib
import numpy as np
import serial
from inplace_core import N_WEIGHTS, AUX_FLOATS, reference_logits

PKG_MAGIC = 0x50555049


def make_package(old, new, aux, base_version, new_version, n_active):
    idx = np.nonzero(old != new)[0]
    body = struct.pack("<8I", PKG_MAGIC, base_version, new_version, n_active, zlib.crc32(new.tobytes()), len(aux), len(idx), 0)
    body += aux + b"".join(struct.pack("<HB", int(i), int(new[i])) for i in idx)
    return body + struct.pack("<I", zlib.crc32(body))


class Board:
    def __init__(self, url, log):
        self.s = serial.serial_for_url(url, baudrate=921600, timeout=1)
        self.log = log
        self.restarts = 0

    def say(self, line):
        self.s.write((line + "\n").encode())

    def wait(self, prefixes, seconds=60):
        """Next line starting with one of prefixes. A boot banner (READY) means the board restarted."""
        end = time.time() + seconds
        buf = b""
        while time.time() < end:
            buf += self.s.readline()
            if not buf.endswith(b"\n"):
                continue
            line = buf.decode(errors="replace").strip()
            buf = b""
            if self.log and line:
                self.log.write(line[:300] + "\n")
            for p in prefixes:
                if line.startswith(p):
                    return line
        raise TimeoutError(f"no {prefixes} within {seconds} s")

    def cmd(self, line, prefixes, seconds=60):
        self.say(line)
        return self.wait(prefixes, seconds)

    def status(self):
        line = self.cmd("STATUS", ["STATUS"])
        return dict(kv.split("=") for kv in line.split()[1:])

    def load(self, pkg):
        self.cmd(f"LOAD {len(pkg)}", ["OK 0", "ERROR"])
        for i in range(0, len(pkg), 3072):
            r = self.cmd("D " + base64.b64encode(pkg[i:i + 3072]).decode(), ["OK", "ERROR"])
            if r.startswith("ERROR"):
                raise RuntimeError(r)

    def install(self):
        """INSTALLED / ERROR line, or None if the board restarted (it prints READY after booting)."""
        r = self.cmd("INSTALL", ["INSTALLED", "ERROR", "READY"], 120)
        if r.startswith("READY"):
            self.restarts += 1
            return None
        return r

    def weights(self):
        out = bytearray()
        for off in range(0, N_WEIGHTS, 3072):
            n = min(3072, N_WEIGHTS - off)
            out += base64.b64decode(self.cmd(f"READW {off} {n}", ["W "]).split()[1])
        return np.frombuffer(bytes(out), dtype=np.uint8)

    def infer(self, xq):
        r = self.cmd("INFER " + base64.b64encode(xq.astype(np.int8).tobytes()).decode(), ["Y ", "ERROR"]).split()
        return int(r[1]), int(r[2]), np.array([float(v) for v in r[3:]], dtype=np.float32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("series")
    ap.add_argument("--chaos", type=int, default=0)
    ap.add_argument("--rounds", type=int, default=1)
    ap.add_argument("--tests", type=int, default=0, help="test recordings per update (0 = all)")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--log")
    a = ap.parse_args()
    z = np.load(a.series, allow_pickle=True)
    series_bytes, auxs, n_active, names = z["bytes"], z["aux"], z["n_active"], z["name"]
    test_x, test_y = z["test_x"], z["test_y"]
    rng = random.Random(a.seed)
    log = open(a.log, "w") if a.log else None
    b = Board(a.port, log)
    time.sleep(0.5)
    b.cmd("HELLO", ["READY"], 30)
    totals = dict(installs=0, interrupted=0, wrong_bytes=0, wrong_aux=0, predictions=0, mismatched=0, max_diff=0.0,
                  weight_erases=0, aux_erases=0, bank_changes=0, resumed=0, chaos_ops=[])
    for rnd in range(a.rounds):
        b.cmd("FACTORY", ["FACTORY"], 60)
        old = np.full(N_WEIGHTS, 0xFF, dtype=np.uint8)
        chaos_pick = set(rng.sample(range(len(series_bytes)), min(a.chaos, len(series_bytes))))
        for v in range(len(series_bytes)):
            new = series_bytes[v]
            pkg = make_package(old, new, auxs[v], v, v + 1, int(n_active[v]))
            interrupt = v in chaos_pick
            while True:
                b.load(pkg)
                if interrupt:
                    n = rng.randint(1, 2 + (int((old != new).sum()) and 230))
                    b.cmd(f"CHAOS {n}", ["OK chaos"])
                    totals["chaos_ops"].append(n)
                r = b.install()
                if r is None:                       # restarted part-way: check state, send it again
                    totals["interrupted"] += 1
                    b.status()
                    interrupt = rng.random() < 0.3  # sometimes interrupt the repeat as well
                    continue
                if r.startswith("ERROR"):
                    sys.exit(f"round {rnd} v{v + 1}: {r}")
                break
            kv = dict(x.split("=") for x in r.split()[1:])
            totals["installs"] += 1
            totals["weight_erases"] += int(kv["weight_erases"])
            totals["aux_erases"] += int(kv["aux_erases"])
            totals["bank_changes"] += int(kv["bank_change"])
            totals["resumed"] += int(kv["resumed"])
            got = b.weights()
            totals["wrong_bytes"] += int((got != new).sum())
            crc = b.cmd("CRC", ["CRC"]).split()
            totals["wrong_aux"] += int(int(crc[2].split("=")[1], 16) != zlib.crc32(auxs[v]))
            xs, ys = test_x[v], test_y[v]
            pick = range(len(ys)) if a.tests == 0 else rng.sample(range(len(ys)), min(a.tests, len(ys)))
            right = 0
            for i in pick:
                pred, us, logits = b.infer(xs[i])
                ref = reference_logits(new, auxs[v], xs[i], int(n_active[v]))
                totals["predictions"] += 1
                totals["mismatched"] += int(pred != int(np.argmax(ref)))
                totals["max_diff"] = max(totals["max_diff"], float(np.abs(logits[:n_active[v]] - ref[:n_active[v]]).max()))
                right += pred == ys[i]
            print(f"round {rnd + 1} v{v + 1} {names[v]:<16} {r[10:]}  bytes wrong {int((got != new).sum())}  "
                  f"test {right}/{len(pick)}", flush=True)
            old = new.copy()
    t = dict(totals)
    t["chaos_ops"] = f"{len(totals['chaos_ops'])} armed"
    print("TOTAL", t, "restarts seen", b.restarts)


if __name__ == "__main__":
    main()
