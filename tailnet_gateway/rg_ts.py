#!/usr/bin/env python3
"""RecoveryGateway 3.1.10 in esp32sim joins a private Headscale tailnet; a
userspace tailscaled on the Mac (SOCKS5 127.0.0.1:11055) reaches it.

Configures over the serial console (set_sta, web_password, restart), then the
web API on the forwarded port: Tailscale settings, restart, connect, then
tests over the tailnet. Secrets from $RG_TEST_PASSWORD and $HS_KEY; server address from $HEADSCALE_URL."""
import argparse, hashlib, hmac, http.cookiejar, json, os, socket, struct, subprocess, threading, time, urllib.request, urllib.error
import http.server

S = os.environ.get('ESP32SIM_DIR', 'esp32sim')   # unpacked esp32sim release (0.4.0), with its ROMs in roms/
HS = os.environ.get('HEADSCALE_CMD', 'headscale -c hs/config.yaml').split()   # how to run your headscale CLI
ap = argparse.ArgumentParser()
ap.add_argument('image'); ap.add_argument('out')
ap.add_argument('--seconds', type=float, default=3000)
ap.add_argument('--port', type=int, default=18082)
ap.add_argument('--soak-min', type=float, default=10)
ap.add_argument('--wol-mac', default='02:00:5e:10:20:30')
ap.add_argument('--routes', default='10.0.2.0/24')
ap.add_argument('--nas', default='10.0.2.2:18089', help='host:port of the stand-in LAN web server, reached through the route')
ap.add_argument('--nas-bind', default='127.0.0.1')
ap.add_argument('--snat', action='store_true', help='turn on Source-NAT advertised routes')
a = ap.parse_args()
pw = os.environ['RG_TEST_PASSWORD']; key = os.environ['HS_KEY']
os.makedirs(a.out, exist_ok=True)
script = os.path.join(a.out, 'steps.txt')
with open(script, 'w') as f:
    f.write('6 uart0 set_sta simnet simpassword\\r\\n\n')
    f.write(f'8 uart0 web_password {pw}\\r\\n\n')
    f.write('12 uart0 restart\\r\\n\n')
pcap = os.path.join(a.out, 'sta.pcap')
cmd = [S + '/esp32sim', '--chip', 's3', '--board', 'none', '--boot', 'rom', '--console', 'uart0', '--no-dump',
       '--flash-mb', '16', '--psram-mb', '8', '--flash-image', a.image, '--script', script,
       '--wifi', 'ssid=simnet,psk=simpassword', '--pcap', pcap, '--realtime',
       '--hostfwd', f'tcp:127.0.0.1:{a.port}-:80', '--max-seconds', str(a.seconds)]
logf = open(os.path.join(a.out, 'console.log'), 'w')
sim = subprocess.Popen(cmd, stdout=logf, stderr=subprocess.STDOUT, env=dict(os.environ, ESP32SIM_ROM_DIR=S + '/roms'))
res = {'steps': []}
T0 = time.time()

def client(base, socks=False):
    hs = [urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar())]
    hs.append(urllib.request.ProxyHandler({'http': 'http://127.0.0.1:11056'} if socks else {}))
    op = urllib.request.build_opener(*hs)
    def send(path, payload=None, timeout=15):
        body = None if payload is None else json.dumps(payload).encode()
        req = urllib.request.Request(base + path, body, headers={'Content-Type': 'application/json'} if body else {})
        with op.open(req, timeout=timeout) as r:
            t = r.read().decode(errors='replace')
            try: return json.loads(t)
            except ValueError: return t
    def login():
        ch = send('/api/auth/challenge')
        k = hashlib.pbkdf2_hmac('sha256', pw.encode(), bytes.fromhex(ch['salt']), ch['iterations'], 32)
        proof = hmac.new(k, ch['context'].encode() + bytes.fromhex(ch['nonce']), hashlib.sha256).hexdigest()
        return send('/api/auth/login', {'nonce': ch['nonce'], 'proof': proof})
    return send, login

def step(name, fn):
    t = time.time()
    try:
        v = fn(); res['steps'].append({'name': name, 'ok': True, 'secs': round(time.time() - t, 2), 'at': round(t - T0), 'value': v})
    except Exception as e:
        v = None; res['steps'].append({'name': name, 'ok': False, 'secs': round(time.time() - t, 2), 'at': round(t - T0), 'error': repr(e)[:300]})
    print(('OK  ' if res['steps'][-1]['ok'] else 'FAIL'), name, json.dumps(res['steps'][-1].get('value', res['steps'][-1].get('error')), default=str)[:300], flush=True)
    json.dump(res, open(os.path.join(a.out, 'result.json'), 'w'), indent=1, default=str)
    return v

def wait(fn, limit, every=2):
    end = time.time() + limit
    while time.time() < end and sim.poll() is None:
        try:
            v = fn()
            if v: return v
        except Exception:
            pass
        time.sleep(every)
    raise TimeoutError('gave up after %ss' % limit)

