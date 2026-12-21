#!/usr/bin/env python3
"""nz_cells.py: drive NoModem's receive-only cell scanner (apps/cell_scan) from a computer.

It sends one console command to an ESP32-S3 running cell_scan, prints the board's output as it comes, and
then gives a short summary with New Zealand network names. Every cell can be added to a CSV log, so you
can compare places, antennas or days.

  python3 nz_cells.py --port /dev/cu.usbserial-XXXX selftest
  python3 nz_cells.py --port /dev/cu.usbserial-XXXX scan 3 --log cells.csv
  python3 nz_cells.py --port /dev/cu.usbserial-XXXX scan --log cells.csv        # all reachable bands
  python3 nz_cells.py --port /dev/cu.usbserial-XXXX meter 1867.5 --seconds 60   # signal meter

Cell identities (PCI, area code, cell id) point to the towers near you. The summary and the log hide
them unless you add --show-ids. The raw board output above the summary still shows them: don't post it.

Needs pyserial (pip install pyserial). MIT licence. NoModem itself is AGPL-3.0 and is not included here.
"""
import argparse
import csv
import json
import os
import re
import sys
import time
from datetime import datetime, timezone

import serial  # pyserial

PROMPT = "lte> "

# PLMN (MCC-MNC) codes seen on New Zealand networks. 530 is New Zealand.
NZ_NETWORKS = {
    "530-01": "One NZ",
    "530-05": "Spark",
    "530-06": "Skinny (Spark network)",
    "530-24": "2degrees",
}

# What the ESP32-S3 radio reaches, and what NZ uses there. Band 28 (700 MHz) and 5G n78 (3.5 GHz) are out of reach.
BAND_NOTES = {
    1: "2100 MHz",
    3: "1800 MHz (radio reaches 1840-1880 only)",
    7: "2600 MHz",
    40: "2300 MHz TDD (named, not decoded)",
}


def open_port(name, reset):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = name, 115200, 0.2
    s.dtr = False  # don't pull BOOT/EN on boards with auto-reset wiring
    s.rts = False
    s.open()
    time.sleep(0.1)
    s.reset_input_buffer()  # drop old bytes the driver kept
    if reset:
        s.rts = True  # EN low
        time.sleep(0.15)
        s.rts = False
        wait_for(s, "cell_scan: ready", 20, echo=True)
    return s


def wait_for(s, text, seconds, echo=False):
    buf, end = "", time.time() + seconds
    while time.time() < end:
        chunk = s.read(512).decode("utf-8", "replace")
        if chunk:
            if echo:
                sys.stdout.write(chunk)
                sys.stdout.flush()
            buf += chunk
            if text in buf:
                return buf
    raise TimeoutError(f"no '{text}' within {seconds} s")


def command(s, line, seconds):
    """Send one command, return every line up to the next prompt."""
    s.write(b"\r\n")  # get a fresh prompt first
    try:
        wait_for(s, PROMPT, 5)
    except TimeoutError:
        pass
    s.reset_input_buffer()
    s.write(line.encode() + b"\r\n")
    out = wait_for(s, PROMPT, seconds, echo=True)
    return out.replace("\r", "").split("\n")


def cells_from(lines):
    cells = []
    for ln in lines:
        if ln.startswith("JSON "):
            try:
                cells.append(json.loads(ln[5:]))
            except ValueError:
                print(f"(skipped a JSON line that did not parse: {ln[:60]})", file=sys.stderr)
    return cells


def networks(cell):
    names = [NZ_NETWORKS.get(p, p) for p in cell.get("plmn", [])]
    return " + ".join(names) if names else "-"


def summary(cells, show_ids):
    if not cells:
        print("\nNo cells. Try a window, another band, or an external antenna; run 'selftest' to check the board.")
        return
    print(f"\n{'MHz':>7}  band  {'what':38}  width   SNR dB  network")
    for c in sorted(cells, key=lambda c: -c.get("snr_db", -99)):
        width = f"{c['prb'] / 5:g} MHz" if c.get("prb") else "-"
        net = networks(c)
        if show_ids and "cell_id" in c:
            net += f"  (PCI {c['pci']}, TAC {c['tac']}, cell {c['cell_id']})"
        what = BAND_NOTES.get(c["band"], "")
        print(f"{c['mhz']:7.1f}  {c['band']:4d}  {what:38}  {width:6}  {c['snr_db']:6.1f}  {net}")
    ops = sorted({networks(c) for c in cells if c.get("plmn")})
    if ops:
        print("\nNetworks heard: " + "; ".join(ops))


