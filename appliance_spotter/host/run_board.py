"""Drive appliance_spotter over serial and save what it prints.

  python3 run_board.py PORT replay  out.txt            # flash replay + timing
  python3 run_board.py PORT live    out.txt N [delay]  # send the first N house-3
                                                      # readings as "W ..." lines
Needs pyserial. Live mode uses data/b3_mains.f32 (made by train.py).
"""
import sys
import time

import numpy as np
import serial


def open_board(port):
    # Open without touching DTR/RTS, drain whatever the USB-serial driver still
    # holds (it can replay old bytes), then reset the board with RTS.
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.3
    s.dtr = s.rts = False
    s.open()
    t0 = time.time()
    while time.time() - t0 < 2:
        s.read(65536)
    s.reset_input_buffer()
    s.rts = True
    time.sleep(0.15)
    s.rts = False
    t0 = time.time()
    buf = b""
    while time.time() - t0 < 8 and b"free heap" not in buf:
        buf += s.read(4096)
    return s, buf.decode(errors="replace")


def main():
    port, mode, out = sys.argv[1], sys.argv[2], sys.argv[3]
    s, boot = open_board(port)
    lines = [ln for ln in boot.splitlines() if ln.strip()]
    if mode == "replay":
        s.reset_input_buffer()
        s.write(b"replay\n")
        t0 = time.time()
        buf = b""
        while time.time() - t0 < 300 and b"TIME wall" not in buf:
            buf += s.read(65536)
        time.sleep(0.3)
        buf += s.read(65536)
        lines += buf.decode(errors="replace").splitlines()
    else:
        n = int(sys.argv[4])
        delay = float(sys.argv[5]) if len(sys.argv) > 5 else 0.0
        mains = np.fromfile("data/b3_mains.f32", dtype=np.float32)[:n]
        s.write(b"reset\n")
        time.sleep(0.2)
        got = b""
        for i, w in enumerate(mains):
            s.write(f"W {w:.2f}\n".encode())
            if delay:
                time.sleep(delay)
            if i % 200 == 0:
                s.flush()
                got += s.read(s.in_waiting or 0)
        s.flush()
        time.sleep(2)
        got += s.read(65536)
        lines += got.decode(errors="replace").splitlines()
    s.close()
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")
    print(f"saved {len(lines)} lines to {out}")


if __name__ == "__main__":
    main()
