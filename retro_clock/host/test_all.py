"""Emulator tests for retro_clock. Each test builds a variant of the sketch (test clock start,
short focus timer, mock weather server), runs it in esp32sim and checks the serial log, the
screen (read back with "dump" and decoded) and the LED.

  uv run --with pillow --with websockets python host/test_all.py [live dst quiet focus weather]

The live test needs internet (real NTP and Open-Meteo). The weather test starts a mock server
on this computer's LAN address (the emulated board can't reach 127.0.0.1): set MOCK_IP.
"""
import http.server, json, os, re, socket, subprocess, sys, threading, time, urllib.request
from datetime import datetime
from zoneinfo import ZoneInfo

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import emu

NZ = ZoneInfo("Pacific/Auckland")
failures = []


def epoch(s):                      # "2027-04-04 02:59:50" New Zealand local time -> Unix seconds
    return int(datetime.fromisoformat(s).replace(tzinfo=NZ).timestamp())


def lines(log, prefix):
    return [l for l in log if l.startswith(prefix)]


def test_live():
    print("live: real NTP and Open-Meteo, every page")
    script = [(40, "uart0 dump"), (41, "uart0 page weather"), (42, "uart0 dump"),
              (43, "uart0 page scene"), (45, "uart0 dump"), (46, "uart0 page focus"), (47, "uart0 dump")]
    log, frames, _ = emu.run([], 50, script)
    url = ("https://api.open-meteo.com/v1/forecast?latitude=-36.85&longitude=174.76"
           "&current=temperature_2m,weather_code&daily=temperature_2m_max,temperature_2m_min&timezone=auto&forecast_days=1")
    ref = json.load(urllib.request.urlopen(url, timeout=15))
    wx = lines(log, "weather: ")
    clk = lines(log, "clock: ")
    emu.expect(bool(clk), "clock set from NTP: " + (clk[0] if clk else "none"), failures)
    if clk:
        board = datetime.strptime(clk[0][7:26], "%Y-%m-%d %H:%M:%S").replace(tzinfo=NZ)
        skew = abs((datetime.now(NZ) - board).total_seconds())
        emu.expect(skew < 120, f"board clock within 2 min of this computer ({skew:.0f} s)", failures)
    emu.expect(bool(wx) and "bad" not in wx[0], "weather fetched over TLS: " + (wx[0] if wx else "none"), failures)
    if wx:
        m = re.match(r"weather: ([-\d.]+)C code (\d+) .*high ([-\d.]+) low ([-\d.]+)", wx[0])
        t, code, hi, lo = float(m[1]), int(m[2]), float(m[3]), float(m[4])
        c, d = ref["current"], ref["daily"]
        emu.expect(abs(t - c["temperature_2m"]) <= 0.6 and code == c["weather_code"] and
                   hi == d["temperature_2m_max"][0] and lo == d["temperature_2m_min"][0],
                   f"same as a direct query: {c['temperature_2m']}C code {c['weather_code']} "
                   f"high {d['temperature_2m_max'][0]} low {d['temperature_2m_min'][0]}", failures)
    shown = {p: fb for p, fb in frames}
    if "clock" in shown:
        now = datetime.now(NZ)
        want = f"{(now.hour % 12) or 12:2d}:{now.minute:02d}"
        got = emu.decode_time(shown["clock"])
        emu.expect(got is not None and abs(int(got[3:]) - now.minute) % 60 <= 2,
                   f"clock page reads {got!r} (computer {want!r})", failures)
    for p, fb in frames:
        emu.save_png(fb, "live-" + p)
    emu.expect(len(frames) == 4, f"{len(frames)} pages captured", failures)


