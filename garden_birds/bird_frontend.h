// Audio front-end for garden_birds: 3 s of 16 kHz audio -> 64 x 297 PCEN mel spectrogram.
// Mirrors host/features.py (after Pyck et al., arXiv:2612.26533): pre-emphasis 0.97,
// 6th-order Butterworth band-pass 200-7600 Hz, STFT (512-point Hann, hop 160), 64 mel bands,
// PCEN (0.4 s, gain 0.98, bias 2, power 0.5). Needs model_data.h for the constants.
#pragma once
// Keep a*b+c as two roundings, as on the desktop build (the ESP32-S3 FPU could fuse them).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off")
#endif
#include <math.h>
#include <stdint.h>
#include <string.h>

#define BF_SR 16000
#define BF_N_SAMPLES 48000
#define BF_NFFT 512
#define BF_HOP 160
#define BF_N_MELS 64
#define BF_N_FRAMES 297

static float bf_win[BF_NFFT];
static float bf_cos[BF_NFFT / 2], bf_sin[BF_NFFT / 2];
static uint16_t bf_rev[BF_NFFT];

static void bf_init(void) {
  for (int i = 0; i < BF_NFFT; i++) bf_win[i] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * i / BF_NFFT));
  for (int i = 0; i < BF_NFFT / 2; i++) {
    bf_cos[i] = (float)cos(2.0 * M_PI * i / BF_NFFT);
    bf_sin[i] = (float)-sin(2.0 * M_PI * i / BF_NFFT);
  }
  int bits = 0; while ((1 << bits) < BF_NFFT) bits++;
  for (int i = 0; i < BF_NFFT; i++) {
    int r = 0; for (int b = 0; b < bits; b++) if (i & (1 << b)) r |= 1 << (bits - 1 - b);
    bf_rev[i] = (uint16_t)r;
  }
}

// In-place iterative radix-2 FFT of BF_NFFT complex points.
static void bf_fft(float *re, float *im) {
  for (int i = 0; i < BF_NFFT; i++) {
    int j = bf_rev[i];
    if (j > i) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
  }
  for (int len = 2; len <= BF_NFFT; len <<= 1) {
    int half = len >> 1, step = BF_NFFT / len;
    for (int i = 0; i < BF_NFFT; i += len) {
      for (int k = 0; k < half; k++) {
        float wr = bf_cos[k * step], wi = bf_sin[k * step];
        int a = i + k, b = a + half;
        float tr = re[b] * wr - im[b] * wi;
        float ti = re[b] * wi + im[b] * wr;
        re[b] = re[a] - tr; im[b] = im[a] - ti;
        re[a] += tr; im[a] += ti;
      }
    }
  }
}

// x: 48000 samples. work: 48000 floats of scratch. out: 64*297 floats, row-major [mel][frame].
static void bf_features(const int16_t *x, float *work, float *out) {
  const float pre = 0.97f;
  work[0] = (float)x[0];
  for (int n = 1; n < BF_N_SAMPLES; n++) work[n] = (float)x[n] - pre * (float)x[n - 1];
  float zi[3][2] = {{0}};
  for (int n = 0; n < BF_N_SAMPLES; n++) {          // same order as scipy.signal.sosfilt
    float xc = work[n];
    for (int s = 0; s < 3; s++) {
      const float *c = BF_SOS[s];
      float xn = c[0] * xc + zi[s][0];
      zi[s][0] = c[1] * xc - c[4] * xn + zi[s][1];
      zi[s][1] = c[2] * xc - c[5] * xn;
      xc = xn;
    }
    work[n] = xc;
  }
  static float re[BF_NFFT], im[BF_NFFT];
  for (int t = 0; t < BF_N_FRAMES; t++) {
    const float *fr = work + t * BF_HOP;
    for (int i = 0; i < BF_NFFT; i++) { re[i] = fr[i] * bf_win[i]; im[i] = 0.0f; }
    bf_fft(re, im);
    for (int k = 0; k <= BF_NFFT / 2; k++) re[k] = re[k] * re[k] + im[k] * im[k];   // power
    int wi = 0;
    for (int m = 0; m < BF_N_MELS; m++) {
      float acc = 0.0f;
      const int st = BF_MEL_START[m], ln = BF_MEL_LEN[m];
      for (int j = 0; j < ln; j++) acc += BF_MEL_W[wi + j] * re[st + j];
      wi += ln;
      out[m * BF_N_FRAMES + t] = acc;
    }
  }
  // PCEN, one smoother per mel band
  const float s = BF_PCEN_S, bias_r = sqrtf(2.0f);
  for (int m = 0; m < BF_N_MELS; m++) {
    float *E = out + m * BF_N_FRAMES;
    float M = E[0];
    for (int t = 0; t < BF_N_FRAMES; t++) {
      if (t) M = (1.0f - s) * M + s * E[t];
      float g = powf(1e-6f + M, -0.98f);
      E[t] = sqrtf(E[t] * g + 2.0f) - bias_r;
    }
  }
}
