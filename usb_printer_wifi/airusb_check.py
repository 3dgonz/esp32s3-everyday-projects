#!/usr/bin/env python3
"""Ask an AirUSB (or any USB/IP) server which USB device it is sharing.

Works on macOS, Windows and Linux with plain Python 3, no admin rights and no
usbip tools. It only lists; it never attaches or changes anything.

    python3 airusb_check.py airusb-a1b2c3.local
    python3 airusb_check.py 192.168.1.50 --port 3240
"""
import argparse
import socket
import struct
import sys

USBIP_VERSION = 0x0111
OP_REQ_DEVLIST = 0x8005
OP_REP_DEVLIST = 0x0005

SPEEDS = {0: "unknown", 1: "low speed", 2: "full speed", 3: "high speed",
          4: "wireless", 5: "super speed"}
CLASSES = {0x00: "see interfaces", 0x01: "audio", 0x02: "comms", 0x03: "HID",
           0x06: "still image (scanner/camera)", 0x07: "printer",
           0x08: "mass storage", 0x09: "hub", 0x0A: "CDC data", 0x0E: "video",
           0xEF: "misc", 0xFF: "vendor specific"}


def recv_exact(sock, n):
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            raise ConnectionError("server closed the connection early")
        data += chunk
    return data


def list_devices(host, port, timeout):
    with socket.create_connection((host, port), timeout=timeout) as sock:
        sock.sendall(struct.pack(">HHI", USBIP_VERSION, OP_REQ_DEVLIST, 0))
        version, code, status = struct.unpack(">HHI", recv_exact(sock, 8))
        if code != OP_REP_DEVLIST:
            raise ValueError(f"not a USB/IP device list reply (code 0x{code:04x})")
        if status != 0:
            raise ValueError(f"server returned status {status}")
        (count,) = struct.unpack(">I", recv_exact(sock, 4))
        devices = []
        for _ in range(count):
            raw = recv_exact(sock, 312)
            path = raw[0:256].split(b"\0")[0].decode(errors="replace")
            busid = raw[256:288].split(b"\0")[0].decode(errors="replace")
            busnum, devnum, speed = struct.unpack(">III", raw[288:300])
            vid, pid, bcd = struct.unpack(">HHH", raw[300:306])
            dclass, dsub, dproto, cfg, ncfg, nif = struct.unpack(">6B", raw[306:312])
            interfaces = [struct.unpack(">BBBx", recv_exact(sock, 4)) for _ in range(nif)]
            devices.append(dict(path=path, busid=busid, speed=speed, vid=vid,
                                pid=pid, dclass=dclass, interfaces=interfaces))
        return version, devices


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("host", help="board name (airusb-xxxxxx.local) or IP address")
    ap.add_argument("--port", type=int, default=3240)
    ap.add_argument("--timeout", type=float, default=5.0)
    args = ap.parse_args(argv)
    try:
        version, devices = list_devices(args.host, args.port, args.timeout)
    except (OSError, ValueError, ConnectionError) as err:
        print(f"Could not read the device list from {args.host}:{args.port}: {err}")
        return 1
    print(f"{args.host}:{args.port} answered (USB/IP {version >> 8}.{version & 0xff:02x}), "
          f"{len(devices)} device(s) shared")
    if not devices:
        print("Nothing plugged in yet, or the device is off or still starting up.")
    for d in devices:
        kinds = {CLASSES.get(c, f"class 0x{c:02x}") for c, _, _ in d["interfaces"]}
        if d["dclass"]:
            kinds = {CLASSES.get(d["dclass"], f"class 0x{d['dclass']:02x}")}
        print(f"  bus id {d['busid']}  {d['vid']:04x}:{d['pid']:04x}  "
              f"{SPEEDS.get(d['speed'], d['speed'])}  {', '.join(sorted(kinds))}")
        print(f"  attach it with:  usbip attach -r {args.host} -b {d['busid']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
