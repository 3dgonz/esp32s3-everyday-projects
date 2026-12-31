"""Interrupted installs followed by a full power-off in the esp32sim emulator: the board is told to restart at
a random flash operation of an install, then the whole emulator is stopped (it saves its flash to a file)
and started again from that file, as after pulling the plug. Then the board's own report is checked and
the update is sent again until it is complete.

  export ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms
  python3 power_cut.py <build dir with flash_model_update.ino.bin> <series_seed0.npz> <scratch dir> [rounds]

Each round starts from blank flash and installs the six versions of the series; the first attempt at each
version is interrupted, and a repeat is interrupted again with probability 0.5. Once a version is complete,
every weight byte, the aux checksum and five predictions are compared with the server's.
Limits: an emulated flash operation never stops half-way, so there are no half-programmed or unstable
cells, and a cut by wall-clock time could not be used: the emulator always finished the install (a few ms
of emulated time) before the stop signal took effect.
"""
import os, random, signal, socket, subprocess, sys, time, zlib
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host"))
from board import Board, make_package
from inplace_core import N_WEIGHTS, reference_logits

build, series, work = sys.argv[1], sys.argv[2], sys.argv[3]
rounds = int(sys.argv[4]) if len(sys.argv) > 4 else 3
img = os.path.join(build, "flash_model_update.ino")
os.makedirs(work, exist_ok=True)
flash = os.path.join(work, "flash.bin")
PORT = 4600
z = np.load(series, allow_pickle=True)
rng = random.Random(11)
stats = dict(starts=0, cuts=0, wrong_model_runs=0,
             wrong_bytes=0, wrong_aux=0, installs=0, weight_erases=0, predictions=0, mismatched=0)


def start():
    log = open(os.path.join(work, "sim.log"), "a")
    p = subprocess.Popen([os.environ["ESP32SIM"], "--board", "none", "--boot", "rom", "--console", "uart0", "--no-dump",
                          "--flash-mb", "16", "--psram-mb", "8", "--flash-file", flash,
                          "--bootloader", img + ".bootloader.bin", "--ptable", img + ".partitions.bin", "--app", img + ".bin",
                          "--uart-tcp", f"127.0.0.1:{PORT}", "--realtime", "--max-seconds", "600"],
                         stdout=log, stderr=subprocess.STDOUT)
    for _ in range(100):                       # wait for the UART port
        try:
            socket.create_connection(("127.0.0.1", PORT), 0.2).close()
            break
        except OSError:
            time.sleep(0.1)
    time.sleep(0.2)
    b = Board(f"socket://127.0.0.1:{PORT}", None)
    b.cmd("HELLO", ["READY"], 60)
    stats["starts"] += 1
    return p, b


def stop(p, b):
    b.s.close()
    p.send_signal(signal.SIGTERM)              # the emulator writes its flash file and exits
    p.wait(60)


for rnd in range(rounds):
    if os.path.exists(flash):
        os.remove(flash)
    p, b = start()
    b.cmd("FACTORY", ["FACTORY"], 60)
    old = np.full(N_WEIGHTS, 0xFF, dtype=np.uint8)
    for v in range(len(z["bytes"])):
        new, aux, na = z["bytes"][v], z["aux"][v], int(z["n_active"][v])
        pkg = make_package(old, new, aux, v, v + 1, na)
        cut, was_cut = True, False
        while True:
            st = b.status()
            # Whatever happened, the board must report either the old complete version, the new one,
            # or the new one as pending (new aux, some weights written) - never anything else.
            if not ((st["v"] == str(v) and st["pending"] == "0") or st["v"] == str(v + 1) or
                    (st["pending"] == "1" and st["pending_v"] == str(v + 1))):
                stats["wrong_model_runs"] += 1
                print("UNEXPECTED STATE", st, flush=True)
            if was_cut:                        # where did the cut land? (the board's own report)
                key = "after_done" if st["v"] == str(v + 1) else "while_pending" if st["pending"] == "1" else "before_aux_valid"
                stats["cut_" + key] = stats.get("cut_" + key, 0) + 1
            if st["v"] == str(v + 1):
                break
            b.load(pkg)
            if cut:
                b.cmd(f"CHAOS {rng.randint(1, 240)}", ["OK chaos"])
                b.install()                    # returns early if the board restarted part-way
                stats["cuts"] += 1
                stop(p, b)                     # power off, then a cold start from the saved flash
                p, b = start()
                cut, was_cut = rng.random() < 0.5, True
            else:
                line = b.install()
                if line is None or line.startswith("ERROR"):
                    sys.exit(f"round {rnd} v{v + 1}: {line}")
                stats["weight_erases"] += int(line.split("weight_erases=")[1].split()[0])
                was_cut = False
        stats["installs"] += 1
        got = b.weights()
        stats["wrong_bytes"] += int((got != new).sum())
        crc = b.cmd("CRC", ["CRC"]).split()
        stats["wrong_aux"] += int(int(crc[2].split("=")[1], 16) != zlib.crc32(aux))
        xs = z["test_x"][v]
        for i in rng.sample(range(len(xs)), 5):
            pred, us, logits = b.infer(xs[i])
            stats["predictions"] += 1
            stats["mismatched"] += int(pred != int(np.argmax(reference_logits(new, aux, xs[i], na))))
        print(f"round {rnd + 1} v{v + 1}: bytes wrong {int((got != new).sum())}, so far {stats}", flush=True)
        old = new.copy()
    stop(p, b)
print("TOTAL", stats)
