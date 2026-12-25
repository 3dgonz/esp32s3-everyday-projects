#!/usr/bin/env python3
"""RecoveryGateway 3.1.10 in esp32sim: Wake-on-LAN by an ntfy command.

A minimal ntfy stand-in (documented JSON polling API: GET /TOPIC/json?poll=1&since=X,
POST /TOPIC to publish) runs on the Mac. The gateway is configured over the
serial console, then over its web API: one saved WoL device and ntfy commands on.
We publish "wol test-pc" (and a few refusals) and look for magic packets in the
station pcap and replies on the topic. Password from $RG_TEST_PASSWORD."""
import argparse, hashlib, hmac, http.cookiejar, http.server, json, os, struct, subprocess, threading, time, urllib.request, urllib.parse, uuid

S = os.environ.get('ESP32SIM_DIR', 'esp32sim')   # unpacked esp32sim release (0.4.0), with its ROMs in roms/
ap = argparse.ArgumentParser()
ap.add_argument('image'); ap.add_argument('out')
ap.add_argument('--port', type=int, default=18083)
ap.add_argument('--ntfy', required=True, metavar='LAN_IP:PORT', help='where the ntfy stand-in listens; the emulated gateway must reach it')
a = ap.parse_args()
pw = os.environ['RG_TEST_PASSWORD']; ap_pw = os.environ['RG_AP_PASSWORD']
os.makedirs(a.out, exist_ok=True)
TOPIC = 'rg-bench-' + uuid.uuid4().hex[:10]
MAC_SAVED, MAC_OTHER = '02:00:5e:10:20:30', '02:00:5e:aa:bb:cc'

msgs, polls, lock = [], [], threading.Lock()
def publish(text, title=None):
    with lock:
        m = {'id': uuid.uuid4().hex[:12], 'time': int(time.time()), 'event': 'message', 'topic': TOPIC, 'message': text}
        if title: m['title'] = title
        msgs.append(m); return m
class N(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def do_GET(self):
        u = urllib.parse.urlparse(self.path); q = urllib.parse.parse_qs(u.query)
        since = q.get('since', ['all'])[0]
        with lock:
            polls.append({'t': round(time.time() - T0, 1), 'path': u.path, 'since': since})
            if u.path != f'/{TOPIC}/json': out = []
            elif since == 'latest': out = msgs[-1:]
            elif since == 'all': out = list(msgs)
            else:
                ids = [m['id'] for m in msgs]
                out = msgs[ids.index(since) + 1:] if since in ids else list(msgs)
        body = ''.join(json.dumps(m) + '\n' for m in out).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/x-ndjson')
        self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_POST(self):
        n = int(self.headers.get('Content-Length', 0)); text = self.rfile.read(n).decode(errors='replace')
        m = publish(text, self.headers.get('Title') or self.headers.get('X-Title'))
        m['from_gateway'] = True
        body = json.dumps(m).encode()
        self.send_response(200); self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)
    do_PUT = do_POST
    def log_message(self, *x): pass
host, port = a.ntfy.split(':')
srv = http.server.ThreadingHTTPServer((host, int(port)), N)
threading.Thread(target=srv.serve_forever, daemon=True).start()
publish('old message before the gateway started')   # must never be run as a command

script = os.path.join(a.out, 'steps.txt')
with open(script, 'w') as f:
    f.write('6 uart0 set_sta simnet simpassword\\r\\n\n')
    f.write(f'8 uart0 web_password {pw}\\r\\n\n')
    f.write(f'10 uart0 set_ap BenchGateway {ap_pw}\\r\\n\n')
    f.write('12 uart0 restart\\r\\n\n')
    f.write('40 uart0 status\\r\\n\n')
pcap = os.path.join(a.out, 'sta.pcap')
cmd = [S + '/esp32sim', '--chip', 's3', '--board', 'none', '--boot', 'rom', '--console', 'uart0', '--no-dump',
       '--flash-mb', '16', '--psram-mb', '8', '--flash-image', a.image, '--script', script,
       '--wifi', 'ssid=simnet,psk=simpassword', '--pcap', pcap, '--realtime',
       '--hostfwd', f'tcp:127.0.0.1:{a.port}-:80', '--max-seconds', '3000']
