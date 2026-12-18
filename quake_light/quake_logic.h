// Earthquake or not? Detection logic shared by the sketch and the desktop tests. No Arduino code in here.
// Method: J. Won, J. Park, J.-W. Park and I.-H. Kim, "BLESeis: Low-Cost IoT Sensor for Smart Earthquake
// Detection and Notification", Sensors 20(10), 2963, 2020, https://doi.org/10.3390/s20102963 (CC BY 4.0).
// Accelerations are in gal (cm/s2); 1 g = 980.665 gal.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

namespace quake {

const int FS = 200;                  // samples a second (the paper: 1100)
const int DECIMATE = 2;              // 200 -> 100 Hz after the low-pass (the paper: 1100 -> 110)
const int SECONDS = 10;              // length of one recording, as in the paper
const int RAW = FS * SECONDS;        // 2000 samples per axis
const int N = RAW / DECIMATE;        // 1000 samples per axis
const int FFT_N = 1024;
const int TAPS = 51;                 // 250 ms of filter, as in the paper (275 taps at 1100 Hz)
const int MAX_LTA = 30 * FS;         // longest background window we allow

struct Rules {
  float staSeconds, ltaSeconds, ratio;   // trigger: short average / long average
  float steady;                          // min/max of the four quarter-record deviations above this = steady vibration
  float knock;                           // and below this = one sharp knock, all over inside a quarter
  float lambda; int bins;                // earthquake if more than `bins` spectrum points exceed mean + lambda * deviation
  float minGal;                          // ignore recordings whose peak is below this
  float minLow;                          // and those with less than this share of their energy below 10 Hz
};
const Rules PAPER = {0.05f, 1.0f, 1.3f, 0.75f, 0, 0.5f, 25, 0, 0};
// Ours, tuned on half of 166 hours of real background and half of 1,075 GeoNet recordings (see host/README.md).
const Rules HOUSE = {1.0f, 30.0f, 3.0f, 0.75f, 0.02f, 0.5f, 0, 5.0f, 0.5f};

enum Verdict { STEADY = 1, STRUCTURE = 2, EARTHQUAKE = 3, TOO_SMALL = 4, TOO_SHARP = 5, KNOCK = 6 };

struct Result {
  Verdict verdict;
  float steadiness;      // min/max deviation of the four quarters
  int bins;              // spectrum points above the line
  float pga;             // peak of the filtered record, gal, largest axis
  float low;             // share of the energy below 10 Hz
  int axis;
};

// Gravity and slow drift out: one-pole high-pass at 0.1 Hz.
struct HighPass {
  float mean = 0; bool primed = false;
  float step(float x) {
    if (!primed) { mean = x; primed = true; }
    mean += (x - mean) * (float)(2 * M_PI * 0.1 / FS);
    return x - mean;
  }
};

// Two moving averages of the shaking's size, both ending at the newest sample.
struct StaLta {
  float ring[MAX_LTA]; int nSta, nLta, pos = 0; long seen = 0; double sta = 0, lta = 0;
  void begin(const Rules& r) {
    nSta = lroundf(r.staSeconds * FS); nLta = lroundf(r.ltaSeconds * FS);
    pos = 0; seen = 0; sta = lta = 0; memset(ring, 0, sizeof ring);
  }
  float step(float size) {                       // returns the ratio, 0 until the long window is full
    int oldSta = pos - nSta; if (oldSta < 0) oldSta += nLta;
    sta += size - ring[oldSta]; lta += size - ring[pos];
    ring[pos] = size; if (++pos == nLta) pos = 0;
    if (++seen < nLta || lta <= 0) return 0;
    return (float)((sta / nSta) / (lta / nLta));
  }
};

// The paper's low-pass: H(f) = 1 / (1 + (2 pi f / beta)^2n), n = 7, H(20 Hz) = 0.99, cut to 250 ms.
struct LowPass {
  float c[TAPS];
  LowPass() {
    const double fc = 20, alpha = 0.99, n2 = 14, beta = pow(alpha / (1 - alpha), 1 / n2) * 2 * M_PI * fc;
    const int M = 400;                                           // inverse transform by the midpoint rule
    double sum = 0, v[TAPS] = {};
    for (int i = 0; i < M; i++) {
      double f = (i + 0.5) * (FS / 2.0) / M, h = 1 / (1 + pow(2 * M_PI * f / beta, n2));
      for (int k = 0; k < TAPS; k++) v[k] += h * cos(2 * M_PI * (k - TAPS / 2) * f / FS);
    }
    for (double x : v) sum += x;
    for (int k = 0; k < TAPS; k++) c[k] = (float)(v[k] / sum);
  }
  void run(const float* in, float* out) const {                  // RAW in, N out; the ends repeat the edge sample
    for (int i = 0; i < N; i++) {
      float v = 0;
      for (int k = 0; k < TAPS; k++) { int j = i * DECIMATE + k - TAPS / 2; v += c[k] * in[j < 0 ? 0 : j >= RAW ? RAW - 1 : j]; }
      out[i] = v;
    }
  }
};

inline void fft(float* re, float* im) {                          // in place, FFT_N points
  for (int i = 1, j = 0; i < FFT_N; i++) {
    int b = FFT_N >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b;
    if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
  }
  for (int len = 2; len <= FFT_N; len <<= 1)
    for (int k = 0; k < len / 2; k++) {
      float wr = cosf(2 * (float)M_PI * k / len), wi = -sinf(2 * (float)M_PI * k / len);
      for (int i = k; i < FFT_N; i += len) {
        int j = i + len / 2; float xr = re[j] * wr - im[j] * wi, xi = re[j] * wi + im[j] * wr;
        re[j] = re[i] - xr; im[j] = im[i] - xi; re[i] += xr; im[i] += xi;
      }
    }
}

inline float deviation(const float* x, int n) {
  double m = 0, s = 0; for (int i = 0; i < n; i++) m += x[i]; m /= n;
  for (int i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m);
  return (float)sqrt(s / n);
}

// Peak ground acceleration (gal) to Modified Mercalli Intensity: the equation GeoNet's Shaking Layers uses
// (Moratalla et al. 2021, as given in GNS Science Report 2023/13, Table 3.4).
inline float mmi(float gal) {
  if (gal <= 0) return 1;
  float l = log10f(gal), m = l < 1.89137f ? 1.7601f + 1.992f * l : -1.9095f + 3.9322f * l;
  return m < 1 ? 1 : m;
}

// Classify one 10-second recording: three axes of RAW samples with gravity already removed.
inline Result classify(const float raw[3][RAW], const Rules& r) {
  static const LowPass lp;                                       // worked out once
  static float x[3][N], re[FFT_N], im[FFT_N];
  Result q = {EARTHQUAKE, 0, 0, 0, 0, 0};
  for (int a = 0; a < 3; a++) {
    lp.run(raw[a], x[a]);
    for (int i = 0; i < N; i++) if (fabsf(x[a][i]) > q.pga) { q.pga = fabsf(x[a][i]); q.axis = a; }
  }
  const float* s = x[q.axis];                                    // the paper has one axis; we take the one that shook most
  float lo = 1e30f, hi = 0;
  for (int k = 0; k < 4; k++) { float d = deviation(s + k * N / 4, N / 4); if (d < lo) lo = d; if (d > hi) hi = d; }
  q.steadiness = hi > 0 ? lo / hi : 1;

  memset(re, 0, sizeof re); memset(im, 0, sizeof im); memcpy(re, s, sizeof(float) * N);
  fft(re, im);
  double mean = 0, sq = 0; const int H = FFT_N / 2;
  for (int i = 0; i < H; i++) { re[i] = re[i] * re[i] + im[i] * im[i]; mean += re[i]; }
  mean /= H; for (int i = 0; i < H; i++) sq += (re[i] - mean) * (re[i] - mean);
  float line = (float)(mean + r.lambda * sqrt(sq / H));
  for (int i = 0; i < H; i++) q.bins += re[i] > line;

  double all = 0, low = 0;
  for (int i = 1; i < H; i++) { all += re[i]; if (i * (float)(FS / DECIMATE) / FFT_N < 10) low += re[i]; }
  q.low = all > 0 ? low / all : 0;

  if (q.pga < r.minGal) q.verdict = TOO_SMALL;
  else if (q.steadiness > r.steady) q.verdict = STEADY;
  else if (q.steadiness < r.knock) q.verdict = KNOCK;
  else if (q.bins <= r.bins) q.verdict = STRUCTURE;
  else if (q.low < r.minLow) q.verdict = TOO_SHARP;
  return q;
}

// Feed it every sample; it returns true when a recording has just been classified.
struct Detector {
  Rules rules; HighPass hp[3]; StaLta trig; float rec[3][RAW]; int have = -1; long count = 0; float ratio = 0; Result last;
  void begin(const Rules& r) { rules = r; trig.begin(r); have = -1; count = 0; for (auto& h : hp) h = HighPass(); }
  bool recording() const { return have >= 0; }
  bool push(float x, float y, float z) {
    float a[3] = {hp[0].step(x), hp[1].step(y), hp[2].step(z)};
    ratio = trig.step(sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]));
    if (++count < 10 * FS) return false;                          // let the gravity filter settle
    if (have < 0 && ratio > rules.ratio) have = 0;
    if (have < 0) return false;
    for (int k = 0; k < 3; k++) rec[k][have] = a[k];
    if (++have < RAW) return false;
    have = -1; last = classify(rec, rules);
    return true;
  }
};

}  // namespace quake
