"""Reference audio front-end for garden_birds (after Pyck et al., arXiv:2612.26533).

3 s of 16 kHz audio -> pre-emphasis 0.97 -> 6th-order Butterworth band-pass 200-7600 Hz
-> STFT (NFFT 512, Hann, hop 160, no padding) -> 64 mel bands 200-7600 Hz -> PCEN
(time constant 0.4 s, gain 0.98, bias 2, power 0.5). Output: 64 x 297 float32.

Everything runs in float32 in the same order as garden_birds/bird_frontend.h, and the
constants the C code needs are written by export_constants().
"""
import numpy as np
from scipy import signal


def cf(v):
    """float -> C float literal"""
    t = f"{float(v):.9g}"
    if "." not in t and "e" not in t and "inf" not in t:
        t += ".0"
    return t + "f"

SR = 16000
N_SAMPLES = 3 * SR
NFFT = 512
HOP = 160
N_MELS = 64
FMIN, FMAX = 200.0, 7600.0
N_FRAMES = 1 + (N_SAMPLES - NFFT) // HOP          # 297
PRE = np.float32(0.97)
PCEN_T, PCEN_GAIN, PCEN_BIAS, PCEN_POWER, PCEN_EPS = 0.4, 0.98, 2.0, 0.5, 1e-6

SOS = signal.butter(3, [FMIN, FMAX], btype="bandpass", fs=SR, output="sos").astype(np.float32)
WINDOW = (0.5 - 0.5 * np.cos(2 * np.pi * np.arange(NFFT) / NFFT)).astype(np.float32)  # periodic Hann


def _hz_to_mel(f):
    return 2595.0 * np.log10(1.0 + f / 700.0)


def _mel_to_hz(m):
    return 700.0 * (10.0 ** (m / 2595.0) - 1.0)


def mel_filters():
    """HTK-style triangles, peak 1, as (start_bin, weights) per band and a dense matrix."""
    pts = _mel_to_hz(np.linspace(_hz_to_mel(FMIN), _hz_to_mel(FMAX), N_MELS + 2))
    freqs = np.arange(NFFT // 2 + 1) * SR / NFFT
    fb = np.zeros((N_MELS, NFFT // 2 + 1), np.float32)
    for m in range(N_MELS):
        lo, c, hi = pts[m], pts[m + 1], pts[m + 2]
        up = (freqs - lo) / (c - lo)
        down = (hi - freqs) / (hi - c)
        fb[m] = np.maximum(0.0, np.minimum(up, down))
    return fb


MEL = mel_filters()
_T = PCEN_T * SR / HOP
PCEN_S = np.float32((np.sqrt(1 + 4 * _T ** 2) - 1) / (2 * _T ** 2))


def features(x_int16):
    """x_int16: 48000 int16 samples (one 3 s frame). Returns 64 x 297 float32."""
    x = np.asarray(x_int16, dtype=np.float32)          # int16 units, not scaled to +-1
    assert x.shape == (N_SAMPLES,)
    y = np.empty_like(x)
    y[0] = x[0]
    y[1:] = x[1:] - PRE * x[:-1]
    y = signal.sosfilt(SOS, y).astype(np.float32)
    idx = np.arange(NFFT)[None, :] + HOP * np.arange(N_FRAMES)[:, None]
    frames = y[idx] * WINDOW
    spec = np.fft.rfft(frames, axis=1)
    power = (spec.real.astype(np.float32) ** 2 + spec.imag.astype(np.float32) ** 2)
    mel = (power @ MEL.T).T.astype(np.float32)            # 64 x 297
    return pcen(mel)


def pcen(E):
    s = PCEN_S
    M = np.empty_like(E)
    M[:, 0] = E[:, 0]
    for t in range(1, E.shape[1]):
        M[:, t] = (np.float32(1) - s) * M[:, t - 1] + s * E[:, t]
    gain = np.power(np.float32(PCEN_EPS) + M, np.float32(-PCEN_GAIN))
    out = np.power(E * gain + np.float32(PCEN_BIAS), np.float32(PCEN_POWER)) - np.float32(PCEN_BIAS ** PCEN_POWER)
    return out.astype(np.float32)


def export_constants():
    """C declarations for the front-end constants (band-pass, mel bands, PCEN)."""
    lines = [f"#define BF_PCEN_S {cf(PCEN_S)}"]
    lines.append("static const float BF_SOS[3][6] = {")
    for r in SOS:
        lines.append("  {" + ", ".join(cf(v) for v in r) + "},")
    lines.append("};")
    starts, lens, w = [], [], []
    for m in range(N_MELS):
        nz = np.nonzero(MEL[m])[0]
        starts.append(int(nz[0])); lens.append(int(len(nz))); w.extend(MEL[m, nz[0]:nz[-1] + 1].tolist())
    lines.append("static const uint16_t BF_MEL_START[64] = {" + ", ".join(map(str, starts)) + "};")
    lines.append("static const uint8_t BF_MEL_LEN[64] = {" + ", ".join(map(str, lens)) + "};")
    lines.append(f"static const float BF_MEL_W[{len(w)}] = {{" + ", ".join(cf(v) for v in w) + "};")
    return "\n".join(lines)


if __name__ == "__main__":
    print(N_FRAMES, float(PCEN_S))
    print(export_constants()[:400])
    print(features(np.random.default_rng(0).integers(-3000, 3000, N_SAMPLES).astype(np.int16)).mean())
