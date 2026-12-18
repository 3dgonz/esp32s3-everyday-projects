# dns_adblock

A DNS ad blocker (a small Pi-hole style sinkhole) on an ESP32-S3 board with 8 MB PSRAM.
Point a device, or your router's DNS setting, at the board. Names on the blocklist get
`0.0.0.0`; everything else is passed to a public resolver.

Write-up: <https://3dgo.co.nz/blog/esp32-s3-dns-ad-blocker-pi-hole-alternative/>

- The board downloads the [StevenBlack hosts list](https://github.com/StevenBlack/hosts) itself
  over HTTPS, keeps it in PSRAM as sorted 64-bit FNV-1a hashes and saves a copy on the FAT
  partition. No desktop tool and no filesystem upload.
- A listed name also blocks its subdomains (`BLOCK_SUBDOMAINS`).
- Page at `http://adblock.local/`: share of lookups blocked, latest lookups, pause, "is it blocked?".
- LED: flashing blue = no list yet, faint green = working, red blink = blocked a lookup, amber = paused.
  BOOT pauses blocking for 5 minutes.

Build as described in the [top-level README](../README.md) (PSRAM must be set to OPI). Settings are
at the top of the sketch.

## Limits

- UDP only. A device that retries over TCP gets "connection refused".
- No answer cache: every allowed lookup goes to the public resolver.
- Nothing on the page needs a password. Anyone on your Wi-Fi can pause blocking or see the latest lookups
  (set `RECENT` to 0 to keep no history).
- If the board is off, devices that use it as their only DNS server stop resolving names.

## Desktop checks

`host/dns_test.py` (Python 3, standard library only) hashes a hosts file the same way as the board,
compares the board's answers with the list, and times replies. Run it without arguments for usage.

The idea comes from [M-Abozaid/esp32-c3-adblock](https://github.com/M-Abozaid/esp32-c3-adblock) (MIT),
which keeps 40-bit hashes in flash so it fits a board with no PSRAM. This sketch shares no code with it.
