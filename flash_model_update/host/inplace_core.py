"""InPlace: network updates that are written over the old weights in NOR flash by clearing bits only.

Our own implementation of the method in S. M. Mahbub Uddin Ahmed, "In-Place Updating of Neural Network
Weights in NOR Flash Memory Without Erase Operations", arXiv:2612.48998 (2026). The paper has no public code.

Shared by train_and_compare.py (the accuracy comparison) and make_packages.py (the files the board installs).
The byte format, the decoder assignment and the network must match flash_model_update.ino exactly.
"""
import glob, os, struct, wave, zlib
import numpy as np
import torch
import torch.nn.functional as F

# ---------------------------------------------------------------- the network (same numbers in the sketch)
N_MFCC, N_FRAMES, N_CLASSES = 13, 48, 10
LAYERS = [  # (in, out, kernel, stride)
    (13, 48, 5, 1),
    (48, 64, 3, 2),
    (64, 96, 3, 2),
    (96, 96, 3, 1),
]
SIZES = [o * i * k for (i, o, k, s) in LAYERS]
OFFSETS = np.cumsum([0] + SIZES)[:-1].tolist()
N_WEIGHTS = sum(SIZES)                       # 58,416 main weights, one byte each
BLOCK = 4096                                 # NOR flash erase block
INPUT_SCALE = 1.0 / 32.0                     # features are sent as int8, value = q / 32
DECODER_SEED = 0x1F2E3D4C


# ---------------------------------------------------------------- bytes and the two decoders (paper eq. 3)
def decode(byte, d):
    """Byte -> integer weight. Bit 7 is the sign (1 = negative), bits 0-6 the magnitude m.
    Decoder 0 gives s*m, decoder 1 gives s*(127-m): clearing magnitude bits moves the weight
    towards zero under decoder 0 and away from zero under decoder 1."""
    s = -1 if byte & 0x80 else 1
    m = byte & 0x7F
    return s * m if d == 0 else s * (127 - m)


VALUE = np.array([[decode(b, d) for b in range(256)] for d in range(2)], dtype=np.int16)   # [d][byte]


def popcount(x):
    return bin(x).count("1")


def _closest_table():
    """BEST[d][b][t+127]: the byte c with c & b == c (reachable from b by clearing bits) whose value is
    closest to the integer target t (paper eq. 1 and 2). Ties go to the byte with more 1 bits left, so
    later updates keep more freedom."""
    best = np.zeros((2, 256, 255), dtype=np.uint8)
    for d in range(2):
        for b in range(256):
            subs = [c for c in range(256) if c & b == c]
            for t in range(-127, 128):
                c = min(subs, key=lambda c: (abs(VALUE[d][c] - t), -popcount(c), c))
                best[d, b, t + 127] = c
    return best


_cache = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".closest_table.npy")
if os.path.exists(_cache):
    BEST = np.load(_cache)
else:
    BEST = _closest_table()
    np.save(_cache, BEST)


def decoder_assignment(n=N_WEIGHTS, seed=DECODER_SEED):
    """One decoder per weight, chosen with equal probability from a fixed seed (xorshift32, top bit).
    The board computes the same sequence at start-up, so the assignment never has to be stored."""
    x = seed
    out = np.zeros(n, dtype=np.uint8)
    for i in range(n):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        out[i] = x >> 31
    return out


DEC = decoder_assignment()


