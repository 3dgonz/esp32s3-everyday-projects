"""Pretend printers for testing print_light without tying up real ones.

MockBambu: a minimal MQTT 3.1.1 broker over TLS, like a Bambu Lab printer's local one (port 8883,
user "bblp", LAN access code as password). It answers "pushall" with a full report and, like the
P1 series, sends only changed fields afterwards. Each serial number has its own state.
MockMoonraker: answers GET /printer/objects/query like Moonraker on a Klipper printer.

Only what print_light uses is implemented.
"""
import json, socket, ssl, struct, subprocess, threading, os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def make_cert(folder):
    key, crt = os.path.join(folder, "mock.key"), os.path.join(folder, "mock.crt")
    if not os.path.exists(crt):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=MOCKSERIAL",
                        "-keyout", key, "-out", crt], check=True, capture_output=True)
    return crt, key


def _varint(n):
    out = bytearray()
    while True:
        b, n = n & 0x7F, n >> 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def _str(b, i):
    n = struct.unpack(">H", b[i:i + 2])[0]
    return b[i + 2:i + 2 + n], i + 2 + n


class MockBambu:
    def __init__(self, folder, codes, port=8883, host="127.0.0.1"):
        """codes: {serial: access code}."""
        self.codes, self.state, self.clients, self.log = dict(codes), {s: {} for s in codes}, [], []
        self.reject = set()                       # serials whose next logins are refused (code "changed")
        self.lock = threading.Lock()
        crt, key = make_cert(folder)
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(crt, key)
        self.srv = socket.create_server((host, port))
        threading.Thread(target=self._accept, daemon=True).start()

    def set(self, serial, **fields):
        """Change fields and push only those, like a P1P."""
        with self.lock:
            self.state[serial].update(fields)
            for c in list(self.clients):
                if c["serial"] == serial:
                    self._publish(c, {"print": dict(fields, command="push_status", msg=1)})

    def kick(self, serial):
        """Drop the connection of this printer's clients (as a reboot or code change would)."""
        with self.lock:
            for c in list(self.clients):
                if c["serial"] == serial:
                    try:
                        c["sock"].close()
                    except OSError:
                        pass

    def _accept(self):
        while True:
            raw, _ = self.srv.accept()
            threading.Thread(target=self._serve, args=(raw,), daemon=True).start()

    def _read(self, s):
        hdr = s.recv(1)
        if not hdr:
            raise EOFError
        n, mult = 0, 1
        while True:
            b = s.recv(1)[0]
            n += (b & 0x7F) * mult
            mult *= 128
            if not b & 0x80:
                break
        body = b""
        while len(body) < n:
            chunk = s.recv(n - len(body))
            if not chunk:
                raise EOFError
            body += chunk
        return hdr[0], body

    def _publish(self, c, obj):
        topic = f"device/{c['serial']}/report".encode()
        body = struct.pack(">H", len(topic)) + topic + json.dumps(obj).encode()
        try:
            c["sock"].sendall(b"\x30" + _varint(len(body)) + body)
        except OSError:
            pass

    def _serve(self, raw):
        client = None
        try:
            s = self.ctx.wrap_socket(raw, server_side=True)
            while True:
                kind, body = self._read(s)
                t = kind >> 4
                if t == 1:                                            # CONNECT
                    _, i = _str(body, 0)
                    flags = body[i + 1]
                    i += 4                                            # level, flags, keep-alive
                    cid, i = _str(body, i)
                    user = pw = b""
                    if flags & 0x80:
                        user, i = _str(body, i)
                    if flags & 0x40:
                        pw, i = _str(body, i)
                    ok_serials = [k for k, v in self.codes.items() if v.encode() == pw and k not in self.reject]
                    rc = 0 if user == b"bblp" and ok_serials else 5
                    self.log.append(("connect", cid.decode(), rc))
                    s.sendall(bytes([0x20, 2, 0, rc]))
                    if rc:
                        s.close()
                        return
                    client = {"sock": s, "serial": None, "pw": pw.decode()}
                elif t == 8:                                          # SUBSCRIBE
                    pid = body[:2]
                    topic, _ = _str(body, 2)
                    serial = topic.decode().split("/")[1]
                    # the topic must name a printer whose access code this client used
                    client["serial"] = serial if self.codes.get(serial) == client["pw"] else None
                    s.sendall(b"\x90\x03" + pid + b"\x00")
                    with self.lock:
                        self.clients.append(client)
                elif t == 3:                                          # PUBLISH (QoS 0)
                    topic, i = _str(body, 0)
                    msg = json.loads(body[i:] or b"{}")
                    self.log.append(("request", topic.decode(), msg))
                    if msg.get("pushing", {}).get("command") == "pushall" and client["serial"]:
                        with self.lock:
                            self._publish(client, {"print": dict(self.state[client["serial"]], command="push_status", msg=0)})
                elif t == 12:                                         # PINGREQ
                    s.sendall(b"\xd0\x00")
                elif t == 14:                                         # DISCONNECT
                    return
        except (EOFError, OSError, ssl.SSLError, IndexError):
            pass
        finally:
            with self.lock:
                if client in self.clients:
                    self.clients.remove(client)


class MockMoonraker:
    def __init__(self, port, host="127.0.0.1"):
        self.status = {"print_stats": {"state": "standby", "filename": "", "print_duration": 0,
                                       "info": {"total_layer": None, "current_layer": None}},
                       "display_status": {"progress": 0}, "virtual_sdcard": {"progress": 0, "layer": 0, "layer_count": 0},
                       "extruder": {"temperature": 25.0}, "heater_bed": {"temperature": 25.0}}
        self.requests = 0
        mock = self

        class H(BaseHTTPRequestHandler):
            def do_GET(self):
                mock.requests += 1
                if not self.path.startswith("/printer/objects/query"):
                    self.send_error(404)
                    return
                body = json.dumps({"result": {"eventtime": 1.0, "status": mock.status}}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *a):
                pass

        self.srv = ThreadingHTTPServer((host, port), H)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def set(self, **groups):
        for k, v in groups.items():
            self.status.setdefault(k, {}).update(v)
