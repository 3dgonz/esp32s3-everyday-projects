#!/usr/bin/env python3
"""Read or change Pico FIDO's board settings over its smart-card (CCID) interface.

The setting that matters most is press-to-confirm. Pico FIDO ships with it OFF, so
every sign-in is approved without touching the board. Turn it on so a sign-in only
goes through after you press BOOT:

  python3 key_settings.py show
  python3 key_settings.py set --press 15        # wait up to 15 s for a BOOT press
  python3 key_settings.py set --brightness 4    # dim the RGB LED (0-15)

After `--press` is on, changing settings again needs a BOOT press as well.
The official PicoKey App can change these settings too; this is for people who
prefer a script.

Needs: pip install pyscard
MIT licence, 3DGo 2026. https://3dgo.co.nz/blog/esp32-s3-passkey-security-key-pico-fido/
"""
import argparse
import sys

from smartcard.System import readers

RESCUE_AID = [0xA0, 0x58, 0x3F, 0xC1, 0x9B, 0x7E, 0x4F, 0x21]
INS_WRITE, INS_READ = 0x1C, 0x1E

# Tag numbers from pico-keys-sdk src/fs/phy.h
TAGS = {0x0: "vidpid", 0x4: "led_gpio", 0x5: "led_brightness", 0x6: "options",
        0x8: "press_to_confirm_s", 0x9: "usb_product", 0xA: "enabled_curves",
        0xB: "enabled_usb_itf", 0xC: "led_driver"}
TAG_BTNESS, TAG_UP_BTN = 0x5, 0x8


def connect():
    rs = [r for r in readers() if "Pico Key" in str(r)] or readers()
    if not rs:
        sys.exit("No smart-card reader found. Is Pico FIDO running and plugged in by the USB port?")
    conn = rs[0].createConnection()
    conn.connect()
    data, sw1, sw2 = conn.transmit([0x00, 0xA4, 0x04, 0x00, len(RESCUE_AID)] + RESCUE_AID)
    if (sw1, sw2) != (0x90, 0x00):
        sys.exit(f"Couldn't select the settings applet: {sw1:02x}{sw2:02x}")
    return conn


def apdu(conn, ins, p1, data=b""):
    cmd = [0x80, ins, p1, 0x00]
    if data:
        cmd += [len(data)] + list(data)
    cmd += [0x00]
    resp, sw1, sw2 = conn.transmit(cmd)
    if sw1 == 0x61:  # more data waiting
        more, sw1, sw2 = conn.transmit([0x00, 0xC0, 0x00, 0x00, sw2])
        resp += more
    return bytes(resp), (sw1 << 8) | sw2


def parse(tlv):
    out, i = [], 0
    while i + 2 <= len(tlv):
        tag, ln = tlv[i], tlv[i + 1]
        out.append((tag, tlv[i + 2:i + 2 + ln]))
        i += 2 + ln
    return out


def build(items):
    b = bytearray()
    for tag, val in items:
        b += bytes([tag, len(val)]) + val
    return bytes(b)


def show(items):
    names = {t for t, _ in items}
    for tag, val in items:
        name = TAGS.get(tag, f"tag_{tag:#x}")
        if tag == 0x9:
            v = val.rstrip(b"\0").decode(errors="replace")
        elif tag == 0x0 and len(val) == 4:
            v = f"{val[:2].hex()}:{val[2:].hex()}"
        elif len(val) <= 4:
            v = int.from_bytes(val, "big")
        else:
            v = val.hex()
        print(f"  {name:20s} {v}")
    if TAG_UP_BTN not in names:
        print("  press_to_confirm_s   not set = OFF (sign-ins are approved without a press)")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("show")
    s = sub.add_parser("set")
    s.add_argument("--press", type=int, metavar="SECONDS",
                   help="press-to-confirm timeout in seconds (1-255), 0 = off")
    s.add_argument("--brightness", type=int, metavar="0-15", help="LED brightness, 15 = full")
    a = ap.parse_args()

    conn = connect()
    raw, sw = apdu(conn, INS_READ, 0x01)
    if sw != 0x9000:
        sys.exit(f"Read failed: {sw:04x}")
    items = parse(raw)
    if a.cmd == "show":
        show(items)
        return

    changes = {}
    if a.press is not None:
        changes[TAG_UP_BTN] = bytes([max(0, min(255, a.press))])
    if a.brightness is not None:
        changes[TAG_BTNESS] = bytes([max(0, min(15, a.brightness))])
    if not changes:
        sys.exit("Nothing to change.")
    # The board replaces all settings with what we send, so send the old ones too.
    new = [(t, v) for t, v in items if t not in changes] + list(changes.items())
    if a.press == 0:  # 0 means "off": leave the tag out altogether
        new = [(t, v) for t, v in new if t != TAG_UP_BTN]
    print("Writing settings (press BOOT now if press-to-confirm is already on)...")
    _, sw = apdu(conn, INS_WRITE, 0x01, build(new))
    if sw != 0x9000:
        sys.exit(f"Write refused: {sw:04x} (6985 = no BOOT press in time)")
    raw, _ = apdu(conn, INS_READ, 0x01)
    show(parse(raw))
    print("Saved.")


if __name__ == "__main__":
    main()
