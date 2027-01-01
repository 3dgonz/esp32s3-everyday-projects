"""Runs print_light in the esp32sim emulator against pretend printers and checks the page and the LED.

  export ESP32SIM=/path/to/esp32sim ESP32SIM_ROM_DIR=/path/to/roms   (a build with --board custom)
  python3 emu_test.py <scratch dir>

Builds the sketch with a test printer list (it doesn't touch your secrets.h), starts a mock Bambu
broker on port 8883 and a mock Moonraker on port 7199 of this computer's network address (briefly
reachable from your network while the test runs), and walks through the states.
Needs arduino-cli (ESP32 core 3.x, PubSubClient, ArduinoJson), openssl and the `websockets` package.
Run 1 is daytime (the board's clock starts at noon, New Zealand time); run 2 starts at 11 pm to check the dimming.
"""
import asyncio, json, os, shutil, socket, subprocess, sys, threading, time, urllib.request
from datetime import datetime, timezone, timedelta
from mock_printers import MockBambu, MockMoonraker

HERE = os.path.dirname(os.path.abspath(__file__))
SKETCH = os.path.dirname(HERE)
work = os.path.abspath(sys.argv[1])
HTTP, WEB = 8088, 8098
FQBN = "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB"
fails, led_log = [], []   # led_log: (wall time, (r, g, b))

