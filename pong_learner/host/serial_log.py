"""Log the board's serial output to a file until the run is DONE.
usage: serial_log.py <port> <log> [max_minutes] [--reset]
Prints summary lines (BIN, DONE, STATUS, start-up) and keeps every line in <log>."""
import sys, time, serial
port, log = sys.argv[1], sys.argv[2]
max_min = float(sys.argv[3]) if len(sys.argv) > 3 and not sys.argv[3].startswith("--") else 120
s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.5
s.dtr = False      # keep GPIO0 high (BOOT not held)
s.rts = False
s.open()
if "--reset" in sys.argv:
    s.rts = True; time.sleep(0.15); s.rts = False
end = time.time() + max_min * 60
buf = b""
with open(log, "ab") as f:
    while time.time() < end:
        chunk = s.read(4096)
        if not chunk:
            continue
        f.write(chunk); f.flush()
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            t = line.decode("utf-8", "replace").rstrip()
            if t.startswith("EP "):
                continue
            print(time.strftime("%H:%M:%S"), t, flush=True)
            if t.startswith("DONE"):
                s.close(); sys.exit(0)
print("TIMEOUT", flush=True)
