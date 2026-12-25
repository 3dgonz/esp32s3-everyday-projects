#!/usr/bin/env python3
"""Run the RecoveryGateway release image in esp32sim, configure it over the
serial console only (set_sta, web_password, restart), then exercise the web
API through a forwarded port. Writes a JSON summary and the console log.

usage: rg_emu.py FLASH_IMAGE OUTDIR [--seconds N]
Password comes from $RG_TEST_PASSWORD (never printed)."""
import argparse, hashlib, hmac, http.cookiejar, json, os, struct, subprocess, sys, threading, time, urllib.request, urllib.error

S = os.environ.get('ESP32SIM_DIR', 'esp32sim')   # unpacked esp32sim release (0.4.0), with its ROMs in roms/
ap = argparse.ArgumentParser()
ap.add_argument('image'); ap.add_argument('out')
ap.add_argument('--seconds', type=float, default=150)
ap.add_argument('--port', type=int, default=18080)
ap.add_argument('--wol-mac', default='02:00:5e:10:20:30')   # locally administered test MAC
a = ap.parse_args()
pw = os.environ['RG_TEST_PASSWORD']
os.makedirs(a.out, exist_ok=True)
script = os.path.join(a.out, 'steps.txt')
with open(script, 'w') as f:      # emulated seconds
    f.write('6 uart0 set_sta simnet simpassword\\r\\n\n')
    f.write(f'8 uart0 web_password {pw}\\r\\n\n')
    f.write('10 uart0 status\\r\\n\n')
    f.write('12 uart0 restart\\r\\n\n')
pcap = os.path.join(a.out, 'sta.pcap')
cmd = [S + '/esp32sim', '--chip', 's3', '--board', 'none', '--boot', 'rom', '--console', 'uart0', '--no-dump',
       '--flash-mb', '16', '--psram-mb', '8', '--flash-image', a.image, '--script', script,
       '--wifi', 'ssid=simnet,psk=simpassword', '--pcap', pcap, '--realtime',
       '--hostfwd', f'tcp:127.0.0.1:{a.port}-:80', '--max-seconds', str(a.seconds)]
env = dict(os.environ, ESP32SIM_ROM_DIR=S + '/roms')
logf = open(os.path.join(a.out, 'console.log'), 'w')
sim = subprocess.Popen(cmd, stdout=logf, stderr=subprocess.STDOUT, env=env)
base = f'http://127.0.0.1:{a.port}'
jar = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
res = {'steps': []}

def send(path, payload=None, timeout=15):
    body = None if payload is None else json.dumps(payload).encode()
    req = urllib.request.Request(base + path, body, headers={'Content-Type': 'application/json'} if body else {})
    with jar.open(req, timeout=timeout) as r:
        txt = r.read().decode(errors='replace')
        try: return r.status, json.loads(txt)
        except ValueError: return r.status, txt

def step(name, fn):
    t = time.time()
    try:
        v = fn(); res['steps'].append({'name': name, 'ok': True, 'secs': round(time.time() - t, 2), 'value': v})
        return v
    except Exception as e:
        res['steps'].append({'name': name, 'ok': False, 'secs': round(time.time() - t, 2), 'error': repr(e)[:300]})
        return None

t0 = time.time()
# wait for the web server after the console restart
def wait_up():
    while sim.poll() is None:
        try:
            st, v = send('/api/auth/status', timeout=5)
            if isinstance(v, dict) and v.get('web_password_set', v.get('password_set')) is not None:
                return {'after_s': round(time.time() - t0, 1), 'auth_status': v}
            return {'after_s': round(time.time() - t0, 1), 'auth_status': v}
        except Exception:
            time.sleep(1)
    raise RuntimeError('emulator exited')
time.sleep(25)   # let the console restart happen first (emulated 12 s is later in wall time)
step('web_up', wait_up)

def unauth():
    try:
        send('/api/status'); return 'NOT REFUSED'
    except urllib.error.HTTPError as e:
        return e.code
step('status_without_login', unauth)

def wrong_login():
    st, ch = send('/api/auth/challenge')
    key = hashlib.pbkdf2_hmac('sha256', b'wrong-password', bytes.fromhex(ch['salt']), ch['iterations'], 32)
    proof = hmac.new(key, ch['context'].encode() + bytes.fromhex(ch['nonce']), hashlib.sha256).hexdigest()
    try:
        st, v = send('/api/auth/login', {'nonce': ch['nonce'], 'proof': proof}); return v
    except urllib.error.HTTPError as e:
        return e.code