# ---------------------------------------------------------------- features: MFCC, 13 x 48 frames
def _mel_filters(n_mels=26, n_fft=256, sr=8000):
    mel = lambda f: 2595 * np.log10(1 + f / 700)
    inv = lambda m: 700 * (10 ** (m / 2595) - 1)
    pts = inv(np.linspace(mel(0), mel(sr / 2), n_mels + 2))
    bins = np.floor((n_fft + 1) * pts / sr).astype(int)
    fb = np.zeros((n_mels, n_fft // 2 + 1))
    for m in range(1, n_mels + 1):
        a, b, c = bins[m - 1], bins[m], bins[m + 1]
        for k in range(a, b):
            fb[m - 1, k] = (k - a) / max(b - a, 1)
        for k in range(b, c):
            fb[m - 1, k] = (c - k) / max(c - b, 1)
    return fb


_FB = _mel_filters()
_DCT = np.array([[np.cos(np.pi * k * (2 * n + 1) / 52) * (np.sqrt(1 / 26) if k == 0 else np.sqrt(2 / 26))
                  for n in range(26)] for k in range(N_MFCC)])


def mfcc(sig):
    """25 ms frames every 10 ms at 8 kHz, 48 frames (0.5 s) centred on the loudest part."""
    sig = sig.astype(np.float64) / 32768.0
    need = 200 + 80 * (N_FRAMES - 1)
    if len(sig) > need:
        e = np.convolve(sig ** 2, np.ones(400), "same")
        centre = int(np.argmax(np.convolve(e, np.ones(need), "valid"))) if len(e) > need else 0
        sig = sig[centre:centre + need]
    else:
        pad = need - len(sig)
        sig = np.pad(sig, (pad // 2, pad - pad // 2))
    sig = np.append(sig[0], sig[1:] - 0.97 * sig[:-1])
    win = np.hamming(200)
    frames = np.stack([sig[i * 80:i * 80 + 200] * win for i in range(N_FRAMES)])
    power = np.abs(np.fft.rfft(frames, 256)) ** 2 / 256
    return (_DCT @ np.log(_FB @ power.T + 1e-8)).astype(np.float32)        # 13 x 48


def load_fsdd(folder):
    """Free Spoken Digit Dataset v1.0.10 (CC BY-SA 4.0): 6 speakers x 10 digits x 50 recordings."""
    X, digit, speaker, index = [], [], [], []
    for f in sorted(glob.glob(os.path.join(folder, "recordings", "*.wav"))):
        d, spk, idx = os.path.basename(f)[:-4].split("_")
        w = wave.open(f)
        X.append(mfcc(np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)))
        digit.append(int(d)); speaker.append(spk); index.append(int(idx))
    return np.stack(X), np.array(digit), np.array(speaker), np.array(index)


def quantise_features(X, mean, std):
    """What the board receives: normalised features rounded to int8 (value = q / 32)."""
    return np.clip(np.round((X - mean[None, :, None]) / std[None, :, None] / INPUT_SCALE), -127, 127).astype(np.int8)


# ---------------------------------------------------------------- the model in torch
BEST_T = torch.tensor(BEST.astype(np.int64))
VALUE_T = torch.tensor(VALUE.astype(np.float32))
DEC_T = torch.tensor(DEC.astype(np.int64))


class Net(torch.nn.Module):
    """Four 1-D convolutions with 8-bit main weights and float activations, then a linear layer.
    Auxiliary parameters (retrained and written to blank flash in every update): a gain and an offset per
    channel, the linear layer and its bias. Main weights: everything in the four convolutions."""

    def __init__(self):
        super().__init__()
        self.w = torch.nn.ParameterList([torch.nn.Parameter(torch.randn(o, i, k) * (2 / (i * k)) ** 0.5)
                                         for (i, o, k, s) in LAYERS])
        self.gain = torch.nn.ParameterList([torch.nn.Parameter(torch.ones(o)) for (i, o, k, s) in LAYERS])
        self.offset = torch.nn.ParameterList([torch.nn.Parameter(torch.zeros(o)) for (i, o, k, s) in LAYERS])
        self.fc = torch.nn.Linear(LAYERS[-1][1], N_CLASSES)
        self.scale = None                   # per-layer step, fixed after the first training
        self.stored = None                  # uint8 bytes currently in flash (None: float training)
        self.free = None                    # bool mask of weights allowed to take a new byte

    def main_params(self):
        return list(self.w)

    def aux_params(self):
        return list(self.gain) + list(self.offset) + list(self.fc.parameters())

    def layer_weights(self, l):
        w = self.w[l]
        if self.scale is None:
            return w
        o = OFFSETS[l]
        n = SIZES[l]
        dec = DEC_T[o:o + n]
        t = torch.clamp(torch.round(w.detach().flatten() / self.scale[l]), -127, 127).long() + 127
        if self.stored is None:
            base = torch.full((n,), 255, dtype=torch.long)
        else:
            base = torch.as_tensor(self.stored[o:o + n].astype(np.int64))
        byte = BEST_T[dec, base, t]
        if self.free is not None:
            byte = torch.where(torch.as_tensor(self.free[o:o + n]), byte, base)
        q = VALUE_T[dec, byte].view_as(w) * self.scale[l]
        return w + (q - w).detach()         # straight-through estimator

    def forward(self, x, n_active=N_CLASSES):
        for l, (i, o, k, s) in enumerate(LAYERS):
            x = F.conv1d(x, self.layer_weights(l), stride=s, padding=k // 2)
            x = F.relu(x * self.gain[l][None, :, None] + self.offset[l][None, :, None])
        x = self.fc(x.mean(dim=2))
        if n_active < N_CLASSES:
            x = torch.cat([x[:, :n_active], torch.full_like(x[:, n_active:], -1e4)], dim=1)
        return x

    # bytes the current real weights would be stored as, given the stored bytes (or blank flash)
    def target_bytes(self, base=None):
        out = np.zeros(N_WEIGHTS, dtype=np.uint8)
        for l in range(len(LAYERS)):
            o, n = OFFSETS[l], SIZES[l]
            t = np.clip(np.round(self.w[l].detach().numpy().flatten() / self.scale[l]), -127, 127).astype(int) + 127
            b = np.full(n, 255, dtype=np.int64) if base is None else base[o:o + n].astype(np.int64)
            out[o:o + n] = BEST[DEC[o:o + n], b, t]
        return out

    def set_from_bytes(self, stored):
        """Real weights := what the stored bytes decode to."""
        with torch.no_grad():
            for l in range(len(LAYERS)):
                o, n = OFFSETS[l], SIZES[l]
                v = VALUE[DEC[o:o + n], stored[o:o + n]].astype(np.float32) * self.scale[l]
                self.w[l].copy_(torch.tensor(v).view_as(self.w[l]))


# ---------------------------------------------------------------- the auxiliary blob (little-endian float32)
def aux_blob(net):
    vals = [float(s) for s in net.scale]
    for l in range(len(LAYERS)):
        vals += net.gain[l].detach().numpy().tolist() + net.offset[l].detach().numpy().tolist()
    vals += net.fc.weight.detach().numpy().flatten().tolist() + net.fc.bias.detach().numpy().tolist()
    return struct.pack("<%df" % len(vals), *vals)


AUX_FLOATS = len(LAYERS) + 2 * sum(o for (i, o, k, s) in LAYERS) + LAYERS[-1][1] * N_CLASSES + N_CLASSES


# ---------------------------------------------------------------- reference inference from bytes (what the board does)
def reference_logits(stored, aux, xq, n_active):
    """Plain float32 numpy, in the same order of operations as the sketch."""
    a = np.frombuffer(aux, dtype="<f4")
    p = len(LAYERS)
    scales = a[:p]
    x = xq.astype(np.float32) * np.float32(INPUT_SCALE)
    for l, (i, o, k, s) in enumerate(LAYERS):
        gain, off = a[p:p + o], a[p + o:p + 2 * o]
        p += 2 * o
        w = VALUE[DEC[OFFSETS[l]:OFFSETS[l] + SIZES[l]], stored[OFFSETS[l]:OFFSETS[l] + SIZES[l]]]
        w = w.astype(np.float32).reshape(o, i, k)
        T = x.shape[1]
        To = (T + 2 * (k // 2) - k) // s + 1
        xp = np.pad(x, ((0, 0), (k // 2, k // 2)))
        cols = np.stack([xp[:, t * s:t * s + k] for t in range(To)], axis=0)          # To x i x k
        acc = np.einsum("tik,oik->ot", cols, w).astype(np.float32)
        x = np.maximum(acc * scales[l] * gain[:, None] + off[:, None], 0).astype(np.float32)
    fw = a[p:p + LAYERS[-1][1] * N_CLASSES].reshape(N_CLASSES, -1)
    fb = a[p + LAYERS[-1][1] * N_CLASSES:]
    logits = fw @ x.mean(axis=1) + fb
    logits[n_active:] = -1e4
    return logits.astype(np.float32)


def blocks_needing_erase(old, new):
    """4 KB blocks of the weight area in which some bit has to go from 0 to 1."""
    bad = (new & ~old) != 0
    return len(set((np.nonzero(bad)[0] // BLOCK).tolist()))


def download_size(old, new, aux):
    """DEFLATE size of what has to be sent: positions and new bytes of changed weights, plus the aux blob."""
    idx = np.nonzero(old != new)[0]
    gaps = np.diff(np.concatenate([[-1], idx])).astype(np.uint32)
    # LEB128-style gap coding, then the bytes
    out = bytearray()
    for g in gaps:
        g = int(g)
        while True:
            b = g & 0x7F
            g >>= 7
            out.append(b | (0x80 if g else 0))
            if not g:
                break
    return len(zlib.compress(bytes(out) + new[idx].tobytes() + aux, 9))
