// msm_dsp.h - the signal chain of the machine sound monitor, shared by the
// ESP32-S3 sketch and the desktop tools in host/ so both compute the same numbers.
//
// Follows R. Zewail et al., "On-Edge Acoustic Continual Anomaly Detection:
// A Cross-Platform Comparative Study", arXiv:2611.15465 (2026), Section III:
//   1 s of 16 kHz audio -> 49 frames of 480 samples (hop 320), symmetric
//   Hamming, zero-padded 512-point FFT, 257 magnitudes, first 215 averaged in
//   groups of 5 -> 43 buckets, log(1 + x)  =>  49 x 43 = 2107 numbers
//   -> Dense(64, ReLU) -> Dense(32) embedding (int8 weights)
//   -> Euclidean distance to a "normal" prototype, 3-in-a-row vote.
// Written from the paper's description; the authors' code is not public.
// Plain C, no libm calls, so a desktop build and the ESP32-S3 agree bit for bit
// (compile with floating-point contraction off; the pragmas below do that).
#pragma once
#include <stdint.h>
#include <string.h>
#include "msm_tables.h"

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define MSM_RATE 16000
#define MSM_FRAME 480
#define MSM_HOP 320
#define MSM_FFT 512
#define MSM_FRAMES 49
#define MSM_BUCKETS 43
#define MSM_BINS_PER_BUCKET 5
#define MSM_FEATURES (MSM_FRAMES * MSM_BUCKETS)  // 2107
#define MSM_HIDDEN 64
#define MSM_EMBED 32

// ---------- front end ----------

// Natural log for x >= 1 (we only ever take log(1 + x) with x >= 0).
// Range reduction with exact exponent handling, then a short atanh series.
static inline float msm_log1p(float x) {
  float v = 1.0f + x;
  union { float f; uint32_t u; } b = { v };
  int e = (int)((b.u >> 23) & 0xff) - 127;
  b.u = (b.u & 0x007fffffu) | 0x3f800000u;  // mantissa in [1, 2)
  float m = b.f;
  if (m > 1.41421356f) { m = m * 0.5f; e = e + 1; }
  float s = (m - 1.0f) / (m + 1.0f);
  float s2 = s * s;
  float poly = 1.0f + s2 * (0.333333343f + s2 * (0.2f + s2 * (0.142857149f + s2 * 0.111111112f)));
  return (float)e * 0.693147182f + 2.0f * s * poly;
}

