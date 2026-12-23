"""Runs sip_coaster on the esp32sim emulator and checks the reminders, the page API and the LED.

  export ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms   (a build of esp32sim with --board custom)
  python3 emu_test.py <build dir with sip_coaster.ino.bin> <scratch dir>

Needs the `websockets` package for the LED readout. Two runs share one flash file:
  1. the rules, driven through /sim (quiet hours, the three nudges, a knock, sips, the goal, "taken away", load)
  2. after a reboot: settings and today's count kept, the switch input on GPIO5 and the BOOT button
The emulator has no capacitive touch model, so the foil-pad input is not tested here.
"""
import asyncio, json, os, subprocess, sys, threading, time, urllib.request

build, work = sys.argv[1], sys.argv[2]
img = os.path.join(build, "sip_coaster.ino")
flash = os.path.join(work, "flash.bin")
HTTP, WEB = 8080, 8099
fails = []
led_log = []          # (wall time, (r,g,b))


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        fails.append(what)


def secrets():
    s = open(os.path.join(os.path.dirname(__file__), "..", "secrets.h")).read()
    get = lambda k: s.split(k, 1)[1].split('"')[1]
    return get("WIFI_SSID"), get("WIFI_PASSWORD")


def start(seconds, script=None):
    ssid, pw = secrets()
    os.makedirs(os.path.join(work, "web"), exist_ok=True)
    cmd = [os.environ["ESP32SIM"], "--board", "custom", "--device", "48:1:ws2812", "--boot", "rom", "--console", "uart0",
           "--no-dump", "--flash-mb", "16", "--psram-mb", "8", "--flash-file", flash,
           "--bootloader", img + ".bootloader.bin", "--ptable", img + ".partitions.bin", "--app", img + ".bin",
           "--wifi", f"ssid={ssid},psk={pw}", "--realtime", "--hostfwd", f"tcp:127.0.0.1:{HTTP}-:80",
           "--web", str(WEB), "--web-dir", os.path.join(work, "web"), "--max-seconds", str(seconds)]
    if script:
        p = os.path.join(work, "actions.txt")
        open(p, "w").write(script)
        cmd += ["--script", p]
    log = open(os.path.join(work, f"serial-{int(time.time())}.txt"), "w")
    return subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)


def api(path="/api", post=False, timeout=8):
    req = urllib.request.Request(f"http://127.0.0.1:{HTTP}{path}", method="POST" if post else "GET")
    body = urllib.request.urlopen(req, timeout=timeout).read().decode()
    return json.loads(body) if path == "/api" else body


def wait_up(limit=90):
    end = time.time() + limit
    while time.time() < end:
        try:
            return api()
        except Exception:
            time.sleep(1)
    raise SystemExit("page never came up")


def watch_led():
    import websockets
    async def run():
        while True:
            try:
                async with websockets.connect(f"ws://127.0.0.1:{WEB}/ws", max_size=None) as ws:
                    async for m in ws:
                        if isinstance(m, str) and '"ring"' in m:
                            c = tuple(json.loads(m)["leds"][0])
                            if not led_log or led_log[-1][1] != c:
                                led_log.append((time.time(), c))
            except Exception:
                await asyncio.sleep(0.5)
    asyncio.run(run())


def colours_since(t0):
    return {c for t, c in led_log if t >= t0} | ({led_log_at(t0)} if led_log else set())


def led_log_at(t):
    last = (0, 0, 0)
    for tt, c in led_log:
        if tt > t:
            break
        last = c
    return last


def kind(c):
    r, g, b = c
    if c == (0, 0, 0): return "off"
    if r and g and not b: return "yellow"
    if g and b and not r: return "cyan" if b * 2 > g else "green"   # the sip glow is green with a touch of blue
    if r and not g and not b: return "red"
    if b and not r and not g: return "blue"
    if g and not r: return "green"
    if r and b and not g: return "purple"
    return str(c)


def kinds_between(t0, t1):
    out, cur = set(), led_log_at(t0)
    out.add(kind(cur))
    for t, c in led_log:
        if t0 < t <= t1:
            out.add(kind(c))
    return out


def lift(seconds):
    api("/sim?cup=0")
    time.sleep(seconds)
    api("/sim?cup=1")
    time.sleep(1.2)


# ---------- run 1 ----------
if os.path.exists(flash):
    os.remove(flash)
threading.Thread(target=watch_led, daemon=True).start()
p = start(900)
j = wait_up()
check(j["sensor"] == "touch" and not j["cal"], "fresh board: foil pad, not calibrated")
check(j["led"].startswith("purple"), "uncalibrated foil pad shows purple blink: " + j["led"])
api("/set?sensor=switch&int=2&away=1&goal=3&qf=22&qt=7&bright=60", post=True)
for _ in range(30):
    if api()["clock"]: break
    time.sleep(1)