local, local_login = client(f'http://127.0.0.1:{a.port}')
time.sleep(25)
step('web_up', lambda: wait(lambda: local('/api/auth/status', timeout=5), 120))
step('login_local', local_login)
settings = {'enabled': True, 'auth_key': key, 'login_server': os.environ['HEADSCALE_URL'],
            'hostname': 'rg-sim', 'advertise_ap': False, 'advertise_routes': a.routes.replace(',', '\n'), 'snat_subnet_routes': a.snat}
step('tailscale_save', lambda: local('/api/tailscale', {'settings': settings}))
step('restart', lambda: local('/api/system/restart', {}))
time.sleep(8)
step('web_up_again', lambda: wait(lambda: local('/api/auth/status', timeout=5), 180))
step('login_local_2', local_login)
t_restart = time.time()
def ts_up():
    st = local('/api/status')['tailscale']
    return st if st.get('connected') else None
st = step('tailscale_connected', lambda: wait(ts_up, 300, 3))
res['connect_after_restart_s'] = round(time.time() - t_restart, 1)
ts_full = step('tailscale_detail', lambda: local('/api/tailscale'))

def hs_nodes():
    out = subprocess.run(HS + ['nodes', 'list', '-o', 'json'], capture_output=True, text=True).stdout
    return json.loads(out)
nodes = step('headscale_nodes', lambda: [{k: n.get(k) for k in ('id', 'name', 'given_name', 'ip_addresses', 'online', 'available_routes', 'approved_routes', 'subnet_routes')} for n in hs_nodes()])
esp = [n for n in (nodes or []) if 'rg-sim' in (n.get('given_name') or n.get('name') or '')]
esp_ip = None
if esp:
    esp_ip = [ip for ip in esp[0]['ip_addresses'] if ip.startswith('100.')][0]
    step('approve_route', lambda: subprocess.run(HS + ['nodes', 'approve-routes', '--identifier', str(esp[0]['id']), '--routes', a.routes], capture_output=True, text=True).stdout[-300:])
res['esp_ip'] = esp_ip
if esp_ip:
    remote, remote_login = client(f'http://{esp_ip}', socks=True)
    step('tailnet_auth_status', lambda: wait(lambda: remote('/api/auth/status', timeout=10), 120, 3))
    step('tailnet_login', remote_login)
    step('tailnet_status_version', lambda: {k: remote('/api/status').get(k) for k in ('version', 'uptime_s')})
    step('tailnet_wol_save', lambda: remote('/api/wol', {'devices': [{'name': 'test-pc', 'mac': a.wol_mac, 'broadcast': '', 'port': 9}]}))
    step('tailnet_wol_send', lambda: remote('/api/wol/send', {'index': 0}))
    # subnet route: the gateway's own LAN address, through the route
    lan_c, lan_login = client('http://10.0.2.15', socks=True)
    step('route_10.0.2.15', lambda: wait(lambda: lan_c('/api/auth/status', timeout=10), 90, 5))
    # a host web server reached as 10.0.2.2 (the virtual network's gateway) through the route
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            b = b'nas-placeholder-ok\n'; self.send_response(200); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
        def log_message(self, *x): pass
    srv = http.server.HTTPServer((a.nas_bind, int(a.nas.split(':')[1])), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    nas, _ = client('http://' + a.nas, socks=True)
    step('route_nas_' + a.nas, lambda: wait(lambda: nas('/', timeout=10), 60, 5))
    # latency and soak over the tailnet
    def soak():
        ok = fail = 0; lat = []
        end = time.time() + a.soak_min * 60
        while time.time() < end and sim.poll() is None:
            t = time.time()
            try: remote('/api/auth/status', timeout=10); ok += 1; lat.append(time.time() - t)
            except Exception: fail += 1
            time.sleep(2)
        lat.sort()
        return {'ok': ok, 'fail': fail, 'median_ms': round(1000 * lat[len(lat)//2]) if lat else None,
                'p95_ms': round(1000 * lat[int(len(lat)*0.95)]) if lat else None, 'max_ms': round(1000 * lat[-1]) if lat else None}
    step('tailnet_soak', soak)
    step('tailnet_operations', lambda: {k: v for k, v in remote('/api/operations').items() if k in ('internal_free', 'internal_min', 'psram_free', 'sockets_used', 'module_restarts', 'authority_ready', 'control_connected')})
    step('tailscale_status_end', lambda: remote('/api/status')['tailscale'])
sim.terminate()
try: sim.wait(10)
except subprocess.TimeoutExpired: sim.kill()
logf.close()

def magic(pcapfile, mac):
    want = b'\xff' * 6 + bytes.fromhex(mac.replace(':', '')) * 16
    hits = 0
    with open(pcapfile, 'rb') as f:
        gh = f.read(24); e = '<' if gh[:4] in (b'\xd4\xc3\xb2\xa1', b'\x4d\x3c\xb2\xa1') else '>'
        while True:
            h = f.read(16)
            if len(h) < 16: break
            incl = struct.unpack(e + 'IIII', h)[2]; p = f.read(incl)
            if want in p: hits += 1
    return hits
res['magic_frames_total'] = magic(pcap, a.wol_mac)
json.dump(res, open(os.path.join(a.out, 'result.json'), 'w'), indent=1, default=str)
print('magic frames', res['magic_frames_total'], 'connect_after_restart_s', res.get('connect_after_restart_s'))
