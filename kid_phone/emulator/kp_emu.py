#!/usr/bin/env python3
"""Run Allan Binder's kid-phone firmware (https://github.com/AllanBinder/kid-phone) in the
esp32sim emulator and walk through a parent's setup without a board, a handset or Twilio:

  Wi-Fi from a settings image -> setup page -> people and their
  available hours -> bedtime in New Zealand time -> button presses -> BOOT button ->
  a call from the page before Twilio is set up -> Twilio setup with a made-up Account SID.

The firmware must be built with emulator-usb.patch (esp32sim has no USB-OTG controller, so the
handset driver is left out). Everything else is the project's own code. The Wi-Fi name and
password go in through a pre-made NVS settings partition (wifi_nvs.csv, made into a .bin with
ESP-IDF's nvs_partition_gen.py), because esp32sim 0.4.0's scripts can only type text into the
serial port, not the binary Improv packets the browser installer sends.

usage: kp_emu.py BUILD_DIR NVS_BIN OUTDIR [--seconds N] [--no-twilio]
Needs ESP32SIM_DIR (an unpacked esp32sim 0.4.0 release with its ROMs in roms/).
The Wi-Fi name and password are the emulator's made-up network; the phone numbers are test
numbers (the UK one is from Ofcom's range for drama)."""
import argparse, json, os, re, subprocess, time, urllib.error, urllib.request

S = os.environ.get('ESP32SIM_DIR', 'esp32sim')
ap = argparse.ArgumentParser()
ap.add_argument('build'); ap.add_argument('nvs'); ap.add_argument('out')
ap.add_argument('--seconds', type=float, default=200)
ap.add_argument('--port', type=int, default=18081)
ap.add_argument('--no-twilio', action='store_true', help="skip the Twilio step (it goes out to api.twilio.com)")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
SSID, PSK = 'simnet', 'simpassword'


def flash_image(build, nvs, out):
    """Bootloader at 0, partition table at 0x8000, settings (NVS) at 0x9000, app at 0x10000."""
    img = bytearray(b'\xff' * (16 << 20))
    for off, path in ((0x0, build + '/bootloader/bootloader.bin'),
                      (0x8000, build + '/partition_table/partition-table.bin'),
                      (0x9000, nvs), (0x10000, build + '/kid_phone.bin')):
        data = open(path, 'rb').read()
        img[off:off + len(data)] = data
    open(out, 'wb').write(img)
    return out


# Emulated-time steps. Presses come late so the web steps below have run by then.
script = os.path.join(a.out, 'steps.txt')
with open(script, 'w') as f:
    f.write('0 waituart0 150 from the web page\n')   # hold the presses until bedtime has been saved
    f.write('3 press 4 300\n')        # button 1 (Nana, NZ)
    f.write('4 press 5 300\n')        # button 2 (Grandad, UK)
    f.write('5 press 6 300\n')        # button 3 (nobody)
    f.write('7 press 0 2500\n')       # BOOT held 2.5 s: amber blink, let go before 10 s = no reset
cmd = [S + '/esp32sim', '--chip', 's3', '--board', 'none', '--boot', 'rom', '--console', 'uart0', '--no-dump',
       '--flash-mb', '16', '--psram-mb', '8',
       '--flash-image', flash_image(a.build, a.nvs, os.path.join(a.out, 'flash.bin')),
       '--script', script, '--wifi', f'ssid={SSID},psk={PSK}', '--realtime',
       '--hostfwd', f'tcp:127.0.0.1:{a.port}-:80', '--max-seconds', str(a.seconds)]
env = dict(os.environ, ESP32SIM_ROM_DIR=S + '/roms')
logpath = os.path.join(a.out, 'console.log')
logf = open(logpath, 'w')
sim = subprocess.Popen(cmd, stdout=logf, stderr=subprocess.STDOUT, env=env)
base = f'http://127.0.0.1:{a.port}'
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
res = {'steps': []}


def send(path, payload=None, timeout=20):
    body = None if payload is None else json.dumps(payload).encode()
    req = urllib.request.Request(base + path, body, headers={'Content-Type': 'application/json'} if body else {})
    try:
        with opener.open(req, timeout=timeout) as r:
            code, txt = r.status, r.read().decode(errors='replace')
    except urllib.error.HTTPError as e:
        code, txt = e.code, e.read().decode(errors='replace')
    try:
        return code, json.loads(txt)
    except ValueError:
        return code, txt