def host_ip():
    """This computer's address on its network: the emulator's NAT can reach it, but not 127.0.0.1."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect(("192.0.2.1", 9))                         # no packet is sent
    ip = s.getsockname()[0]
    s.close()
    return ip


HOST = host_ip()
TEST_SECRETS = f'''#pragma once
#define WIFI_SSID "simnet"
#define WIFI_PASSWORD "simpassword"
#define PRINTERS \\
  {{ Kind::Bambu,     "Mock P1S",     "{HOST}",      "MOCKSN",  "goodcode" }}, \\
  {{ Kind::Bambu,     "Second Bambu", "{HOST}",      "MOCKSN2", "othercode" }}, \\
  {{ Kind::Moonraker, "Mock K2",      "{HOST}:7199", "",        "" }}, \\
  {{ Kind::Moonraker, "Switched off", "{HOST}:7198", "",        "" }},
'''


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        fails.append(what)


def build(epoch, label):
    """The emulator's own time server only answers with its network cut off from the mock printers,
    so the test builds start the board's clock at a fixed time instead (TEST_START_EPOCH)."""
    src = os.path.join(work, "src-" + label, "print_light")
    os.makedirs(src, exist_ok=True)
    for f in ("print_light.ino", "printer_state.h"):
        shutil.copy(os.path.join(SKETCH, f), src)
    open(os.path.join(src, "secrets.h"), "w").write(TEST_SECRETS + f"#define TEST_START_EPOCH {epoch}\n")
    out = os.path.join(work, "build-" + label)
    r = subprocess.run(["arduino-cli", "compile", "--fqbn", FQBN, "--build-path", out, src], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    return os.path.join(out, "print_light.ino")


def start(img, seconds, script=None):
    os.makedirs(os.path.join(work, "web"), exist_ok=True)
    cmd = [os.environ["ESP32SIM"], "--board", "custom", "--device", "48:1:ws2812", "--boot", "rom", "--console", "uart0",
           "--no-dump", "--flash-mb", "16", "--psram-mb", "8",
           "--bootloader", img + ".bootloader.bin", "--ptable", img + ".partitions.bin", "--app", img + ".bin",
           "--wifi", "ssid=simnet,psk=simpassword", "--realtime",
           "--hostfwd", f"tcp:127.0.0.1:{HTTP}-:80", "--web", str(WEB), "--web-dir", os.path.join(work, "web"),
           "--max-seconds", str(seconds)]
    if script:
        p = os.path.join(work, "actions.txt")
        open(p, "w").write(script)
        cmd += ["--script", p]
    serial = os.path.join(work, f"serial-{int(time.time())}.txt")
    return subprocess.Popen(cmd, stdout=open(serial, "w"), stderr=subprocess.STDOUT), serial


def api(path="/api", post=False):
    req = urllib.request.Request(f"http://127.0.0.1:{HTTP}{path}", method="POST" if post else "GET")
    return json.loads(urllib.request.urlopen(req, timeout=8).read())


def wait_for(pred, limit, what):
    end = time.time() + limit
    last = None
    while time.time() < end:
        try:
            last = api()
            if pred(last):
                return last
        except Exception:
            pass
        time.sleep(0.5)
    check(False, f"{what} (last: {json.dumps(last)[:300] if last else 'no answer'})")
    return last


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
                await asyncio.sleep(0.3)
    asyncio.run(run())


def led_window(seconds):
    """Colours the LED showed over the next `seconds`, starting 0.3 s from now (the page can be a
    moment ahead of the LED stream)."""
    time.sleep(0.3)
    t0 = time.time()
    time.sleep(seconds)
    seen = [c for t, c in led_log if t >= t0]
    before = [c for t, c in led_log if t < t0]
    return ([before[-1]] if before else []) + seen, len(seen)


def hue(c):
    r, g, b = c
    if c == (0, 0, 0): return "off"
    if r and g and not b: return "amber"
    if r and b and not g: return "purple"
    if g and not r and not b: return "green"
    if b and not r and not g: return "blue"
    if r and not g and not b: return "red"
    return "other"


def state_of(d, name):
    return next(p for p in d["printers"] if p["name"] == name)


def nz_epoch(hour):
    nz = timezone(timedelta(hours=13))                  # NZDT in January
    return int(datetime(2027, 1, 2, hour, 0, tzinfo=nz).timestamp())


os.makedirs(work, exist_ok=True)
img_noon, img_night = build(nz_epoch(12), "noon"), build(nz_epoch(23), "night")
bambu = MockBambu(work, {"MOCKSN": "goodcode", "MOCKSN2": "othercode"}, host=HOST)
moon = MockMoonraker(7199, host=HOST)
threading.Thread(target=watch_led, daemon=True).start()

bambu.set("MOCKSN", gcode_state="RUNNING", mc_percent=50, mc_remaining_time=120, layer_num=100, total_layer_num=200,
          nozzle_temper=220.0, bed_temper=65.0, subtask_name="bracket_petg", print_error=0)
bambu.set("MOCKSN2", gcode_state="IDLE", mc_percent=0, mc_remaining_time=0, print_error=0)
moon.set(print_stats={"state": "printing", "filename": "hub.gcode", "print_duration": 1800.0},
         display_status={"progress": 0.30}, virtual_sdcard={"progress": 0.28, "layer": 60, "layer_count": 200},
         extruder={"temperature": 245.0}, heater_bed={"temperature": 80.0})

# ---------------------------------------------------------------- run 1: daytime
print("run 1: noon, New Zealand time")
proc, serial1 = start(img_noon, 240, script="70 press 0 300\n")
t_start = time.time()

d = wait_for(lambda d: state_of(d, "Mock P1S")["state"] == "printing" and state_of(d, "Mock K2")["state"] == "printing"
             and state_of(d, "Switched off")["state"] == "offline", 60, "all four printers reported")
p, k = state_of(d, "Mock P1S"), state_of(d, "Mock K2")
check(p["percent"] == 50 and p["minutes_left"] == 120 and p["layer"] == 100 and p["job"] == "bracket_petg", "Bambu fields: " + json.dumps(p))
check(k["percent"] == 30 and k["minutes_left"] == 70 and k["layer"] == 60, "Moonraker fields, 1800 s at 30 % = 70 min left: " + json.dumps(k))
check(state_of(d, "Second Bambu")["state"] == "idle", "second Bambu printer idle, no mix-up between serials")
check(not d["quiet"], "not dimmed at noon")
cols, n = led_window(6)
check({hue(c) for c in cols} == {"green"} and n > 20, f"printing: green, changing (breathing) {n} times in 6 s")
check(max(c[1] for c in cols) >= 55 and min(c[1] for c in cols) <= 10, "breathes between about 10 % and 100 % of 60")
requests = [e for e in bambu.log if e[0] == "request"]
check(all(e[2] == {"pushing": {"sequence_id": "0", "command": "pushall"}} for e in requests) and requests,
      f"only status requests sent to the Bambu broker ({len(requests)})")

bambu.set("MOCKSN", nozzle_temper=221.5)              # a partial report
d = wait_for(lambda d: state_of(d, "Mock P1S").get("nozzle_c") == 221.5, 10, "partial report applied")
check(state_of(d, "Mock P1S")["percent"] == 50, "partial report kept the rest")

moon.set(print_stats={"state": "complete", "print_duration": 6000.0}, display_status={"progress": 1.0})
d = wait_for(lambda d: state_of(d, "Mock K2")["state"] == "finished", 15, "Moonraker complete -> finished")
cols, _ = led_window(2)
check(set(cols) == {(0, 0, 60)}, "finished: steady blue at the set brightness " + str(set(cols)))

# BOOT press is scripted at 70 s of emulated time
wait_for(lambda d: state_of(d, "Mock K2").get("acknowledged") is True, 90 - (time.time() - t_start) + 20, "BOOT clears finished")
cols, _ = led_window(3)
check({hue(c) for c in cols} == {"green"}, "after BOOT: back to green for the running print")
check("BOOT: cleared 1 finished / failed printer(s)" in open(serial1).read(), "serial log shows the BOOT press")

bambu.set("MOCKSN", mc_remaining_time=8, mc_percent=96)
wait_for(lambda d: d["led"].startswith("green, fast"), 10, "8 min left -> fast breathing")
cols, n = led_window(3)
top = max(c[1] for c in cols)
peaks = sum(1 for i in range(1, len(cols) - 1) if cols[i][1] >= cols[i - 1][1] and cols[i][1] > cols[i + 1][1] and cols[i][1] > 0.75 * top)
check(2 <= peaks <= 4, f"about one breath per second ({peaks} peaks in 3 s)")

bambu.set("MOCKSN", gcode_state="PAUSE")
wait_for(lambda d: state_of(d, "Mock P1S")["state"] == "paused", 10, "PAUSE -> paused")
cols, _ = led_window(4)
check({hue(c) for c in cols} == {"amber", "off"}, "paused: amber blink " + str({hue(c) for c in cols}))

bambu.set("MOCKSN", gcode_state="FAILED", print_error=50348044)
d = wait_for(lambda d: state_of(d, "Mock P1S")["state"] == "idle", 10, "stopped by hand -> idle")
cols, _ = led_window(2)
check({hue(c) for c in cols} == {"off"}, "nothing needs you: LED off")

bambu.set("MOCKSN", gcode_state="RUNNING", print_error=0)
time.sleep(1)
bambu.set("MOCKSN", gcode_state="FAILED", print_error=117473288)
wait_for(lambda d: state_of(d, "Mock P1S")["state"] == "failed", 10, "FAILED -> failed")
cols, _ = led_window(3)
check({hue(c) for c in cols} == {"red", "off"}, "failed: red blink")
on = [t for t, c in led_log[-40:] if hue(c) == "red"]
gaps = [b - a for a, b in zip(on, on[1:])]
check(gaps and 0.35 < sorted(gaps)[len(gaps) // 2] < 0.7, f"blinks twice a second (median gap {sorted(gaps)[len(gaps)//2] if gaps else 0:.2f} s)")
api("/ack", post=True)
cols, _ = led_window(2)
check(hue(cols[-1]) == "off", "Clear button on the page clears a failure")

moon.set(print_stats={"state": "printing", "print_duration": 60.0}, display_status={"progress": 0.02})
wait_for(lambda d: state_of(d, "Mock K2")["state"] == "printing" and "minutes_left" not in state_of(d, "Mock K2"), 15,
         "new Moonraker print, 2 %: no time guess yet")
moon.set(print_stats={"state": "error"})
wait_for(lambda d: state_of(d, "Mock K2")["state"] == "failed" and d["led"].startswith("red"), 15, "Moonraker error -> red")
moon.set(print_stats={"state": "cancelled"})
wait_for(lambda d: state_of(d, "Mock K2")["state"] == "idle", 15, "cancelled -> idle")

bambu.reject.add("MOCKSN2")                           # access code changed on the printer
bambu.kick("MOCKSN2")
d = wait_for(lambda d: state_of(d, "Second Bambu")["state"] == "bad login", 30, "refused code -> bad login")
cols, _ = led_window(6)
on = [t for t, c in led_log if hue(c) == "purple" and t >= time.time() - 6]
check({hue(c) for c in cols} <= {"purple", "off"} and len(on) >= 3, f"purple double blink ({len(on)} flashes in 6 s)")
log1 = open(serial1).read()
check("MQTT connect failed (5), retry in 300 s" in log1, "waits 5 minutes before trying a refused code again")
logins = [e for e in bambu.log if e[0] == "connect" and e[2] == 5]
check(len(logins) == 1, f"one refused login, no hammering ({len(logins)})")

proc.terminate()
proc.wait()

# ---------------------------------------------------------------- run 2: night
print("run 2: 11 pm, New Zealand time")
bambu.reject.clear()
bambu.set("MOCKSN", gcode_state="FINISH", mc_percent=100, mc_remaining_time=0, print_error=0)
moon.set(print_stats={"state": "standby"})
led_log.clear()
proc, serial2 = start(img_night, 60)
d = wait_for(lambda d: state_of(d, "Mock P1S")["state"] == "finished" and d["quiet"], 60, "night run: finished, dimmed")
cols, _ = led_window(2)
check(set(cols) == {(0, 0, 7)}, f"overnight blue is 60 / 8 = 7: {set(cols)}")
bambu.set("MOCKSN", gcode_state="FAILED", print_error=117473288)
wait_for(lambda d: state_of(d, "Mock P1S")["state"] == "failed", 10, "night: failed")
cols, _ = led_window(2)
check(max(c[0] for c in cols) == 60, "a failure is not dimmed at night")
proc.terminate()
proc.wait()

print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}; serial logs: {serial1}, {serial2}")
sys.exit(1 if fails else 0)