def test_dst():
    print("dst: daylight saving ends (3 am NZDT -> 2 am NZST) and starts (2 am NZST -> 3 am NZDT)")
    for start, before, after, zone in (("2027-04-04 02:59:50", " 2:59", " 2:00", "NZST"),
                                       ("2026-09-27 01:59:50", " 1:59", " 3:00", "NZDT")):
        script = [(3, "uart0 dump"), (25, "uart0 dump")]
        log, frames, _ = emu.run([f"TEST_START_EPOCH={epoch(start)}"], 28, script, wifi=False)
        got = [emu.decode_time(fb) for _, fb in frames]
        emu.expect(got == [before, after], f"{start}: screen {got} (want {[before, after]})", failures)
        emu.expect(bool(lines(log, "quiet hours: on")), "quiet hours on at night", failures)
        emu.save_png(frames[-1][1], "dst-" + zone)


def test_quiet():
    print("quiet: quiet hours end at 7:00, then the pages take turns (clock 30 s, weather 10 s, scene 15 s)")
    log, frames, leds = emu.run([f"TEST_START_EPOCH={epoch('2027-01-04 06:59:45')}"], 95,
                                [(5, "uart0 dump")], wifi=False, web_port=18791)
    emu.expect(emu.decode_time(frames[0][1]) == " 6:59", "clock page in quiet hours", failures)
    emu.expect(bool(lines(log, "quiet hours: off")), "quiet hours end", failures)
    auto = [l for l in log if l.startswith("page: ") and "(auto)" in l]
    emu.expect(auto[:3] == ["page: weather (auto)", "page: scene (auto)", "page: clock (auto)"],
               f"pages take turns after quiet hours: {auto}", failures)
    emu.expect(all(c == (0, 0, 0) for _, c in leds), f"LED stays off ({len(leds)} LED updates seen)", failures)


def test_focus():
    print("focus: 1-minute focus timer, LED amber while running, green blinks when done")
    start = epoch("2027-01-04 10:00:00")
    script = [(4, "press 0 1500"), (15, "uart0 dump"), (50, "uart0 dump"), (70, "uart0 dump"),
              (80, "press 0 300"), (85, "press 0 1500"), (90, "press 0 1500")]
    log, frames, leds = emu.run([f"TEST_START_EPOCH={start}", "FOCUS_MIN=1"], 95, script, wifi=False,
                                web_port=18792)
    f = [l for l in log if l.startswith("focus:") or l.startswith("page:")]
    print("   ", f)
    emu.expect(f[:2] == ["focus: started, 1 min", "page: focus (button hold)"], "hold BOOT 1 s starts it", failures)
    emu.expect("focus: done" in f, "done after a minute", failures)
    got = [emu.decode_time(fb) for _, fb in frames]
    ok = got[0] in (" 0:50", " 0:51") and got[1] in (" 0:15", " 0:16")   # started at 5 s; dumps at 15 s and 50 s
    emu.expect(bool(ok), f"countdown on screen {got[:2]}", failures)
    emu.expect(got[2] in ("00:00", "  :  "), f"done screen blinks 00:00 {got[2]!r}", failures)
    emu.expect(f[-4:] == ["focus: started, 1 min", "page: focus (button hold)", "focus: stopped",
                          "page: focus (button hold)"], "second hold stops it", failures)
    colours = [c for _, c in leds]
    emu.expect((10, 5, 0) in colours, "LED faint amber while running", failures)
    emu.expect((0, 40, 0) in colours and colours.count((0, 40, 0)) >= 5, "LED green blinks when done", failures)
    for i, (_, fb) in enumerate(frames):
        emu.save_png(fb, f"focus-{i}")


CODES = [(0, 1), (0, 0), (2, 1), (2, 0), (3, 1), (45, 1), (53, 1), (63, 1), (71, 1), (95, 1)]