def log_cells(path, cells, show_ids, label):
    new = not os.path.exists(path)
    now = datetime.now(timezone.utc).isoformat(timespec="seconds")
    with open(path, "a", newline="") as f:
        w = csv.writer(f)
        if new:
            w.writerow(["utc", "label", "mhz", "band", "duplex", "width_mhz", "ports", "signal_db_rel", "snr_db",
                        "network", "pci", "tac", "cell_id"])
        for c in cells:
            ids = [c.get("pci"), c.get("tac", ""), c.get("cell_id", "")] if show_ids else ["", "", ""]
            w.writerow([now, label, c["mhz"], c["band"], c["duplex"], c["prb"] / 5 if c.get("prb") else "",
                        c.get("ports", ""), c["signal_db"], c["snr_db"], networks(c)] + ids)
    print(f"\n{len(cells)} cell(s) added to {path}")


LOCK = re.compile(r"lock: PCI\s+(\d+) signal\s+(-?[\d.]+) dB \(relative\) SNR\s+(-?[\d.]+) dB")


def meter(s, mhz, seconds, log, label):
    s.write(b"\r\n")
    try:
        wait_for(s, PROMPT, 5)
    except TimeoutError:
        pass
    s.reset_input_buffer()
    s.write(f"lock {mhz}\r\n".encode())
    snrs, misses, buf, end = [], 0, "", time.time() + seconds
    rows = []
    while time.time() < end:
        buf += s.read(512).decode("utf-8", "replace")
        *lines, buf = buf.replace("\r", "").split("\n")
        for ln in lines:
            m = LOCK.search(ln)
            if m:
                snr = float(m.group(3))
                snrs.append(snr)
                rows.append([datetime.now(timezone.utc).isoformat(timespec="seconds"), label, mhz,
                             float(m.group(2)), snr])
                print(f"{len(snrs):4d}  SNR {snr:5.1f} dB  " + "#" * max(0, int(snr)))
            elif ln.startswith("lock:"):
                misses += "no cell" in ln
                print(ln)
    s.write(b"x")  # any key stops the meter
    wait_for(s, PROMPT, 10)
    if snrs:
        print(f"\n{len(snrs)} readings: SNR min {min(snrs):.1f}, median {sorted(snrs)[len(snrs) // 2]:.1f}, "
              f"max {max(snrs):.1f} dB")
    if misses:
        print(f"{misses} line(s) with no cell: the signal is near the edge, try moving the antenna")
    if log and rows:
        new = not os.path.exists(log)
        with open(log, "a", newline="") as f:
            w = csv.writer(f)
            if new:
                w.writerow(["utc", "label", "mhz", "signal_db_rel", "snr_db"])
            w.writerows(rows)
        print(f"{len(rows)} reading(s) added to {log}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", required=True, help="the board's serial port")
    ap.add_argument("--reset", action="store_true", help="reset the board first (RTS wired to EN)")
    ap.add_argument("--log", help="append the cells (or meter readings) to this CSV file")
    ap.add_argument("--label", default="", help="a note for the log, e.g. 'kitchen window, PCB antenna'")
    ap.add_argument("--show-ids", action="store_true", help="show and log PCI, area code and cell id")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sc = sub.add_parser("scan", help="scan all reachable bands, one band, or a MHz range")
    sc.add_argument("what", nargs="*", help="nothing, a band number (1, 3, 7), or FROM TO in MHz")
    sub.add_parser("selftest", help="made-up cells through the detector")
    sub.add_parser("xtal", help="show the stored crystal correction")
    me = sub.add_parser("meter", help="signal meter on one frequency")
    me.add_argument("mhz", type=float)
    me.add_argument("--seconds", type=int, default=60)
    a = ap.parse_args()

    s = open_port(a.port, a.reset)
    try:
        if a.cmd == "scan":
            lines = command(s, " ".join(["scan"] + a.what), 30 * 60)
            cells = cells_from(lines)
            summary(cells, a.show_ids)
            if a.log:
                log_cells(a.log, cells, a.show_ids, a.label)
        elif a.cmd == "meter":
            meter(s, a.mhz, a.seconds, a.log, a.label)
        else:
            command(s, a.cmd, 120)
    finally:
        s.close()


if __name__ == "__main__":
    main()
