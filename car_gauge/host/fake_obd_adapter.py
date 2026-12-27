#!/usr/bin/env python3
"""Stand-in for a Bluetooth LE OBD-II adapter, so car_gauge can be tested at a desk.

Bluetooth mode needs a computer that can act as a BLE peripheral, and the `bless` library:
    pip install bless
    python3 fake_obd_adapter.py --log adapter.log

Serial mode needs `pyserial` and a car_gauge build with -DSERIAL_TEST_ADAPTER, which sends
its ELM327 commands over the USB serial port as "ELM> <cmd>" lines instead of Bluetooth:
    python3 fake_obd_adapter.py --serial /dev/cu.usbserial-XXXX --seconds 150 --log run.log

It advertises as "OBDII" with the FFF0 serial service (notify FFF1, write FFF2),
answers ELM327 AT commands, and plays a scripted 100-second drive on a loop:
cold start, warm-up, a run to 6,200 rpm, an overheat, then cooling back down.
The first --off requests for 0100 get UNABLE TO CONNECT, like a car with the
ignition off. All numbers are made up; nothing here comes from a real car.
"""
import argparse
import asyncio
import time


def uuid16(x):
    return "0000%04X-0000-1000-8000-00805F9B34FB" % x

SVC, RX, TX = uuid16(0xFFF0), uuid16(0xFFF1), uuid16(0xFFF2)  # RX: we notify, TX: board writes


def drive(t):
    """Scripted drive. Returns rpm, km/h, coolant C for t seconds into the loop."""
    t %= 100
    if t < 40:   # cold start, idling then pulling away
        return 900 + 15 * t, min(50, 2 * t), 18 + (70 - 18) * t / 40
    if t < 60:   # warm, cruising
        return 2200, 50, 70 + (88 - 70) * (t - 40) / 20
    if t < 70:   # hard acceleration through the shift point
        return 3000 + 320 * (t - 60), 50 + 4 * (t - 60), 88
    if t < 85:   # overheating
        return 2500, 80, 88 + (110 - 88) * (t - 70) / 15
    return 1800, 60, 110 - (110 - 90) * (t - 85) / 15


class Adapter:
    def __init__(self, args):
        self.args = args
        self.t0 = None          # drive clock starts at the first successful 0100
        self.off_left = args.off
        self.buf = ""
        self.log = open(args.log, "a") if args.log else None
        self.count = 0

    def note(self, s):
        line = "%.3f %s" % (time.time(), s)
        print(line, flush=True)
        if self.log:
            self.log.write(line + "\n")
            self.log.flush()

    def ignition_off(self):
        """True while --ign-off-at has switched the car off (for --ign-off-for seconds)."""
        if self.t0 is None or self.args.ign_off_at <= 0:
            return False
        t = time.monotonic() - self.t0
        return self.args.ign_off_at <= t < self.args.ign_off_at + self.args.ign_off_for

    def answer(self, cmd):
        if cmd == "ATZ":
            return "\r\rELM327 v1.5"
        if cmd == "ATRV":
            return "12.6V" if self.t0 is None else "14.1V"
        if cmd.startswith("AT"):
            return "OK"
        if self.ignition_off() and not cmd.startswith("AT"):
            return "NO DATA" if cmd != "0100" else "SEARCHING...\rUNABLE TO CONNECT"
        if cmd == "0100":
            if self.off_left > 0:
                self.off_left -= 1
                return "SEARCHING...\rUNABLE TO CONNECT"
            if self.t0 is None:
                self.t0 = time.monotonic()
                return "SEARCHING...\r4100BE3FA813"
            return "4100BE3FA813"
        if self.t0 is None:
            return "NO DATA"
        rpm, kmh, cool = drive(time.monotonic() - self.t0)
        data = {"010C": "%04X" % int(rpm * 4), "010D": "%02X" % int(kmh),
                "0105": "%02X" % int(round(cool + 40))}
        if cmd in data:
            return "4" + cmd[1:] + data[cmd]
        return "NO DATA"


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", default="OBDII")
    ap.add_argument("--off", type=int, default=2, help="0100 requests answered UNABLE TO CONNECT first")
    ap.add_argument("--log")
    ap.add_argument("--ign-off-at", type=float, default=0, help="switch the car off this many seconds into the drive")
    ap.add_argument("--ign-off-for", type=float, default=15)
    ap.add_argument("--seconds", type=float, default=0, help="stop after this long (0 = run until Ctrl-C)")
    ap.add_argument("--serial", help="serial port of a board built with -DSERIAL_TEST_ADAPTER")
    args = ap.parse_args()
    a = Adapter(args)
    if args.serial:
        return run_serial(a, args)
    from bless import BlessServer, GATTAttributePermissions, GATTCharacteristicProperties
    server = BlessServer(name=args.name)

    def on_write(characteristic, value, **kw):
        a.buf += bytes(value).decode("ascii", "replace")
        while "\r" in a.buf:
            cmd, a.buf = a.buf.split("\r", 1)
            cmd = cmd.strip().upper().replace(" ", "")
            if not cmd:
                continue
            a.count += 1
            reply = a.answer(cmd)
            a.note("%s -> %s" % (cmd, reply.replace("\r", "|")))
            out = (reply + "\r\r>").encode()
            ch = server.get_characteristic(RX)
            for i in range(0, len(out), 20):   # one notification per 20 bytes, like a real adapter
                ch.value = bytearray(out[i:i + 20])
                server.update_value(SVC, RX)

    server.write_request_func = on_write
    server.read_request_func = lambda c, **kw: c.value
    await server.add_new_service(SVC)
    await server.add_new_characteristic(SVC, RX, GATTCharacteristicProperties.notify | GATTCharacteristicProperties.read,
                                        None, GATTAttributePermissions.readable)
    await server.add_new_characteristic(SVC, TX, GATTCharacteristicProperties.write |
                                        GATTCharacteristicProperties.write_without_response,
                                        None, GATTAttributePermissions.writeable)
    await server.start()
    a.note("advertising as %s" % args.name)
    t_end = time.monotonic() + args.seconds if args.seconds else None
    try:
        while t_end is None or time.monotonic() < t_end:
            await asyncio.sleep(0.5)
    finally:
        a.note("stopping after %d commands" % a.count)
        await server.stop()

def run_serial(a, args):
    import serial
    port = serial.Serial(None, 115200, timeout=0.05)
    port.port = args.serial
    port.dtr = False   # DTR holds GPIO0 (the BOOT button) low on most USB-serial boards
    port.rts = False
    port.open()
    port.rts = True; time.sleep(0.1); port.rts = False   # reset the board so we see it start
    a.note("serial adapter on %s" % args.serial)
    t_end = time.monotonic() + args.seconds if args.seconds else None
    line = b""
    while t_end is None or time.monotonic() < t_end:
        line += port.read(256)
        while b"\n" in line:
            raw, line = line.split(b"\n", 1)
            text = raw.decode("ascii", "replace").rstrip("\r")
            if text.startswith("ELM> "):
                cmd = text[5:].strip().upper().replace(" ", "")
                a.count += 1
                reply = a.answer(cmd)
                a.note("%s -> %s" % (cmd, reply.replace("\r", "|")))
                port.write((reply + "\r\r>").encode())
            elif text:
                a.note("board: " + text[:200])   # boot noise can be long
    a.note("stopping after %d commands" % a.count)


if __name__ == "__main__":
    asyncio.run(main())
