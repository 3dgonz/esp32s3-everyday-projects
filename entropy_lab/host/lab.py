"""Run the entropy_lab experiments and save the raw data.

  python3 lab.py states  --rounds 6      # five RNG states, 3 MiB each per round
  python3 lab.py windows --trials 127    # burst windows inside one Wi-Fi association
  python3 lab.py resets  --trials 128    # first burst window after each EN reset
  python3 lab.py sram    --each 10       # .noinit SRAM after EN reset and esp_restart
  python3 lab.py loss    --trials 100    # diagnostic: does sampling during the burst drop packets?

Needs pyserial. Data goes to ./data (or --out). Every boot's INFO line (reset
reason, first RNG words, SRAM hash) is appended to boots.jsonl.
"""
import argparse, json, os, socket, struct, threading, time

from board import Board, parse_window, send_burst

SLOT = 3 * 1024 * 1024
NONCE = bytes.fromhex("3d60000000000000000000000000c0de")  # public, fixed for every trial


def log_boot(out, info, phase):
    info = dict(info, phase=phase, t=time.time())
    with open(os.path.join(out, "boots.jsonl"), "a") as f:
        f.write(json.dumps(info) + "\n")


def append(out, name, data):
    with open(os.path.join(out, name), "ab") as f:
        f.write(data)


def stream_udp(ip, stop):
    """Steady 1 kHz stream of 64-byte UDP packets to the board (dropped by the board)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    t = time.perf_counter()
    while not stop.is_set():
        s.sendto(b"AEBX" + bytes(60), (ip, 4445))
        t += 0.001
        while time.perf_counter() < t:
            pass


def states(b, out, rounds):
    meta = []
    for r in range(rounds):
        b.reset()
        info = b.info(); log_boot(out, info, "states")
        rec = {"round": r}
        for cond in ("rfoff", "sar"):
            t = b.cmd(f"cap {cond} {SLOT}", "CAP", 60)
            rec[cond] = t
        rec["wifi"] = b.wifi()
        for cond in ("rfoff", "sar"):
            append(out, f"{cond}.bin", b.get(f"/cap?slot={cond}"))
        for cond in ("idle", "scan", "stream"):
            stop = threading.Event()
            th = None
            if cond == "stream":
                th = threading.Thread(target=stream_udp, args=(b.ip, stop), daemon=True); th.start()
            rec[cond] = json.loads(b.get(f"/run?cond={cond}&n={SLOT}"))
            stop.set()
            if th: th.join()
            append(out, f"{cond}.bin", b.get("/cap?slot=wifi"))
        meta.append(rec)
        print(r, {k: (v if isinstance(v, str) else v.get("us")) for k, v in rec.items() if k != "round"}, flush=True)
    with open(os.path.join(out, "states.json"), "a") as f:
        f.write(json.dumps(meta) + "\n")


def windows(b, out, trials):
    b.reset(); log_boot(out, b.info(), "windows"); b.wifi()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sock.settimeout(2.0)
    replies = []
    for t in range(trials):
        _, rep = send_burst(b.ip, t, NONCE, sock=sock)
        replies.append(rep)
        time.sleep(0.05)
    n = json.loads(b.get("/status"))["windows"]
    with open(os.path.join(out, "windows.bin"), "wb") as f:
        for i in range(n):
            f.write(b.get(f"/win?i={i}"))
    print("windows on board:", n, "replies:", sum(r is not None for r in replies))


def resets(b, out, trials):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sock.settimeout(2.0)
    done = 0
    for t in range(trials):
        for attempt in range(3):
            try:
                b.reset(); log_boot(out, b.info(), "resets"); b.wifi()
                time.sleep(0.3)
                _, rep = send_burst(b.ip, t, NONCE, sock=sock)
                if rep is None:
                    raise RuntimeError("no reply")
                append(out, "resets.bin", b.get("/win?i=0"))
                done += 1
                break
            except Exception as e:  # noqa: BLE001 - log and retry
                print("trial", t, "attempt", attempt, "failed:", e, flush=True)
        if t % 16 == 0:
            print("reset trial", t, rep, flush=True)
    print("complete windows:", done, "of", trials)


def loss(b, out, trials):
    """Diagnostic, not in the paper: alternate normal windows with windows that take
    no RNG bytes while packets arrive, and compare how many packets got through."""
    b.reset(); log_boot(out, b.info(), "loss"); b.wifi()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); sock.settimeout(2.0)
    got = {"sample_during": [], "sample_after": []}
    for t in range(trials):
        mode = "sample_during" if t % 2 == 0 else "sample_after"
        _, rep = send_burst(b.ip, t, NONCE, sample_bytes=8192 if mode == "sample_during" else 0, sock=sock)
        got[mode].append(int(rep.split()[2].split("/")[0]) if rep else 0)
        time.sleep(0.05)
    res = {m: {"windows": len(v), "packets": sum(v), "expected": 64 * len(v), "complete": sum(x == 64 for x in v)} for m, v in got.items()}
    with open(os.path.join(out, "loss.json"), "w") as f:
        json.dump(res, f, indent=1)
    print(res)


def sram(b, out, each):
    results = []
    for how in ("en_reset", "esp_restart"):
        b.reset()
        for k in range(each):
            for pat in ("00", "ff", "aa", "55"):  # interleaved, as in the paper
                assert "ok" in b.cmd(f"fill {pat}", "FILLED")
                if how == "en_reset":
                    b.reset()
                else:
                    b.s.write(b"restart\n"); b.wait("READY", 10)
                info = b.info(); log_boot(out, info, "sram-" + how)
                dump = bytes.fromhex(b.cmd("dumpsram", "SRAM", 10).split()[1])
                results.append({"how": how, "pattern": pat, "reset": info["reset"], "dump": dump.hex()})
        print(how, "done", flush=True)
    with open(os.path.join(out, "sram.jsonl"), "w") as f:
        for r in results:
            f.write(json.dumps(r) + "\n")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("phase", choices=["states", "windows", "resets", "sram", "loss"])
    ap.add_argument("--port", default=os.environ.get("ESP_PORT", "/dev/cu.usbserial-0001"))
    ap.add_argument("--out", default="data")
    ap.add_argument("--rounds", type=int, default=6)
    ap.add_argument("--trials", type=int, default=127)
    ap.add_argument("--each", type=int, default=10)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    board = Board(a.port)
    {"states": lambda: states(board, a.out, a.rounds),
     "windows": lambda: windows(board, a.out, a.trials),
     "resets": lambda: resets(board, a.out, a.trials),
     "sram": lambda: sram(board, a.out, a.each),
     "loss": lambda: loss(board, a.out, a.trials)}[a.phase]()
