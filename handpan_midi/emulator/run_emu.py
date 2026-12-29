#!/usr/bin/env python3
"""Run the unmodified handpan_midi firmware in esp32sim and strike the pads.

Feeds made-up piezo waveforms (the same model as host/test_detect.cpp: a damped
oscillation, positive half only, 16.8 V clamp, the paper's 1 Mohm / 200 kohm
divider) into GPIO4..9 with esp32sim's `adcwave`, plugs a virtual USB host into
the USB-OTG port, and checks the hits the firmware prints on UART0.

    export ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms
    python3 run_emu.py ../build        # folder with handpan_midi.ino.{bin,bootloader.bin,partitions.bin}

The emulator does not model ADC conversion time or flash and PSRAM waits, so
the latencies it prints are not the board's. USB MIDI is not checked here: with
esp32sim main-724394f, Arduino-ESP32 3.3.12's TinyUSB device (even a five-line
USBMIDI sketch) never answered the virtual host's first GET_DESCRIPTOR, so the
MIDI messages show up only as "not sent" in the `show` line.
"""
import math, os, re, subprocess, sys, tempfile

build = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "build"))
image = os.path.join(build, "handpan_midi.ino")
work = tempfile.mkdtemp(prefix="handpan-emu-")
PINS = [4, 5, 6, 7, 8, 9]
NAMES = ["Bb3", "Db4", "Eb4", "Gb4", "Ab4", "Bb4"]
RATE = 20000  # samples per second in the waveform files

# (pad, time s, disc volts, ring Hz, decay s); expected = pads that should sound
STRIKES = [
    (0, 1.00, 3.0, 350, 0.004),   # soft
    (1, 1.30, 8.0, 350, 0.004),
    (2, 1.60, 20.0, 350, 0.004),  # hard
    (3, 1.90, 5.0, 350, 0.012),   # long ring ...
    (3, 1.93, 4.0, 350, 0.004),   # ... and a rebound 30 ms later: one note
    (4, 2.20, 10.0, 350, 0.004),  # two hands together
    (5, 2.2004, 9.0, 350, 0.004),
    (1, 2.50, 40.0, 350, 0.004),  # hard hit ...
    (2, 2.5002, 6.0, 350, 0.004), # ... leaking 15 % into the next pad: dropped
    (0, 2.80, 0.9, 350, 0.004),   # a knock on the table: under the threshold
]
EXPECT = [(0, "soft"), (1, ""), (2, "hard"), (3, ""), (4, ""), (5, ""), (1, "")]
START, END = 0.9, 3.0


def volts_at_pin(pad, t):
    v = 0.0
    for p, t0, a, f, tau in STRIKES:
        if p == pad and t >= t0 and t - t0 < 10 * tau:
            v += a * math.exp(-(t - t0) / tau) * math.sin(2 * math.pi * f * (t - t0))
    v = min(max(v, 0.0), 16.8)
    return v * 200 / 1200


script = os.path.join(work, "script.txt")
with open(script, "w") as s:
    s.write("0 waituart0 10 handpan_midi ready\n")
    for pad, pin in enumerate(PINS):
        wave = os.path.join(work, f"pad{pad}.txt")
        n = int((END - START) * RATE)
        with open(wave, "w") as w:
            w.write("\n".join(f"{volts_at_pin(pad, START + i / RATE):.4f}" for i in range(n)))
        s.write(f"{START} adcwave {pin} {wave} {RATE}\n")
    s.write("3.2 uart0 show\n")

cmd = [os.environ.get("ESP32SIM", "esp32sim"), "--board", "none", "--boot", "rom", "--console", "uart0", "--no-dump",
       "--flash-mb", "16", "--psram-mb", "8",
       "--bootloader", image + ".bootloader.bin", "--ptable", image + ".partitions.bin", "--app", image + ".bin",
       "--script", script, "--max-seconds", "4"]
run = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=600)
out = run.stdout + run.stderr
open(os.path.join(work, "log.txt"), "w").write(out)

hits = [(int(m.group(1)), m.group(2), int(m.group(3)), int(m.group(4)))
        for m in re.finditer(r"hit pad (\d) (\w+) peak (\d+) velocity (\d+)", out)]
for line in out.splitlines():
    if line.startswith(("hit pad", "usb ", "  pad ", "pads ", "handpan_midi")) or "[usb" in line:
        print(line)

ok = True
got = [h[0] for h in hits]
want = [p for p, _ in EXPECT]
if got != want:
    print("FAIL: pads", got, "expected", want)
    ok = False
else:
    v = {i: hits[i][3] for i in range(len(hits))}
    if not (v[0] < v[1] < v[2]):
        print("FAIL: velocity should rise with strike strength:", v[0], v[1], v[2])
        ok = False
if "knock-ons dropped 1" not in out:
    print("FAIL: expected one knock-on dropped")
    ok = False
print("log:", os.path.join(work, "log.txt"))
print("PASS" if ok else "FAILED")
sys.exit(0 if ok else 1)
