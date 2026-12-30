#!/bin/sh
# Runs airusb_check.py against the fake server: nothing shared, then one printer.
set -e
cd "$(dirname "$0")"
for n in 0 1; do
    python3 fake_usbip_server.py $n 33240 &
    sleep 0.5
    python3 ../airusb_check.py 127.0.0.1 --port 33240
    wait
done