step('login_wrong_password', wrong_login)

def login():
    st, ch = send('/api/auth/challenge')
    key = hashlib.pbkdf2_hmac('sha256', pw.encode(), bytes.fromhex(ch['salt']), ch['iterations'], 32)
    proof = hmac.new(key, ch['context'].encode() + bytes.fromhex(ch['nonce']), hashlib.sha256).hexdigest()
    st, v = send('/api/auth/login', {'nonce': ch['nonce'], 'proof': proof})
    return {'iterations': ch['iterations'], 'resp': v}
step('login', login)

def status():
    st, v = send('/api/status')
    keep = {}
    if isinstance(v, dict):
        for k in ('version', 'firmware', 'fw_version', 'uptime', 'uptime_s', 'sta_connected', 'sta_ip', 'sta_ssid', 'rssi',
                  'free_heap', 'psram_free', 'tailscale', 'ts_state', 'reset_reason', 'chip', 'flash_size'):
            if k in v: keep[k] = v[k]
        keep['_keys'] = sorted(v.keys())[:80]
    return keep
step('status', status)
step('capabilities', lambda: send('/api/capabilities')[1])
step('tailscale_status', lambda: send('/api/tailscale')[1])
step('wol_save', lambda: send('/api/wol', {'devices': [{'name': 'test-pc', 'mac': a.wol_mac, 'broadcast': '', 'port': 9}]})[1])
step('wol_list', lambda: send('/api/wol')[1])
step('wol_send', lambda: send('/api/wol/send', {'index': 0})[1])
def unsaved():
    try:
        return send('/api/wol/send', {'mac': '02:00:5e:aa:bb:cc'})[1]
    except urllib.error.HTTPError as e:
        return e.code
step('wol_send_unsaved_mac', unsaved)
step('ping_tool', lambda: send('/api/tools/ping', {'host': '1.1.1.1', 'count': 3}, timeout=30)[1])

# stability: 100 authenticated status calls
def hammer():
    ok = fail = 0; worst = 0
    for i in range(100):
        t = time.time()
        try: send('/api/status', timeout=10); ok += 1
        except Exception: fail += 1
        worst = max(worst, time.time() - t)
    return {'ok': ok, 'fail': fail, 'worst_s': round(worst, 2)}
step('status_x100', hammer)
step('operations', lambda: send('/api/operations')[1])

sim.terminate()
try: sim.wait(10)
except subprocess.TimeoutExpired: sim.kill()
logf.close()

# magic packet check in the station pcap
def magic(pcapfile, mac):
    want = b'\xff' * 6 + bytes.fromhex(mac.replace(':', '')) * 16
    found = []
    with open(pcapfile, 'rb') as f:
        gh = f.read(24)
        endian = '<' if gh[:4] in (b'\xd4\xc3\xb2\xa1', b'\x4d\x3c\xb2\xa1') else '>'
        n = 0
        while True:
            h = f.read(16)
            if len(h) < 16: break
            ts, tus, incl, orig = struct.unpack(endian + 'IIII', h)
            pkt = f.read(incl); n += 1
            i = pkt.find(want)
            if i >= 0:
                eth_dst = pkt[0:6].hex(':'); ethertype = pkt[12:14].hex()
                ip_dst = '.'.join(str(b) for b in pkt[30:34]) if ethertype == '0800' else None
                udp_dport = struct.unpack('>H', pkt[36:38])[0] if ethertype == '0800' else None
                found.append({'frame': n, 'eth_dst': eth_dst, 'ip_dst': ip_dst, 'udp_dport': udp_dport})
        return {'frames': n, 'magic_packets': found}
res['pcap_saved'] = step('pcap_saved_mac', lambda: magic(pcap, a.wol_mac))
res['pcap_unsaved'] = step('pcap_unsaved_mac', lambda: magic(pcap, '02:00:5e:aa:bb:cc'))
json.dump(res, open(os.path.join(a.out, 'result.json'), 'w'), indent=1, default=str)
for s in res['steps']:
    print(('OK  ' if s['ok'] else 'FAIL'), s['name'], s.get('secs'), json.dumps(s.get('value', s.get('error')), default=str)[:400])