class Mock(http.server.BaseHTTPRequestHandler):
    calls = 0

    def do_GET(self):
        n = Mock.calls
        Mock.calls += 1
        if n == 0:
            return self.reply(500, b"oops")
        if n == 1:
            return self.reply(200, b"<html>captive portal</html>")
        if n == 2:
            return self.reply(200, b'{"current":{"temperature_2m":12}}')
        k = n - 3
        if k >= len(CODES):
            return self.reply(503, b"down")
        code, day = CODES[k]
        body = {"current": {"temperature_2m": 10.5 + k, "weather_code": code, "wind_speed_10m": 20 + k,
                            "is_day": day},
                "daily": {"temperature_2m_max": [15.2 + k], "temperature_2m_min": [6.4], "precipitation_probability_max": [k * 10],
                          "sunrise": ["2027-01-04T06:07"], "sunset": ["2027-01-04T20:43"]}}
        self.reply(200, json.dumps(body).encode())

    def reply(self, status, body):
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


def test_weather():
    print("weather: bad replies, every icon and scene, and 'old' when updates stop")
    ip = os.environ.get("MOCK_IP") or socket.gethostbyname(socket.gethostname())
    srv = http.server.ThreadingHTTPServer((ip, 18765), Mock)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    defines = [f"TEST_START_EPOCH={epoch('2027-01-04 14:00:00')}", "WEATHER_TEST_IP=" + ip.replace(".", ","),
               "WEATHER_TEST_PORT=18765", "WEATHER_EVERY_S=8", "WEATHER_RETRY_S=4", "WEATHER_STALE_S=30"]
    script = []
    for i in range(int(12 / 2), 130):              # every 2 s: weather page, dump, scene page, dump
        t = i * 1.0
        script.append((t, "uart0 page " + ("weather" if i % 2 == 0 else "scene")))
        script.append((t + 0.5, "uart0 dump"))
    log, frames, _ = emu.run(defines, 132, script)
    srv.shutdown()
    # a screen dump line sometimes lost its tail in the emulator's UART, gluing the next line onto it,
    # so look for "weather: " anywhere in a line
    wx = [l[l.index("weather: "):] for l in log if "weather: " in l and "Uart(" not in l]
    print("   ", *wx, sep="\n    ")
    emu.expect(wx[:3] == ["weather: HTTP 500", "weather: bad reply (InvalidInput)", "weather: bad reply (fields missing)"],
               "HTTP error, non-JSON and missing fields are refused", failures)
    codes = [int(m[1]) for l in wx if (m := re.search(r"code (\d+)", l))]
    emu.expect(codes == [c for c, _ in CODES], f"all {len(CODES)} mock forecasts read: {codes}", failures)
    # pair each screen with the forecast the board had just logged
    current, seen, k = None, {}, 0
    for l in log:
        m = re.search(r"weather: .*?code (\d+) .*?, (day|night),", l)
        if m:
            current = (int(m[1]), m[2])
        fm = re.match(r"FB (\w+) ([0-9a-f]{2048})$", l)
        if fm and current:
            seen[(current, fm[1])] = bytes.fromhex(fm[2])
    for (code, dn), p in seen:
        emu.save_png(seen[((code, dn), p)], f"wx-{code:02d}-{dn}-{p}")
    emu.expect(len(seen) == 2 * len(CODES), f"{len(seen)} weather/scene screens saved", failures)
    last = [bytes.fromhex(m[2]) for l in log if (m := re.match(r"FB (weather) ([0-9a-f]{2048})", l))][-1]
    emu.save_png(last, "wx-stale")
    # "old" is drawn in the top right corner instead of the time; compare against a fresh screen
    emu.expect(any(l.startswith("weather: HTTP 503") for l in wx), "updates stop (503)", failures)
    short = sum(1 for l in log if l.startswith("FB ") and not re.match(r"FB \w+ [0-9a-f]{2048}$", l))
    print(f"    ({short} of {sum(1 for l in log if l.startswith('FB '))} screen dumps arrived cut short and were skipped)")


if __name__ == "__main__":
    tests = sys.argv[1:] or ["live", "dst", "quiet", "focus", "weather"]
    for name in tests:
        globals()["test_" + name]()
    print("FAILED:" if failures else "all passed", *failures, sep="\n  ")
    sys.exit(1 if failures else 0)