def step(name, fn):
    t = time.time()
    try:
        v = fn()
        res['steps'].append({'name': name, 'ok': True, 'secs': round(time.time() - t, 1), 'value': v})
        print('ok  ', name, json.dumps(v)[:300])
        return v
    except Exception as e:
        res['steps'].append({'name': name, 'ok': False, 'error': repr(e)[:300]})
        print('FAIL', name, repr(e)[:300])
        return None


def log():
    return open(logpath, errors='replace').read()


t0 = time.time()


def wait_for(text, limit):
    while time.time() - t0 < limit and sim.poll() is None:
        if text in log():
            return round(time.time() - t0, 1)
        time.sleep(1)
    raise RuntimeError('not seen: ' + text)


step('wifi_joined', lambda: {'after_s': wait_for('WIFI UP', 150)})


def page():
    while time.time() - t0 < 180:
        try:
            code, html = send('/', timeout=10)
            title = re.search(r'<title>(.*?)</title>', html or '')
            return {'status': code, 'bytes': len(html), 'title': title.group(1) if title else None}
        except Exception:
            time.sleep(2)
    raise RuntimeError('page never came up')


step('setup_page', page)


def status_brief():
    code, s = send('/api/status')
    t = s.get('twilio', {})
    return {'firmware': s.get('firmware'), 'provisioned': t.get('provisioned'), 'handset': s.get('handset'),
            'time_synced': s.get('time_synced'),
            'contacts': [(c.get('name'), c.get('number'), c.get('available', c.get('callable')))
                         for c in t.get('contacts', [])]}


step('status_before', status_brief)
step('wifi_list', lambda: send('/api/wifi')[1])

every_day = 0x7F
people = [
    {'name': 'Nana', 'number': '+64 21 000 0001', 'schedule': {'enabled': False, 'tz': '', 'tz_name': '', 'windows': []},
     'secret': 'off', 'email': '', 'incoming': False},
    {'name': 'Grandad', 'number': '+44 7700 900123',
     'schedule': {'enabled': True, 'tz': 'GMT0BST,M3.5.0/1,M10.5.0', 'tz_name': 'Europe/London',
                  'windows': [{'days': every_day, 'start': 8 * 60, 'end': 20 * 60}]},
     'secret': 'off', 'email': '', 'incoming': False},
]
step('bad_number_refused', lambda: send('/api/contacts', {'contacts': [dict(people[0], number='021 000 0001')],
                                                          'incoming_extra': [], 'incoming_code': ''}))
step('save_people_before_twilio', lambda: send('/api/contacts', {'contacts': people, 'incoming_extra': [], 'incoming_code': ''}))
step('save_bedtime_nz', lambda: send('/api/bedtime', {'enabled': True, 'start': 19 * 60 + 30, 'end': 7 * 60,
                                                      'tz': 'NZST-12NZDT,M9.5.0,M4.1.0/3',
                                                      'tz_name': 'Pacific/Auckland'}))
step('call_before_twilio', lambda: send('/api/call', {'contact': 0}))
time.sleep(25)   # the scripted presses and the BOOT hold; the clock syncs meanwhile
step('bedtime_status', lambda: {'time_synced': send('/api/status')[1].get('time_synced'),
                                'bedtime': send('/api/status')[1].get('bedtime')})
if not a.no_twilio:
    # A made-up SID and token, with the people as the page sends them: Twilio should refuse
    # the login, and the page should say so. Nothing is created anywhere.
    step('twilio_setup_made_up_sid', lambda: send('/api/provision', {
        'account_sid': 'AC' + '0' * 32, 'auth_token': '0' * 32,
        'contacts': people, 'incoming_extra': [], 'incoming_code': ''}, timeout=60))
    time.sleep(30)
    step('setup_result', lambda: send('/api/status')[1].get('setup'))
    step('status_after_twilio', status_brief)

sim.terminate()
try:
    sim.wait(10)
except subprocess.TimeoutExpired:
    sim.kill()
logf.close()
text = log()
res['console'] = {k: [l.strip()[:200] for l in text.splitlines() if re.search(p, l)][:12] for k, p in {
    'buttons': r'BUTTON \d', 'boot': r'BOOT|factory|amber', 'wifi': r'WIFI UP|wifi: .*(saved|network)', 'twilio': r'twilio|provision',
    'resets': r'rst:0x|Backtrace|assert failed', 'emulator': r'emulator build'}.items()}
json.dump(res, open(os.path.join(a.out, 'result.json'), 'w'), indent=1)
print(json.dumps(res['console'], indent=1))