// In-place radix-2 FFT of 512 complex points (forward).
static inline void msm_fft512(float *re, float *im) {
  for (int i = 1, j = 0; i < MSM_FFT; i++) {
    int bit = MSM_FFT >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      float t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  for (int len = 2; len <= MSM_FFT; len <<= 1) {
    int half = len >> 1, step = MSM_FFT / len;
    for (int i = 0; i < MSM_FFT; i += len) {
      for (int k = 0; k < half; k++) {
        float wr = MSM_COS[k * step], wi = -MSM_SIN[k * step];
        float xr = re[i + k + half], xi = im[i + k + half];
        float tr = xr * wr - xi * wi;
        float ti = xr * wi + xi * wr;
        re[i + k + half] = re[i + k] - tr;
        im[i + k + half] = im[i + k] - ti;
        re[i + k] = re[i + k] + tr;
        im[i + k] = im[i + k] + ti;
      }
    }
  }
}

static inline float msm_sqrt(float x) {
#if defined(__GNUC__)
  return __builtin_sqrtf(x);  // IEEE correctly rounded on both targets
#else
  return sqrtf(x);
#endif
}

// pcm: 16000 samples (one second). Samples are used at their int16 scale.
// out: 2107 features, frame-major (frame 0's 43 buckets first).
static inline void msm_features(const int16_t *pcm, float *out) {
  static float re[MSM_FFT], im[MSM_FFT];
  for (int f = 0; f < MSM_FRAMES; f++) {
    const int16_t *x = pcm + f * MSM_HOP;
    for (int n = 0; n < MSM_FFT; n++) {
      re[n] = n < MSM_FRAME ? (float)x[n] * MSM_HAMMING[n] : 0.0f;
      im[n] = 0.0f;
    }
    msm_fft512(re, im);
    for (int b = 0; b < MSM_BUCKETS; b++) {
      float sum = 0.0f;
      for (int k = 0; k < MSM_BINS_PER_BUCKET; k++) {
        int i = b * MSM_BINS_PER_BUCKET + k;
        sum = sum + msm_sqrt(re[i] * re[i] + im[i] * im[i]);
      }
      out[f * MSM_BUCKETS + b] = msm_log1p(sum / (float)MSM_BINS_PER_BUCKET);
    }
  }
}

// ---------- int8 encoder ----------

typedef struct {
  float in_scale;      // input q = clamp(round(x / in_scale) + in_zp, -128, 127)
  int32_t in_zp;
  const int8_t *w1;    // [64][2107]
  const int32_t *b1;   // [64], in accumulator units
  const float *s1;     // [64] = in_scale * weight scale of row j
  float h_scale;       // hidden q = clamp(round(relu / h_scale), 0, 255)
  const int8_t *w2;    // [32][64]
  const float *s2;     // [32] = h_scale * weight scale of row k
  const float *b2;     // [32]
} msm_model;

static inline int32_t msm_round(float x) {  // round half away from zero
  return (int32_t)(x >= 0.0f ? x + 0.5f : x - 0.5f);
}

static inline void msm_embed(const msm_model *m, const float *feat, float *emb) {
  static int16_t q[MSM_FEATURES];
  static int32_t h[MSM_HIDDEN];
  for (int i = 0; i < MSM_FEATURES; i++) {
    int32_t v = msm_round(feat[i] / m->in_scale) + m->in_zp;
    if (v < -128) v = -128;
    if (v > 127) v = 127;
    q[i] = (int16_t)(v - m->in_zp);
  }
  for (int j = 0; j < MSM_HIDDEN; j++) {
    const int8_t *w = m->w1 + (size_t)j * MSM_FEATURES;
    int32_t acc = m->b1[j];
    for (int i = 0; i < MSM_FEATURES; i++) acc += (int32_t)w[i] * q[i];
    float r = acc > 0 ? (float)acc * m->s1[j] : 0.0f;
    int32_t v = msm_round(r / m->h_scale);
    h[j] = v > 255 ? 255 : v;
  }
  for (int k = 0; k < MSM_EMBED; k++) {
    const int8_t *w = m->w2 + k * MSM_HIDDEN;
    int32_t acc = 0;
    for (int j = 0; j < MSM_HIDDEN; j++) acc += (int32_t)w[j] * h[j];
    emb[k] = (float)acc * m->s2[k] + m->b2[k];
  }
}

// ---------- prototype, distance, vote (paper Algorithm 1) ----------

typedef struct {
  float proto[MSM_EMBED];
  int learned;     // embeddings folded into the prototype so far
  float tau;       // distance threshold
  float alpha;     // continual-learning rate (paper: 0.1)
  int votes;       // consecutive windows needed to raise an alarm (paper: 3)
  int streak;      // current run of windows above tau
} msm_detector;

static inline void msm_reset(msm_detector *d, float tau, float alpha, int votes) {
  memset(d, 0, sizeof(*d));
  d->tau = tau; d->alpha = alpha; d->votes = votes;
}

// Paper eq. (5): first embedding, then p <- (e + p) / 2 for each new one.
static inline void msm_learn(msm_detector *d, const float *e) {
  for (int k = 0; k < MSM_EMBED; k++)
    d->proto[k] = d->learned == 0 ? e[k] : 0.5f * (e[k] + d->proto[k]);
  d->learned++;
}

static inline float msm_distance(const msm_detector *d, const float *e) {
  float s = 0.0f;
  for (int k = 0; k < MSM_EMBED; k++) {
    float t = e[k] - d->proto[k];
    s = s + t * t;
  }
  return msm_sqrt(s);
}

// One window in monitoring mode. Returns 1 while the alarm condition holds
// (the last `votes` windows were all above tau). With `adapt` set, windows
// judged normal nudge the prototype, paper eq. (6).
static inline int msm_check(msm_detector *d, const float *e, int adapt, float *dist_out) {
  float dist = msm_distance(d, e);
  if (dist_out) *dist_out = dist;
  int above = dist > d->tau;
  d->streak = above ? d->streak + 1 : 0;
  if (adapt && !above)
    for (int k = 0; k < MSM_EMBED; k++)
      d->proto[k] = (1.0f - d->alpha) * d->proto[k] + d->alpha * e[k];
  return d->streak >= d->votes;
}

// ---------- commissioning and monitoring (shared by the sketch and msm_host) ----------
// LEARNING: 30 windows build the prototype (paper eq. 5).
// CHECKING: 30 more windows; tau = tau_factor x the largest distance seen. This replaces
//   the paper's offline threshold (eq. 4 / Table I's 0.7), which depends on the training
//   data and on the scale of the embedding; ours only needs the machine in front of it.
// MONITORING: paper Algorithm 1 with the 3-in-a-row vote; continual learning optional.
// Our addition: a window quieter than MSM_QUIET_FRACTION of the average loudness heard
// while learning counts as "machine off" and is skipped, so a pump that stops is not
// an alarm (silence is very far from the prototype).
#define MSM_LEARN_WINDOWS 30
#define MSM_CHECK_WINDOWS 30
#define MSM_QUIET_FRACTION 0.25f
enum { MSM_LEARNING = 0, MSM_CHECKING = 1, MSM_MONITORING = 2 };
enum { MSM_OK = 0, MSM_ALARM = 1, MSM_OFF = -1 };

// RMS level of one second, exact integer sum so both builds agree.
static inline float msm_rms(const int16_t *pcm) {
  int64_t sq = 0;
  for (int i = 0; i < MSM_RATE; i++) sq += (int32_t)pcm[i] * pcm[i];
  return msm_sqrt((float)sq / (float)MSM_RATE);
}

typedef struct {
  msm_detector det;
  int phase, n, adapt;
  float check_max, tau_factor;
  float loud_sum, quiet;   // average learning loudness and the "machine off" level
} msm_monitor;

static inline void msm_monitor_start(msm_monitor *m, float tau_factor, int adapt) {
  msm_reset(&m->det, 0.0f, 0.1f, 3);
  m->phase = MSM_LEARNING; m->n = 0; m->adapt = adapt;
  m->check_max = 0.0f; m->tau_factor = tau_factor;
  m->loud_sum = 0.0f; m->quiet = 0.0f;
}

// Feed one embedding and that second's RMS. *dist gets the distance to the prototype
// (-1 while learning or when the machine is off). Returns MSM_ALARM while the alarm
// condition holds, MSM_OFF for a skipped quiet second, else MSM_OK.
static inline int msm_monitor_step(msm_monitor *m, const float *e, float rms, float *dist) {
  *dist = -1.0f;
  if (m->phase == MSM_LEARNING) {
    msm_learn(&m->det, e);
    m->loud_sum = m->loud_sum + rms;
    if (++m->n == MSM_LEARN_WINDOWS) {
      m->quiet = MSM_QUIET_FRACTION * (m->loud_sum / (float)MSM_LEARN_WINDOWS);
      m->phase = MSM_CHECKING; m->n = 0;
    }
    return MSM_OK;
  }
  if (rms < m->quiet) { m->det.streak = 0; return MSM_OFF; }
  if (m->phase == MSM_CHECKING) {
    float d = msm_distance(&m->det, e);
    *dist = d;
    if (d > m->check_max) m->check_max = d;
    if (++m->n == MSM_CHECK_WINDOWS) {
      m->det.tau = m->tau_factor * m->check_max;
      m->phase = MSM_MONITORING;
    }
    return MSM_OK;
  }
  return msm_check(&m->det, e, m->adapt, dist) ? MSM_ALARM : MSM_OK;
}
