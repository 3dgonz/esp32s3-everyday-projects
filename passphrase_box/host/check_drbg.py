"""Check passphrase_box on a real board: python3 check_drbg.py <serial port> [rounds]

1. "selftest": the board runs its HMAC-DRBG on a fixed seed; we repeat it here
   with Python's hmac module and compare bytes and word picks.
2. Asks for many passphrases and dice rolls and checks that every word is in the
   EFF list, that no passphrase repeats, and that dice faces and word positions
   look evenly spread (chi-square).
Needs pyserial. eff_large_wordlist.txt is read from ../eff_wordlist.h.
"""
import hmac, os, re, sys, time
from collections import Counter

import serial


def drbg_update(K, V, data=b""):
    K = hmac.new(K, V + b"\x00" + data, "sha256").digest()
    V = hmac.new(K, V, "sha256").digest()
    if data:
        K = hmac.new(K, V + b"\x01" + data, "sha256").digest()
        V = hmac.new(K, V, "sha256").digest()
    return K, V


class Drbg:
    def __init__(self, seed):
        self.K, self.V = drbg_update(b"\x00" * 32, b"\x01" * 32, seed)

    def generate(self, n):
        out = b""
        while len(out) < n:
            self.V = hmac.new(self.K, self.V, "sha256").digest()
            out += self.V
        self.K, self.V = drbg_update(self.K, self.V)
        return out[:n]

    def uniform(self, n):
        limit = 65536 - 65536 % n
        while True:
            b = self.generate(2)
            v = b[0] | b[1] << 8
            if v < limit:
                return v % n


def words():
    h = open(os.path.join(os.path.dirname(__file__), "..", "eff_wordlist.h")).read()
    return " ".join(re.findall(r'^  "([^"]*)"', h, re.M)).split()


def main():
    port = sys.argv[1]
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 500
    W = words()
    assert len(W) == 7776 and len(set(W)) == 7776
    s = serial.Serial(port, 115200, timeout=0.5)
    time.sleep(0.5)
    s.reset_input_buffer()

    def ask(cmd, prefix):
        s.write((cmd + "\n").encode())
        end = time.time() + 10
        while time.time() < end:
            line = s.readline().decode("utf-8", "replace").strip()
            if line.startswith(prefix):
                return line[len(prefix):].strip()
        raise TimeoutError(cmd)

    st = ask("selftest", "SELFTEST")
    d = Drbg(bytes(range(32)))
    exp_bytes = d.generate(64).hex()
    exp_idx = [d.uniform(7776) for _ in range(6)]
    got = dict(kv.split("=", 1) for kv in st.split())
    ok1 = got["bytes"] == exp_bytes and [int(x) for x in got["words"].split(",")] == exp_idx
    ok2 = got["first"] == W[0] and got["last"] == W[-1]
    print("selftest bytes+indexes match Python:", ok1, "| word list ends match:", ok2)

    phrases, dice = [], Counter()
    pos = Counter()
    for i in range(rounds):
        p = ask("new", "PASS ").split()
        assert len(p) == 6 and all(w in W for w in p), p
        phrases.append(" ".join(p))
        for w in p:
            pos[W.index(w) * 6 // 7776] += 1  # which sixth of the list
        for f in ask("dice", "DICE ").split():
            dice[int(f)] += 1
    n_d, n_w = sum(dice.values()), sum(pos.values())
    chi_d = sum((dice[k] - n_d / 6) ** 2 / (n_d / 6) for k in range(1, 7))
    chi_w = sum((pos[k] - n_w / 6) ** 2 / (n_w / 6) for k in range(6))
    print(f"{rounds} passphrases, {len(set(phrases))} distinct; {n_w} words, all in the EFF list")
    print(f"dice faces {dict(sorted(dice.items()))} chi2={chi_d:.2f} (5 df, 5% critical 11.07)")
    print(f"words by sixth of the list {dict(sorted(pos.items()))} chi2={chi_w:.2f} (5 df, 5% critical 11.07)")
    print("status:", ask("status", "STATUS"))


if __name__ == "__main__":
    main()
