#!/usr/bin/env python3
"""Play chess against a TinyPawn engine in your terminal.

  python3 play.py /dev/cu.usbserial-XXXX          # an ESP32-S3 running the TinyPawn USB firmware (macOS)
  python3 play.py COM5                             # the same on Windows
  python3 play.py --black /dev/ttyUSB0             # you play Black
  python3 play.py "./uci_pc goliath.bin"           # no board: the PC build of the same engine

Type moves in UCI form: e2e4, g1f3, e7e8q (promotion), e1g1 (castling). 'undo' takes back your last
move, 'quit' ends the game. Needs pyserial for a board: pip install pyserial
"""
import argparse, shlex, subprocess, sys, time

PIECES = {"K": "♔", "Q": "♕", "R": "♖", "B": "♗", "N": "♘", "P": "♙",
          "k": "♚", "q": "♛", "r": "♜", "b": "♝", "n": "♞", "p": "♟"}


class Engine:
    """Line-based UCI over a serial port or a local process."""

    def __init__(self, target):
        if target.startswith(("/dev/", "COM", "com")):
            import serial  # pyserial
            self.port = serial.Serial()
            self.port.port, self.port.baudrate, self.port.timeout = target, 115200, 0.2
            self.port.dtr = self.port.rts = False  # don't hold the board in reset when the port opens
            self.port.open()
            self.proc = None
            time.sleep(2.0)                        # let it finish booting and copy the weights to PSRAM
            self.port.reset_input_buffer()
        else:
            self.proc = subprocess.Popen(shlex.split(target), stdin=subprocess.PIPE,
                                         stdout=subprocess.PIPE, text=True)
            self.port = None
        self.buf = b""

    def send(self, line):
        if self.port:
            self.port.write((line + "\n").encode())
        else:
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()

    def readline(self, timeout):
        end = time.time() + timeout
        if not self.port:
            return self.proc.stdout.readline().strip()
        while time.time() < end:
            if b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                return line.decode(errors="replace").strip()
            self.buf += self.port.read(256)
        return None

    def ask(self, line, until, timeout=30):
        """Send a command, return every line up to and including the first one starting with `until`."""
        self.send(line)
        got = []
        while True:
            l = self.readline(timeout)
            if l is None:
                sys.exit(f"no answer to '{line}' within {timeout} s: is the TinyPawn firmware running?")
            got.append(l)
            if l.startswith(until):
                return got


def show(fen, flip):
    rows = fen.split()[0].split("/")
    grid = []
    for r in rows:
        line = []
        for ch in r:
            line += ["·"] * int(ch) if ch.isdigit() else [PIECES[ch]]
        grid.append(line)
    ranks = range(8) if not flip else range(7, -1, -1)
    files = "abcdefgh" if not flip else "hgfedcba"
    for i in ranks:
        cells = grid[i] if not flip else grid[i][::-1]
        print(f" {8 - i}  " + " ".join(cells))
    print("    " + " ".join(files))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("target", help="serial port, or a command that runs a UCI engine")
    ap.add_argument("--black", action="store_true", help="you play Black (the board moves first)")
    a = ap.parse_args()

    eng = Engine(a.target)
    name = [l for l in eng.ask("uci", "uciok") if l.startswith("id name")]
    print(name[0][8:] if name else "engine ready")
    for l in eng.ask("isready", "readyok"):
        if "error" in l:
            sys.exit(l)

    moves = []

    def fen():
        cmd = "position startpos" + (" moves " + " ".join(moves) if moves else "")
        eng.send(cmd)
        out = eng.ask("d", "info string fen")
        errors = [l for l in out if "illegal move" in l]
        return out[-1][len("info string fen "):], errors

    board_turn = a.black  # True when it's the board's move
    while True:
        f, _ = fen()
        if board_turn:
            show(f, a.black)
            print("thinking...")
            t0 = time.time()
            out = eng.ask("go", "bestmove", timeout=60)
            best = out[-1].split()[1]
            if best == "0000":
                print("The board has no legal move: checkmate or stalemate. Game over.")
                return
            info = next((l for l in out if l.startswith("info depth")), "")
            win = next((l.split()[3] for l in out if "winprob" in l), "?")
            ms = info.split(" time ")[1].split()[0] if " time " in info else "?"
            print(f"board plays {best}  (thought {ms} ms, {time.time() - t0:.1f} s round trip, "
                  f"thinks it wins {int(win) / 10 if win != '?' else '?'}%)")
            moves.append(best)
            board_turn = False
            continue
        show(f, a.black)
        mv = input("your move: ").strip().lower()
        if mv in ("quit", "exit"):
            return
        if mv == "undo":
            del moves[-2:]
            continue
        moves.append(mv)
        _, errors = fen()
        if errors:
            print(f"{mv} is not legal here, try again")
            moves.pop()
            continue
        board_turn = True


if __name__ == "__main__":
    main()
