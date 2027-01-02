"""Shared helpers for the retro_clock emulator tests: build a test variant, run it in esp32sim
with an emulated SH1106 OLED and WS2812 LED, read the screen back from the "dump" command,
decode the seven-segment digits and save PNGs.

Needs arduino-cli, ESP32SIM (the esp32sim-main-724394f program or newer) and ESP32SIM_ROM_DIR.
Run with:  uv run --with pillow --with websockets python host/<test>.py
"""
import asyncio, hashlib, json, os, re, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
SKETCH = os.path.dirname(HERE)
FQBN = "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB"
OUT = os.path.join(HERE, "out")


def build(defines):
    """Compile the sketch with extra -D flags; returns the build folder (cached by flags)."""
    flags = " ".join(f"-D{d}" for d in ["OLED_SH1106"] + defines)
    h = hashlib.sha1(flags.encode())
    for name in sorted(os.listdir(SKETCH)):                # rebuild whenever the sketch changes
        if name.endswith((".ino", ".h")) and name != "secrets.h":
            h.update(open(os.path.join(SKETCH, name), "rb").read())
    tag = h.hexdigest()[:10]
    path = os.path.join(tempfile.gettempdir(), "retro_clock-" + tag)
    if not os.path.exists(os.path.join(path, "retro_clock.ino.bin")):
        r = subprocess.run(["arduino-cli", "compile", "--fqbn", FQBN, "--build-path", path,
                            "--build-property", "compiler.cpp.extra_flags=" + flags, SKETCH],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit(r.stdout[-3000:] + r.stderr[-3000:])
    return path


def run(defines, seconds, script=(), wifi=True, web_port=None, timeout=900):
    """Run the variant for `seconds` emulated seconds. script: (time, action) pairs, e.g.
    (10, "press 0 300"), (12, "uart0 dump"). Returns (log lines, frames, led samples)."""
    path = build(defines)
    image = os.path.join(path, "retro_clock.ino")
    cmd = [os.environ.get("ESP32SIM", "esp32sim"), "--board", "custom",
           "--device", "0:0x3c:sh1106", "--device", "48:1:ws2812",
           "--boot", "rom", "--console", "uart0", "--no-dump", "--flash-mb", "16", "--psram-mb", "8",
           "--bootloader", image + ".bootloader.bin", "--ptable", image + ".partitions.bin",
           "--app", image + ".bin", "--max-seconds", str(seconds), "--timeout", f"{timeout}s"]
    if wifi:
        cmd += ["--wifi", "ssid=your-wifi-name,psk=your-wifi-password"]
    if script:
        sp = os.path.join(path, "script.txt")
        with open(sp, "w") as f:
            f.writelines(f"{t} {a}\n" for t, a in sorted(script, key=lambda x: x[0]))
        cmd += ["--script", sp]
    leds = []
    if web_port:
        webdir = os.path.join(path, "web")
        os.makedirs(webdir, exist_ok=True)
        cmd += ["--web", str(web_port), "--web-dir", webdir]
    sim = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if web_port:
        threading.Thread(target=_watch_leds, args=(web_port, leds, sim), daemon=True).start()
    log, frames = [], []
    for line in sim.stdout:
        log.append(line.rstrip("\n"))
        m = re.match(r"FB (\w+) ([0-9a-f]{2048})", line)
        if m:
            frames.append((m.group(1), bytes.fromhex(m.group(2))))
    sim.wait()
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "last-run.log"), "w") as f:     # the whole serial log, for a look afterwards
        f.write("\n".join(log) + "\n")
    return log, frames, leds


def _watch_leds(port, leds, sim):
    import websockets

    async def go():
        for _ in range(200):
            try:
                async with websockets.connect(f"ws://127.0.0.1:{port}/ws", max_size=None) as ws:
                    async for msg in ws:
                        if isinstance(msg, str) and '"ring"' in msg:
                            d = json.loads(msg)
                            leds.append((time.time(), tuple(d["leds"][0])))
                    return
            except OSError:
                if sim.poll() is not None:
                    return
                await asyncio.sleep(0.2)
    asyncio.run(go())


def pixel(fb, x, y):
    return 0 <= x < 128 and 0 <= y < 64 and (fb[(y // 8) * 128 + x] >> (y % 8)) & 1


def save_png(fb, name, scale=4):
    from PIL import Image
    os.makedirs(OUT, exist_ok=True)
    img = Image.new("RGB", (128 * scale + 2 * scale, 64 * scale + 2 * scale), (8, 10, 12))
    on = (120, 235, 215)                                  # a VFD-ish cyan for the preview
    for y in range(64):
        for x in range(128):
            if pixel(fb, x, y):
                for dy in range(scale - 1):
                    for dx in range(scale - 1):
                        img.putpixel((scale + x * scale + dx, scale + y * scale + dy), on)
    p = os.path.join(OUT, name + ".png")
    img.save(p)
    return p


# ----- seven-segment decoding: the same geometry as segment()/digit() in the sketch -----
def _segment_pixels(x, y, length, t, horizontal):
    pts = []
    for i in range(t):
        inset = abs(2 * i - (t - 1)) // 2
        for j in range(inset, length - inset):
            pts.append((x + j, y + i) if horizontal else (x + i, y + j))
    return pts


def _digit_segments(x, y, w=22, h=38, t=4):
    half = h // 2
    return [_segment_pixels(x + 1, y, w - 2, t, True),
            _segment_pixels(x + w - t, y + 1, half - 1, t, False),
            _segment_pixels(x + w - t, y + half + 1, half - 1, t, False),
            _segment_pixels(x + 1, y + h - t + 1, w - 2, t, True),
            _segment_pixels(x, y + half + 1, half - 1, t, False),
            _segment_pixels(x, y + 1, half - 1, t, False),
            _segment_pixels(x + 1, y + half - t // 2 + 1, w - 2, t, True)]


PATTERNS = {0x3F: "0", 0x06: "1", 0x5B: "2", 0x4F: "3", 0x66: "4", 0x6D: "5", 0x7D: "6", 0x07: "7",
            0x7F: "8", 0x6F: "9", 0x00: " "}


def decode_time(fb):
    """Read the four big digits off the screen. Returns e.g. ' 2:59' or None if they don't decode.
    Each segment must be fully lit (>= 95 %) or ghost (<= 50 %); tries the four burn-in offsets."""
    for ox, oy in ((0, 0), (1, 0), (1, 1), (0, 1)):
        out, ok = "", True
        for x in (5, 31, 71, 97):
            bits = 0
            for k, seg in enumerate(_digit_segments(x + ox, 13 + oy)):
                f = sum(pixel(fb, a, b) for a, b in seg) / len(seg)
                if f >= 0.95:
                    bits |= 1 << k
                elif f > 0.5:
                    ok = False
            if bits not in PATTERNS:
                ok = False
            out += PATTERNS.get(bits, "?")
        if ok:
            return out[:2] + ":" + out[2:]
    return None


def expect(cond, what, failures):
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        failures.append(what)
