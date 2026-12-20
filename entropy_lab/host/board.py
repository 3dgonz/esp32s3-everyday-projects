"""Serial and network helpers for entropy_lab (pyserial, standard library otherwise)."""
import os, socket, struct, termios, time, urllib.request

import serial


class Board:
    def __init__(self, port, baud=115200):
        self.s = serial.Serial(port, baud, timeout=0.2)
        self.ip = None

    def reset(self):
        """Pull EN low with RTS (a chip reset; USB power stays on)."""
        self.s.dtr = False
        self.s.rts = True
        time.sleep(0.12)
        termios.tcflush(self.s.fileno(), termios.TCIOFLUSH)
        self.s.reset_input_buffer()
        self.s.rts = False
        return self.wait("READY", 10)

    def wait(self, prefix, timeout):
        end = time.time() + timeout
        buf = b""
        while time.time() < end:
            buf += self.s.read(4096)
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode("utf-8", "replace").strip()
                if text.startswith(prefix):
                    return text
        raise TimeoutError(f"no '{prefix}' within {timeout}s")

    def cmd(self, line, expect, timeout=10):
        self.s.write((line + "\n").encode())
        return self.wait(expect, timeout)

    def info(self):
        t = self.cmd("info", "INFO")
        return dict(kv.split("=", 1) for kv in t.split()[1:])

    def wifi(self):
        t = self.cmd("wifi", "WIFI", 30)
        if "fail" in t:
            raise RuntimeError(t)
        self.ip = t.split("ip=")[1].split()[0]
        return t

    def get(self, path, timeout=120):
        with urllib.request.urlopen(f"http://{self.ip}{path}", timeout=timeout) as r:
            return r.read()


START_FMT = "<4sI16sHII"  # magic, trial, nonce, count, interval_us, sample_bytes


def send_burst(ip, trial, nonce, count=64, interval_us=1000, sample_bytes=8192, delay_s=0.020, sock=None):
    """Public burst: START, wait 20 ms, then `count` 64-byte packets every interval_us."""
    own = sock is None
    if own:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.settimeout(2.0)
    start = struct.pack(START_FMT, b"AEB1", trial, nonce, count, interval_us, sample_bytes)
    sock.sendto(start, (ip, 4444))
    t = time.perf_counter() + delay_s
    payload = b"AEBP" + bytes(60)  # constant payload, as in the paper's main run
    for _ in range(count):
        while time.perf_counter() < t:
            pass
        sock.sendto(payload, (ip, 4444))
        t += interval_us / 1e6
    try:
        reply = sock.recv(200).decode()
    except socket.timeout:
        reply = None
    if own:
        sock.close()
    return start, reply


WINDOW_FMT = "<8192s64IHHII40s32s32s32s"


def parse_window(b):
    W, *rest = struct.unpack_from(WINDOW_FMT, b)
    J = rest[:64]
    received, expected, trial, window_us, start, rho, tau, seed = rest[64:]
    return dict(W=W, J=list(J[:received]), received=received, expected=expected, trial=trial,
                window_us=window_us, start=start, rho=rho, tau=tau, seed=seed)
