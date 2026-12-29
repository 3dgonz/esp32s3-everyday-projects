#!/usr/bin/env python3
"""Drive pocket_386 over its serial port like a person at a terminal, and
print what the 80x25 screen shows. Used for our tests.

  uv run --with pyserial --with pyte host/drive.py /dev/cu.usbserial-XXXX \
      'wait:until:A:\\>' 'mem\\r' 'wait:3' show

Steps: text to type (backslash escapes allowed, one key every 50 ms; a
step starting with \\x1b is sent in one piece, e.g. '\\x1b[A' or '\\x1bf'),
'wait:<seconds>', 'wait:until:<text>' (up to 120 s), 'show', 'reset'
(pulse RTS, which restarts the board), 'mark:<name>' (print elapsed time), 'snap:<file>' (save the
screen and its colours to <file>.json).
"""
import sys, time, serial, pyte

port = sys.argv[1]
ser = serial.Serial()
ser.port = port
ser.baudrate = 115200
ser.timeout = 0
ser.dtr = False   # DTR low would hold GPIO0 (BOOT) down on many adapters
ser.rts = False
ser.open()
scr = pyte.Screen(80, 25)
st = pyte.ByteStream(scr)
t0 = time.time()
raw = open('drive_raw.log', 'ab')

def pump(t):
    end = time.time() + t
    while time.time() < end:
        d = ser.read(4096)
        if d:
            raw.write(d)
            try:
                st.feed(d)
            except TypeError as e:   # a sequence pyte cannot handle
                print('pyte:', e)
        else:
            time.sleep(0.01)

def text():
    return '\n'.join(l.rstrip() for l in scr.display)

def show(tag):
    print(f'----- {tag} (t={time.time()-t0:.1f}s)')
    lines = [l.rstrip() for l in scr.display]
    while lines and not lines[-1]:
        lines.pop()
    print('\n'.join(lines))
    sys.stdout.flush()

for s in sys.argv[2:]:
    if s == 'show':
        show('screen')
    elif s == 'reset':
        ser.rts = True; time.sleep(0.1); ser.rts = False
        scr.reset()
        t0 = time.time()
    elif s.startswith('snap:'):
        # save the screen with its colours, for host/render_screen.py
        import json
        rows = [[[c.data, c.fg, c.bg, c.bold] for c in
                 (scr.buffer[y][x] for x in range(scr.columns))]
                for y in range(scr.lines)]
        json.dump({'rows': rows, 'cursor': [scr.cursor.y, scr.cursor.x]},
                  open(s[5:] + '.json', 'w'))
    elif s.startswith('mark:'):
        print(f'mark {s[5:]} t={time.time()-t0:.2f}s'); sys.stdout.flush()
    elif s.startswith('wait:until:'):
        want = s[11:]
        end = time.time() + 120
        while time.time() < end and want not in text():
            pump(0.05)
        print(f'until {want!r}: {"found" if want in text() else "TIMEOUT"} t={time.time()-t0:.2f}s')
        sys.stdout.flush()
    elif s.startswith('wait:'):
        pump(float(s[5:]))
    else:
        data = s.encode().decode('unicode_escape').encode('latin1')
        if data.startswith(b'\x1b'):
            # escape sequences (arrows, Alt+key) arrive in one piece, as
            # from a real terminal
            ser.write(data); pump(0.3)
        else:
            for b in data:
                ser.write(bytes([b])); pump(0.05)
pump(0.5)