logf = open(os.path.join(a.out, 'console.log'), 'w')
T0 = time.time()
sim = subprocess.Popen(cmd, stdout=logf, stderr=subprocess.STDOUT, env=dict(os.environ, ESP32SIM_ROM_DIR=S + '/roms'))
op = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
def send(path, payload=None, timeout=15):
    body = None if payload is None else json.dumps(payload).encode()
    req = urllib.request.Request(f'http://127.0.0.1:{a.port}' + path, body, headers={'Content-Type': 'application/json'} if body else {})
    with op.open(req, timeout=timeout) as r:
        t = r.read().decode(errors='replace')
        try: return json.loads(t)
        except ValueError: return t
res = {'steps': []}
def step(name, fn):
    t = time.time()
    try: v = fn(); ok = True
    except Exception as e: v = repr(e)[:300]; ok = False
    res['steps'].append({'name': name, 'ok': ok, 'at': round(t - T0, 1), 'value': v})
    print('OK  ' if ok else 'FAIL', name, json.dumps(v, default=str)[:300], flush=True)
    return v
def wait(fn, limit, every=2):
    end = time.time() + limit
    while time.time() < end and sim.poll() is None:
        try:
            v = fn()
            if v: return v
        except Exception: pass
        time.sleep(every)
    raise TimeoutError(limit)
def login():
    ch = send('/api/auth/challenge')
    k = hashlib.pbkdf2_hmac('sha256', pw.encode(), bytes.fromhex(ch['salt']), ch['iterations'], 32)
    return send('/api/auth/login', {'nonce': ch['nonce'], 'proof': hmac.new(k, ch['context'].encode() + bytes.fromhex(ch['nonce']), hashlib.sha256).hexdigest()})

time.sleep(25)
step('web_up', lambda: wait(lambda: send('/api/auth/status', timeout=5), 120))
step('login', login)
step('wol_save', lambda: send('/api/wol', {'devices': [{'name': 'test-pc', 'mac': MAC_SAVED, 'broadcast': '', 'port': 9}]}))
step('ntfy_save', lambda: send('/api/ntfy', {'enabled': True, 'server': f'http://{a.ntfy}', 'topic': TOPIC, 'commands_enabled': True,
                                           'commands_only_when_tailscale_down': False, 'allow_direct_mac': False,
                                           'info_enabled': True, 'info_include_details': False, 'poll_interval_seconds': 5}))
step('ntfy_get', lambda: {k: v for k, v in send('/api/ntfy').items() if k not in ('token',)})
step('first_poll', lambda: wait(lambda: len(polls) >= 2 and polls[-1], 120, 1))
def count_magic(mac):
    want = b'\xff' * 6 + bytes.fromhex(mac.replace(':', '')) * 16; hits = 0
    with open(pcap, 'rb') as f:
        gh = f.read(24); e = '<' if gh[:4] in (b'\xd4\xc3\xb2\xa1', b'\x4d\x3c\xb2\xa1') else '>'
        while True:
            h = f.read(16)
            if len(h) < 16: break
            p = f.read(struct.unpack(e + 'IIII', h)[2]); hits += want in p
    return hits
def command(text, mac=None, wait_s=40):
    before = len(msgs); m0 = count_magic(MAC_SAVED); o0 = count_magic(MAC_OTHER)
    t = time.time(); publish(text)
    def replied():
        with lock: return [x for x in msgs[before + 1:] if x.get('from_gateway')]
    try: wait(replied, wait_s, 1)
    except TimeoutError: pass
    time.sleep(3)
    r = replied()
    return {'reply_after_s': round(r[0]['time'] - t, 1) if r else None,
            'replies': [((x.get('title') or '') + ' | ' + x['message'])[:160] for x in r],
            'magic_saved_new': count_magic(MAC_SAVED) - m0, 'magic_other_new': count_magic(MAC_OTHER) - o0}
step('cmd_help', lambda: command('help'))
step('cmd_wol_saved', lambda: command('wol test-pc'))
step('cmd_wol_unsaved_mac', lambda: command('wol ' + MAC_OTHER))
step('cmd_wol_unknown_name', lambda: command('wol kitchen-pc'))
step('cmd_devices', lambda: command('devices'))
step('cmd_status', lambda: command('status'))
res['polls'] = len(polls); res['poll_sample'] = polls[:3] + polls[-3:]
res['old_message_executed'] = any('old message' in (x.get('message') or '') and x.get('from_gateway') for x in msgs)
sim.terminate()
try: sim.wait(10)
except subprocess.TimeoutExpired: sim.kill()
logf.close(); srv.shutdown()
res['messages'] = [{k: v for k, v in m.items() if k != 'topic'} for m in msgs]
json.dump(res, open(os.path.join(a.out, 'result.json'), 'w'), indent=1, default=str)
print('polls', res['polls'], 'old executed', res['old_message_executed'])
