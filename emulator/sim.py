#!/usr/bin/env python3
"""Build an Arduino sketch, run it on an emulated ESP32-S3 (esp32sim) and check what it does.

  python3 sim.py ../board_check --wifi --press 0@8 --expect READY --expect "button: 1"
  python3 sim.py ../board_check --wifi --get "/=Button presses"

Exit status 0: everything expected was seen. 1: something was missing, or the sketch crashed.
Needs arduino-cli, and two environment variables: ESP32SIM (the esp32sim program) and
ESP32SIM_ROM_DIR (the folder with its mask ROMs). See README.md.
"""
import argparse, glob, os, re, subprocess, sys, tempfile, threading, time, urllib.request

FQBN = "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB"
MODULE = ["--flash-mb", "16", "--psram-mb", "8"]        # what is really on an N16R8 module
PORT = 8080                                             # the sketch's port 80 appears here

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("sketch", help="sketch folder")
ap.add_argument("--seconds", type=float, default=15, help="emulated seconds to run (default 15)")
ap.add_argument("--expect", action="append", default=[], metavar="TEXT", help="serial output must contain TEXT")
ap.add_argument("--wifi", action="store_true", help="give it a network, named as in the sketch's secrets.h")
ap.add_argument("--get", action="append", default=[], metavar="/PATH=TEXT", help="web page must contain TEXT (runs in real time)")
ap.add_argument("--press", action="append", default=[], metavar="PIN@SEC", help="pull PIN low for 0.3 s")
ap.add_argument("--say", action="append", default=[], metavar="SEC=TEXT", help="type TEXT into the serial port")
ap.add_argument("--psram", default="opi", choices=["opi", "disabled"], help="the Tools > PSRAM setting to build with")
a = ap.parse_args()

sketch = os.path.abspath(a.sketch)
name = os.path.basename(sketch)
work = os.path.join(tempfile.gettempdir(), "sim-" + name + "-" + a.psram)

print("building", name)
built = subprocess.run(["arduino-cli", "compile", "--fqbn", FQBN.replace("PSRAM=opi", "PSRAM=" + a.psram),
                        "--build-path", work, sketch], capture_output=True, text=True)
if built.returncode:
    sys.exit(built.stdout + built.stderr)

image = os.path.join(work, name + ".ino")
cmd = [os.environ.get("ESP32SIM", "esp32sim"), "--board", "none", "--boot", "rom", "--console", "uart0", "--no-dump", *MODULE,
       "--bootloader", image + ".bootloader.bin", "--ptable", image + ".partitions.bin", "--app", image + ".bin",
       "--max-seconds", str(a.seconds)]
if a.wifi or a.get:
    ssid, password = "simnet", "simpassword"
    secrets = os.path.join(sketch, "secrets.h")
    if os.path.exists(secrets):                         # so the firmware under test needs no changes
        found = dict(re.findall(r'#define\s+(\w+)\s+"(.*)"', open(secrets).read()))
        ssid, password = found.get("WIFI_SSID", ssid), found.get("WIFI_PASSWORD", password)
    cmd += ["--wifi", f"ssid={ssid},psk={password}"]
if a.get:
    cmd += ["--realtime", "--hostfwd", f"tcp:127.0.0.1:{PORT}-:80"]
steps = [(float(s.split("@")[1]), f"press {s.split('@')[0]} 300") for s in a.press]
steps += [(float(s.split("=", 1)[0]), "uart0 " + s.split("=", 1)[1]) for s in a.say]
if steps:
    script = os.path.join(work, "steps.txt")
    with open(script, "w") as f:
        f.writelines(f"{t} {what}\n" for t, what in sorted(steps))
    cmd += ["--script", script]

pages = {}
def fetch_pages():                                      # keep asking until the text turns up or the run ends
    for want in a.get:
        path, _, body = want.partition("=")
        while sim.poll() is None and not (path in pages and body in pages[path]):
            try:
                pages[path] = urllib.request.urlopen(f"http://127.0.0.1:{PORT}{path}", timeout=5).read().decode(errors="replace")
            except OSError:                             # the sketch's server isn't up yet
                pass
            time.sleep(0.5)

started = time.time()
sim = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
if a.get:
    threading.Thread(target=fetch_pages, daemon=True).start()
log, crash, booting = [], None, False
for line in sim.stdout:
    log.append(line)
    booting = booting or line.startswith("ESP-ROM:")    # the boot ROM's own chatter isn't interesting
    if not booting and not re.match(r"\[(emu|irq|script)\]|  core\d int|\s*$", line):
        print("  |", line.rstrip())
    if line.startswith("entry 0x"):
        booting = False
    if line.startswith("Backtrace:"):                   # one crash is enough, don't watch it reboot for ever
        crash = line
        sim.kill()
        break
sim.wait()
text = "".join(log)

if "[emu] stop" not in text and not crash:
    sys.exit("esp32sim did not run:\n" + text[:1500])
print(f"ran in {time.time() - started:.1f} s")
failed = bool(crash)
if crash:
    tool = sorted(glob.glob(os.path.expanduser("~/Library/Arduino15/packages/esp32/tools/*/*/bin/xtensa-esp32s3-elf-addr2line"))
                  + glob.glob(os.path.expanduser("~/.arduino15/packages/esp32/tools/*/*/bin/xtensa-esp32s3-elf-addr2line")))
    print("CRASHED. Where it was, innermost call first:")
    if tool:
        where = subprocess.run([tool[-1], "-pfiaC", "-e", image + ".elf", *re.findall(r"(0x[0-9a-f]+):", crash)],
                               capture_output=True, text=True).stdout
        print("\n".join("  " + w for w in where.splitlines()[:6]))
for want in a.expect:
    ok = want in text
    failed |= not ok
    print("PASS" if ok else "MISSING", "serial:", want)
for want in a.get:
    path, _, body = want.partition("=")
    ok = path in pages and body in pages[path]
    failed |= not ok
    print("PASS" if ok else "MISSING", f"page {path}:", body)
sys.exit(failed)
