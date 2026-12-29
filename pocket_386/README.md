# pocket_386: FreeDOS on an ESP32-S3, in your terminal

A 386 PC emulated on an ESP32-S3 N16R8 board, with no screen and no keyboard
attached. The PC's text screen and keyboard go over the board's USB serial
(COM) port to a terminal program on your computer. FreeDOS 1.4 boots from a
1.44 MB floppy image kept in the board's flash, and anything you save on it is
still there after a reset.

The emulator is [tiny386](https://github.com/hchunhui/tiny386) by Chunhui He
and contributors (BSD-3-Clause), which already runs DOS and Windows 9x on
ESP32-S3 boards with a built-in LCD. This folder adds the glue for a plain
board: a serial screen that sends only the characters that changed, a key
parser for terminal escape codes, and scripts that build the FreeDOS floppy
from the official downloads. Inspired by Shuveb Hussain's
[ESPC386](https://unixism.net/2026/12/espc386-an-esp32-powered-pc-emulator/)
(tiny386 on an ESP32-P4 with HDMI).

Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-dos-pc-emulator-freedos/)

## What you need

- An ESP32-S3 board with **8 MB PSRAM (octal)** and **16 MB flash** (N16R8).
- ESP-IDF 5.5 (tested with 5.5.4), `git`, `curl`, `unzip`,
  [mtools](https://www.gnu.org/software/mtools/) (`brew install mtools` /
  `apt install mtools`).
- A terminal that understands ANSI/VT100 codes and UTF-8: macOS Terminal or
  iTerm2 with `screen`, `picocom` or `tio` on Linux, PuTTY or Windows Terminal
  with `plink`. The Arduino IDE's Serial Monitor won't do.

## Build and flash

```bash
./fetch_tiny386.sh      # tiny386 source at commit 10003c3 + SeaBIOS images
./make_disk.sh          # fs/pcdisk.img: FreeDOS 1.4 floppy (SHA-256 checked)
idf.py set-target esp32s3
idf.py -p <your-port> flash
screen <your-port> 115200      # or: picocom -b 115200 <your-port>
```

Use the COM / UART USB-C port (the one with the USB-serial chip), not the
native USB port. `idf.py flash` writes the program and a 12 MB FAT partition
holding `fs/` (BIOS, `pc.ini` and the floppy). Later program-only changes:
`idf.py app-flash`; floppy-only changes: `idf.py storage-flash` (this wipes
anything saved on the floppy).

## Using it

- About 10 s after a reset you get `A:\>`. Type `TRY` for the list:
  `MEM`, `DIR`, `TREE`, `EDIT`, `ELIZA`, `TETRIS16`, `BWBASIC HELLO.BAS`.
- Alt+key: press Esc then the key quickly (most terminals send Alt that way;
  in macOS Terminal turn on "Use Option as Meta key"). F1-F12, arrows,
  Home/End, PgUp/PgDn, Insert and Delete work.
- **Ctrl-]** or the **BOOT button** sends the whole screen again, e.g. after
  you connect to a board that's already running. (Opening the port with most
  adapters resets the board anyway.)
- Settings are in `fs/pc.ini`: RAM (4 MB, the only size we tested; the board has 8 MB of PSRAM in all),
  386 or 486, an optional hard disk image (`hda = /fs/hdd.img`).

## Limits

- **Text modes only.** Graphics modes are emulated but not shown; programs
  that switch to graphics (most games) look frozen.
- **Slow.** About 85 times slower than the same emulator on a desktop Mac
  (see [results](results/README.md)). Text tools and small programs are fine.
- No mouse, no sound out, no network (the NE2000 card is emulated but not
  connected), and the DOS clock starts at 1970.
- Key presses arrive as quick press-and-release pairs; games that need a key
  held down don't feel right.

## Files

| File | What |
|---|---|
| `main/pocket_main.c` | Board glue: memory, BIOS loading, the emulator and screen tasks |
| `main/serial_screen.c` | Text screen to ANSI, terminal keys to PC scan codes |
| `fs/pc.ini` | tiny386 settings read at start-up |
| `disk/` | Start-up files copied onto the floppy |
| `make_disk.sh`, `packages.txt` | Build the floppy from FreeDOS 1.4 downloads |
| `host/drive.py` | Types into the board and reads its screen (our tests) |
| `host/render_screen.py` | Saves those screens as PNGs |
| `results/` | Screens and timings from our board |

## Licences

Our files: MIT, like the rest of this repository. tiny386: BSD-3-Clause (not
included, fetched by `fetch_tiny386.sh`; `serial_screen.c` adapts its
`term.c`). SeaBIOS: LGPL-3.0. FreeDOS and the programs on the floppy: GPL-2.0,
except Eliza (public domain) and vitetris (BSD-2-Clause); the floppy is built
on your machine from the FreeDOS servers, not shipped here.
