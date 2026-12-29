# Results from our board (30 December 2026)

YD-ESP32-23 (ESP32-S3 N16R8, 16 MB flash, 8 MB octal PSRAM), USB-serial adapter on
the COM pins at 115200 baud, ESP-IDF 5.5.4, tiny386 commit 10003c3 built with its
fast path (`fast/fast.c`, `-DUSE_FAST`), emulated 386 without FPU, 4 MB RAM,
FreeDOS 1.4 floppy from `make_disk.sh`. Screens were read by `host/drive.py`
(pyserial + the pyte terminal emulator) and turned into PNGs by
`host/render_screen.py`, so the pictures are exactly the characters and colours
the board sent.

| Screen | What |
|---|---|
| `boot.png` | SeaBIOS, the FreeDOS kernel, NANSI.SYS and the prompt |
| `try.png` | `TRY`, the list of things on the floppy |
| `mem.png` | `MEM`: 639 KB conventional + 3 MB extended |
| `eliza.png` | Eliza 1.01a (1989) |
| `edit.png` | FreeDOS Edit with the File menu open (Esc f from the terminal = Alt+F) |
| `basic.png` | Bywater BASIC 3.30 running `HELLO.BAS` |
| `tetris.png` | vitetris 0.55 (16-bit build) mid-game |

## Timings (wall clock, from `drive.py`)

| | Board, fast path | Board, plain interpreter in IRAM (-O2) | Board, plain interpreter in flash (-O3) | Desktop build (Mac, plain interpreter) |
|---|---|---|---|---|
| Reset to `A:\>` | 9.4-9.5 s | 11.3 s | 11.7 s | 4.7 s |
| `BWBASIC` start to its prompt | 6.1 s | 10.9 s | 11.0 s | 1.4 s |
| BASIC loop, 2,000 passes of `T=T+I` | 35.4 s | 44.1 s | 47.6 s | - |
| BASIC loop, 200,000 passes | - | - | - | 41.8 s |

So the board runs this loop at about 56 passes a second against about 4,800 on
one core of the Mac: roughly 85 times slower. Boot times are mostly BIOS and
floppy waits, so they don't scale the same way.

## Things that did not work over the serial screen

- `SUDOKU86` (FreeDOS games repo) needs a mouse and quits.
- `HANGMAN` switches to a VGA graphics mode, which the serial screen can't show.
  Both were left off the floppy.
- The DOS clock starts at 1 January 1970: the board has no clock to set it from.

## Bug found and fixed

Keys typed while the PC was booting locked up the keyboard and the screen
updates on the first build: tiny386's keyboard queue was being fed from the
screen task while the emulator task reset the keyboard. Key events now go
through a small queue and are handed to the emulated keyboard by the
emulator's own task, between CPU steps (`serial_screen_feed_keys`). After the
change, typing during boot just loses those keys, as on a real PC.