j = api()
print("clock set:", j["clock"], " days:", j["days"])
hour = time.localtime().tm_hour
quiet_now = hour >= 22 or hour < 7
api("/sim?cup=1")
time.sleep(2)
if quiet_now:
    t0 = time.time()
    time.sleep(130)
    j = api()
    check(j["quiet"] and j["nudge"] == 0 and j["led"] == "off", f"quiet hours (local hour {hour}): no nudge after 130 s on a 2 min wait")
    check(kinds_between(t0, time.time()) == {"off"}, "quiet hours: LED stayed off " + str(kinds_between(t0, time.time())))
else:
    print("skip quiet-hours check: not run at night")
api("/set?qf=0&qt=0", post=True)        # quiet hours off
time.sleep(1.5)
t_start = time.time()
seen = {}
while time.time() - t_start < 128:
    j = api()
    seen.setdefault(j["nudge"], round(time.time() - t_start, 1))
    time.sleep(2)
print("first seen at (s):", seen)
check(0 in seen and abs(seen.get(1, 0) - 60) <= 4, "yellow stage at about 60 s")
check(abs(seen.get(2, 0) - 90) <= 4, "cyan stage at about 90 s")
check(abs(seen.get(3, 0) - 120) <= 4, "red/blue stage at about 120 s")
k = kinds_between(t_start, time.time())
check({"yellow", "cyan", "red", "blue"} <= k, "LED showed yellow, cyan, red and blue: " + str(sorted(k)))
before = api()["today"]
lift(0.8)
j = api()
check(j["today"] == before and j["nudge"] == 3, "knock under 2 s: not a sip, red/blue carries on")
lift(5)
j = api()
check(j["today"] == before + 1 and j["nudge"] == 0 and j["waited"] <= 3, "5 s lift: sip counted, wait restarted")
t_green = time.time() - 2.5
check("green" in kinds_between(t_green, time.time()), "green glow after the sip")
api("/drank", post=True)
j = api()
check(j["today"] == before + 2, "'I had a drink elsewhere' counts")
t0 = time.time()
lift(3)
j = api()
check(j["today"] == before + 3 and j["today"] == j["goal"], "third sip reaches the goal of 3")
check(j["led"].startswith("green"), "goal reached: still green about 1.3 s after the sip (a normal sip's glow lasts 1 s)")
time.sleep(2.2)
check(api()["led"] == "off", "glow over after 3 s")
api("/sim?cup=0")
time.sleep(30)
check(api()["cup"] == "lifted", "30 s off the coaster: still 'lifted'")
time.sleep(35)
j = api()
check(j["cup"] == "away" and j["led"] == "off", "65 s off with 'taken away after 1 min': away, LED off")
api("/sim?cup=1")
time.sleep(1.2)
j = api()
check(j["today"] == before + 3 and j["cup"] == "on" and j["waited"] <= 2, "back after away: no sip, fresh wait")
errs, t0 = 0, time.time()
for i in range(300):
    try:
        api(timeout=5)
    except Exception:
        errs += 1
dt = time.time() - t0
check(errs == 0, f"300 /api requests, {errs} failed ({dt:.0f} s)")
print("heap:", api()["heap"])
api("/sim")                               # back to the switch, which reads 'no glass' (pull-up, nothing wired)
time.sleep(1)
print("run 1 days:", api()["days"])
p.terminate(); p.wait()
time.sleep(3)                             # the flash file is written when the emulator exits

# ---------- run 2 ----------
script = "\n".join([
    "20 gpio 5 0",        # glass on (switch closed / IR module sees it)
    "30 gpio 5 1",        # lifted
    "35 gpio 5 0",        # back: a sip
    "40 press 0 150",     # BOOT: a drink somewhere else
    "45 gpio 5 1",        # 100 ms flicker: ignored by the 200 ms debounce
    "45.1 gpio 5 0",
    "48 gpio 5 1",        # 1 s lift: a knock
    "49 gpio 5 0",
]) + "\n"
p = start(120, script)
t0 = time.time()
j = wait_up()
check(j["sensor"] == "switch" and j["int"] == 2 and j["goal"] == 3, "after reboot: settings kept")
check(j["today"] == before + 3, f"after reboot: today's count kept ({j['today']})")
c0 = j["today"]
while time.time() - t0 < 60:
    time.sleep(1)
j = api()
print("run 2:", {k: j[k] for k in ("cup", "today", "waited", "led")})
check(j["cup"] == "on", "switch input: glass on")
check(j["today"] == c0 + 2, f"switch lift + BOOT press: 2 more ({c0} -> {j['today']})")
check(14 <= j["waited"] <= 23, f"wait counts from the BOOT press at 40 s ({j['waited']} s): the flicker at 45 s and the knock at 48 s did not restart it")
p.terminate(); p.wait()
print(f"\n{len(fails)} failed" + (": " + "; ".join(fails) if fails else ""))
sys.exit(1 if fails else 0)
