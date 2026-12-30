#!/usr/bin/env python3
"""A one-shot fake USB/IP server for testing airusb_check.py without a board.

It answers a single OP_REQ_DEVLIST the way AirUSB's send_devlist_response_()
does, sharing either nothing or one made-up printer on bus id 1-1.

    python3 fake_usbip_server.py 0 33240   # nothing plugged in
    python3 fake_usbip_server.py 1 33240   # one printer
"""
import socket
import struct
import sys

ndev, port = int(sys.argv[1]), int(sys.argv[2])
srv = socket.socket()
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", port))
srv.listen(1)
conn, _ = srv.accept()
assert struct.unpack(">HHI", conn.recv(8)) == (0x0111, 0x8005, 0)
out = struct.pack(">HHII", 0x0111, 0x0005, 0, ndev)
for _ in range(ndev):
    out += b"/sys/devices/pci0000:00/0000:00:01.2/usb1/1-1".ljust(256, b"\0")
    out += b"1-1".ljust(32, b"\0")
    out += struct.pack(">III", 1, 1, 2)            # bus 1, device 1, full speed
    out += struct.pack(">HHH", 0x1234, 0x5678, 0x0100)  # made-up vendor and product
    out += struct.pack(">6B", 0, 0, 0, 1, 1, 1)    # class per interface, 1 interface
    out += struct.pack(">BBBx", 7, 1, 2)           # printer class, bidirectional
conn.sendall(out)
conn.close()
