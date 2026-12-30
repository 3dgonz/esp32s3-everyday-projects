// jet_matching.h - solver-free training of a universal differential equation
// (known physics + a small neural network) on a microcontroller.
//
// Written from the method in: P. Balamurali and H. Kamireddy, "TinyUDE:
// Solver-Free Universal Differential Equations on Microcontrollers via
// Lie-Taylor Jet Matching", arXiv:2609.26972 (2026). The paper publishes no
// code; everything here is our own implementation of its Sections 3.1-3.5,
// Algorithm 1 and Table 5. Our choices where the paper is silent are marked
// "OURS".
//
// One header, no allocation, no libraries. Used unchanged by the ESP32-S3
// sketch (float) and by host/desktop_run.cpp (float or double).
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef TUDE_REAL
#define TUDE_REAL float
#endif

namespace tude {

typedef TUDE_REAL real;
constexpr int N = 2;                 // state: theta, omega
constexpr int H = 16;                // 2 -> 16 -> 16 -> 2, tanh (paper Sec. 3.1)
constexpr int P = H * N + H + H * H + H + N * H + N;   // 354 parameters
constexpr int TAPS = 11;             // Savitzky-Golay: 2M+1 = 11 taps
constexpr int HALF = 5;              // M
constexpr int ORDER = 4;             // P = 4 (polynomial order)
constexpr int STRIDE = 5;            // full-rate phase sampling stride s
constexpr int M_MAX = 60;            // largest tap spacing m we allow (OURS)
constexpr int RING = TAPS * M_MAX;   // raw-sample ring per channel
constexpr int GATE_HIST = 256;       // windows kept for the gate median (OURS): longer than the
                                     // run of consecutive windows one push spoils (11 m / s <= 132)
constexpr int GATE_REFRESH = 32;     // recompute the median every this many windows (OURS)

#ifndef TUDE_RESERVOIR
#define TUDE_RESERVOIR 4096          // B (Table 5, single pendulum)
#endif
constexpr int B = TUDE_RESERVOIR;
constexpr int BATCH = 64;

// ---------------------------------------------------------------- settings
struct Config {
  float fs = 1000.0f;          // sensor rate, Hz
  float f_train = 25.0f;       // training rate while data streams in, Hz
  int total_updates = 8000;    // Adam steps in total (Table 5)
  float lr = 0.02f;            // Adam, cosine decay to 2 %
  float clip = 5.0f;           // gradient norm clip
  float ema = 0.999f;          // Polyak / EMA decay
  float lambda1 = 1.0f, lambda2_0 = 0.1f, snr_threshold = 12.0f;
  float cal_seconds = 10.0f;   // calibration before collecting (OURS)
  int m_cal = 40;              // tap spacing used during calibration (OURS)
  float kick_seconds = 8.0f;   // simulated pendulum: push it every this many seconds (OURS)
  bool push_flag = true;       // skip windows that contain a reported push (OURS)
  char ude_case = 'A';         // A: damping left out of the known physics
                               // B: damping known, gravity 10 % low
                               // C: both errors
};

// ---------------------------------------------------------------- random
struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed = 1) : s(seed * 2685821657736338717ULL + 1) {}
  uint32_t u32() { s ^= s >> 12; s ^= s << 25; s ^= s >> 27; return (uint32_t)((s * 2685821657736338717ULL) >> 32); }
  double uni() { return (u32() + 0.5) / 4294967296.0; }
  uint32_t below(uint32_t n) { return (uint32_t)(((uint64_t)u32() * n) >> 32); }
  double gauss() { double u = uni(), v = uni(); return sqrt(-2.0 * log(u)) * cos(6.283185307179586 * v); }
};

// ---------------------------------------------------------------- the "real" pendulum
// The paper's test bed: damped pendulum, g = 9.81, L = 1 m, c = 0.40, from (1.2, 0),
// "with periodic random re-excitation forces". We simulate it with RK4 in double at
// the sensor rate and re-excite it every kick_seconds by setting its energy to that
// of a random swing amplitude (OURS: the paper does not give the forcing).
struct Pendulum {
  double th = 1.2, om = 0.0, g = 9.81, L = 1.0, c = 0.40;
  double kick_seconds = 8.0, amp_lo = 0.5, amp_hi = 1.3, t = 0.0, next_kick = 8.0;
  static void f(double g, double L, double c, double th, double om, double& dth, double& dom) {
    dth = om; dom = -(g / L) * sin(th) - c * om;
  }
  void step(double dt, Rng& rng) {
    double k1a, k1b, k2a, k2b, k3a, k3b, k4a, k4b;
    f(g, L, c, th, om, k1a, k1b);
    f(g, L, c, th + 0.5 * dt * k1a, om + 0.5 * dt * k1b, k2a, k2b);
    f(g, L, c, th + 0.5 * dt * k2a, om + 0.5 * dt * k2b, k3a, k3b);
    f(g, L, c, th + dt * k3a, om + dt * k3b, k4a, k4b);
    th += dt / 6.0 * (k1a + 2 * k2a + 2 * k3a + k4a);
    om += dt / 6.0 * (k1b + 2 * k2b + 2 * k3b + k4b);
    t += dt;
    if (t >= next_kick) {                  // impulsive push: same angle, new speed
      next_kick += kick_seconds;
      double amp = amp_lo + (amp_hi - amp_lo) * rng.uni();
      double e = (g / L) * ((1 - cos(amp)) - (1 - cos(th)));   // kinetic energy wanted
      if (e > 0) om = (om >= 0 ? 1 : -1) * sqrt(2 * e);
    }
  }
};

// ---------------------------------------------------------------- Savitzky-Golay tables
struct SG {
  real D0[TAPS], D1[TAPS], D2[TAPS];   // rows of d! (A^T A)^-1 A^T  (eq. 19)
  real R[TAPS][TAPS];                  // I - A A^+  (polynomial misfit, eq. 27)
  real d0_center, d0_norm2, d2_norm;   // for eq. 23 and eq. 25
  void build() {
    double A[TAPS][ORDER + 1], AtA[ORDER + 1][2 * (ORDER + 1)];
    for (int i = 0; i < TAPS; i++) for (int j = 0; j <= ORDER; j++) A[i][j] = pow((double)(i - HALF), j);
    for (int a = 0; a <= ORDER; a++) for (int b = 0; b <= ORDER; b++) {
      double s = 0; for (int i = 0; i < TAPS; i++) s += A[i][a] * A[i][b];
      AtA[a][b] = s; AtA[a][ORDER + 1 + b] = (a == b);
    }
    for (int col = 0; col <= ORDER; col++) {            // Gauss-Jordan inverse
      int piv = col;
      for (int r = col + 1; r <= ORDER; r++) if (fabs(AtA[r][col]) > fabs(AtA[piv][col])) piv = r;
      for (int k = 0; k < 2 * (ORDER + 1); k++) { double t = AtA[col][k]; AtA[col][k] = AtA[piv][k]; AtA[piv][k] = t; }
      double d = AtA[col][col];
      for (int k = 0; k < 2 * (ORDER + 1); k++) AtA[col][k] /= d;
      for (int r = 0; r <= ORDER; r++) if (r != col) {
        double f = AtA[r][col];
        for (int k = 0; k < 2 * (ORDER + 1); k++) AtA[r][k] -= f * AtA[col][k];
      }
    }
    double pinv[ORDER + 1][TAPS];                       // (A^T A)^-1 A^T
    for (int a = 0; a <= ORDER; a++) for (int i = 0; i < TAPS; i++) {
      double s = 0; for (int b = 0; b <= ORDER; b++) s += AtA[a][ORDER + 1 + b] * A[i][b];
      pinv[a][i] = s;
    }
    double n0 = 0, n2 = 0;
    for (int i = 0; i < TAPS; i++) {
      D0[i] = (real)pinv[0][i]; D1[i] = (real)pinv[1][i]; D2[i] = (real)(2.0 * pinv[2][i]);
      n0 += pinv[0][i] * pinv[0][i]; n2 += 4.0 * pinv[2][i] * pinv[2][i];
    }
    for (int i = 0; i < TAPS; i++) for (int k = 0; k < TAPS; k++) {
      double s = 0; for (int a = 0; a <= ORDER; a++) s += A[i][a] * pinv[a][k];
      R[i][k] = (real)((i == k) - s);
    }
    d0_center = (real)pinv[0][HALF]; d0_norm2 = (real)n0; d2_norm = (real)sqrt(n2);
  }
};

// ---------------------------------------------------------------- the network N_theta
// Parameter layout in one flat array: W1[H][N] b1[H] W2[H][H] b2[H] W3[N][H] b3[N].
struct Net {
  enum { oW1 = 0, ob1 = oW1 + H * N, oW2 = ob1 + H, ob2 = oW2 + H * H, oW3 = ob2 + H, ob3 = oW3 + N * H };
  real sin_[N], sout[N];               // input and output scales from calibration
  // forward values kept for the backward passes
  real z0[N], h1[H], h2[H], o[N];
  real dz0[N], da1[H], dh1[H], da2[H], dh2[H], dout[N];

  void forward(const real* th, const real* x, real* out) {
    for (int i = 0; i < N; i++) z0[i] = x[i] / sin_[i];
    for (int j = 0; j < H; j++) {
      real a = th[ob1 + j];
      for (int i = 0; i < N; i++) a += th[oW1 + j * N + i] * z0[i];
      h1[j] = tanh(a);
    }
    for (int j = 0; j < H; j++) {
      real a = th[ob2 + j];
      for (int i = 0; i < H; i++) a += th[oW2 + j * H + i] * h1[i];
      h2[j] = tanh(a);
    }
    for (int k = 0; k < N; k++) {
      real a = th[ob3 + k];
      for (int j = 0; j < H; j++) a += th[oW3 + k * H + j] * h2[j];
      o[k] = a; out[k] = sout[k] * a;
    }
  }
  // J_N v (forward-mode tangent). Needs forward() first at the same x.
  void jvp(const real* th, const real* v, real* jv) {
    for (int i = 0; i < N; i++) dz0[i] = v[i] / sin_[i];
    for (int j = 0; j < H; j++) {
      real a = 0; for (int i = 0; i < N; i++) a += th[oW1 + j * N + i] * dz0[i];
      da1[j] = a; dh1[j] = (1 - h1[j] * h1[j]) * a;
    }
    for (int j = 0; j < H; j++) {
      real a = 0; for (int i = 0; i < H; i++) a += th[oW2 + j * H + i] * dh1[i];
      da2[j] = a; dh2[j] = (1 - h2[j] * h2[j]) * a;
    }
    for (int k = 0; k < N; k++) {
      real a = 0; for (int j = 0; j < H; j++) a += th[oW3 + k * H + j] * dh2[j];
      dout[k] = a; jv[k] = sout[k] * a;
    }
  }
  // grad += (dN/dtheta)^T u   (vector-Jacobian product). Needs forward().
  void vjp(const real* th, const real* u, real* grad) {
    real go[N], g2[H], g1[H];
    for (int k = 0; k < N; k++) { go[k] = sout[k] * u[k]; grad[ob3 + k] += go[k]; }
    for (int j = 0; j < H; j++) {
      real s = 0;
      for (int k = 0; k < N; k++) { grad[oW3 + k * H + j] += go[k] * h2[j]; s += th[oW3 + k * H + j] * go[k]; }
      g2[j] = s * (1 - h2[j] * h2[j]);
      grad[ob2 + j] += g2[j];
    }
    for (int i = 0; i < H; i++) {
      real s = 0;
      for (int j = 0; j < H; j++) { grad[oW2 + j * H + i] += g2[j] * h1[i]; s += th[oW2 + j * H + i] * g2[j]; }
      g1[i] = s * (1 - h1[i] * h1[i]);
      grad[ob1 + i] += g1[i];
    }
    for (int j = 0; j < H; j++) for (int i = 0; i < N; i++) grad[oW1 + j * N + i] += g1[j] * z0[i];
  }
  // grad += d/dtheta < w, J_N v >  with v held fixed (reverse mode over the JVP,
  // paper eq. 16 and Appendix A.1). Needs forward() and jvp(v) first.
  void vjp_of_jvp(const real* th, const real* w, real* grad) {
    real q[N], g_dh2[H], g_da2[H], g_h2[H], g_a2[H], g_dh1[H], g_da1[H], g_h1[H], g_a1[H];
    for (int k = 0; k < N; k++) q[k] = sout[k] * w[k];
    // dout = W3 dh2
    for (int j = 0; j < H; j++) {
      real s = 0;
      for (int k = 0; k < N; k++) { grad[oW3 + k * H + j] += q[k] * dh2[j]; s += th[oW3 + k * H + j] * q[k]; }
      g_dh2[j] = s;
    }
    // dh2 = (1 - h2^2) da2 ; h2 = tanh(a2)
    for (int j = 0; j < H; j++) {
      g_da2[j] = (1 - h2[j] * h2[j]) * g_dh2[j];
      g_h2[j] = -2 * h2[j] * da2[j] * g_dh2[j];
      g_a2[j] = (1 - h2[j] * h2[j]) * g_h2[j];
      grad[ob2 + j] += g_a2[j];
    }
    // da2 = W2 dh1 ; a2 = W2 h1 + b2
    for (int i = 0; i < H; i++) {
      real sd = 0, sp = 0;
      for (int j = 0; j < H; j++) {
        grad[oW2 + j * H + i] += g_da2[j] * dh1[i] + g_a2[j] * h1[i];
        sd += th[oW2 + j * H + i] * g_da2[j];
        sp += th[oW2 + j * H + i] * g_a2[j];
      }
      g_dh1[i] = sd; g_h1[i] = sp;
    }
    // dh1 = (1 - h1^2) da1 ; h1 = tanh(a1)
    for (int j = 0; j < H; j++) {
      g_da1[j] = (1 - h1[j] * h1[j]) * g_dh1[j];
      g_h1[j] += -2 * h1[j] * da1[j] * g_dh1[j];
      g_a1[j] = (1 - h1[j] * h1[j]) * g_h1[j];
      grad[ob1 + j] += g_a1[j];
    }
    // da1 = W1 dz0 ; a1 = W1 z0 + b1
    for (int j = 0; j < H; j++) for (int i = 0; i < N; i++) grad[oW1 + j * N + i] += g_da1[j] * dz0[i] + g_a1[j] * z0[i];
  }
};

// ---------------------------------------------------------------- known physics f_known
struct Known {
  real g = 9.81f, L = 1.0f, c = 0.0f;   // set by the UDE case
  void f(const real* x, real* out) const { out[0] = x[1]; out[1] = -(g / L) * sin(x[0]) - c * x[1]; }
  void jac(const real* x, real J[N][N]) const { J[0][0] = 0; J[0][1] = 1; J[1][0] = -(g / L) * cos(x[0]); J[1][1] = -c; }
};

struct Sample { real x[N], xd[N], xdd[N]; };

// ---------------------------------------------------------------- the whole learner
struct Learner {
  Config cfg;
  SG sg;
  Net net;
  Known known;
  Rng rng;
  real theta[P], grad[P], adam_m[P], adam_v[P], theta_ema[P];
  Sample reservoir[B];
  int filled = 0;                    // samples in the reservoir
  uint32_t offered = 0;              // windows offered to it (passed the gate)
  uint32_t windows = 0, rejected = 0;
  float ring[N][RING];
  uint32_t tick = 0;                 // samples received
  int m = 20;                        // tap spacing in use
  real s1[N], s2[N], xrms[N], sigma[N];
  real sigma_rel = 0, omega_c = 0, snr2 = 0, lambda2 = 0;
  bool calibrated = false;
  int updates = 0;
  uint32_t push_tick = 0, held = 0;   // last reported push; windows skipped because of pushes
  bool pushed = false;
  real last_loss = 0, last_l1 = 0, last_l2 = 0;
  // calibration sums
  double cal_x2[N], cal_d1[N], cal_d2[N], cal_e2[N]; uint32_t cal_n = 0;
  // gate history
  real gate_hist[N][GATE_HIST], gate_med[N]; int gate_count = 0, gate_pos = 0, gate_age = 0;

  void begin(const Config& c, uint64_t seed) {
    cfg = c; rng = Rng(seed);
    sg.build();
    // forget everything from a previous run
    filled = 0; offered = windows = rejected = held = push_tick = 0; pushed = false;
    tick = 0; calibrated = false; updates = 0; cal_n = 0;
    gate_count = gate_pos = gate_age = 0;
    sigma_rel = omega_c = snr2 = lambda2 = 0; last_loss = last_l1 = last_l2 = 0;
    known = Known();
    if (cfg.ude_case == 'A') { known.c = 0; known.g = 9.81f; }
    if (cfg.ude_case == 'B') { known.c = 0.40f; known.g = 0.9f * 9.81f; }
    if (cfg.ude_case == 'C') { known.c = 0; known.g = 0.9f * 9.81f; }
    m = cfg.m_cal;
    memset(ring, 0, sizeof ring); memset(cal_x2, 0, sizeof cal_x2); memset(cal_d1, 0, sizeof cal_d1);
    memset(cal_d2, 0, sizeof cal_d2); memset(cal_e2, 0, sizeof cal_e2);
    // Xavier-uniform weights, zero biases (OURS: the paper gives no initialiser)
    memset(theta, 0, sizeof theta);
    auto fill = [&](int off, int fan_out, int fan_in) {
      double a = sqrt(6.0 / (fan_in + fan_out));
      for (int i = 0; i < fan_out * fan_in; i++) theta[off + i] = (real)((2 * rng.uni() - 1) * a);
    };
    fill(Net::oW1, H, N); fill(Net::oW2, H, H); fill(Net::oW3, N, H);
    memcpy(theta_ema, theta, sizeof theta);
    memset(adam_m, 0, sizeof adam_m); memset(adam_v, 0, sizeof adam_v);
  }

  // window vector y for channel ch ending at the newest sample, tap spacing m
  void window(int ch, real* y) const {
    for (int i = 0; i < TAPS; i++) {
      uint32_t idx = tick - 1 - (uint32_t)(TAPS - 1 - i) * m;
      y[i] = ring[ch][idx % RING];
    }
  }

  // Tell the learner the system was just pushed from outside (a motor, a solenoid,
  // your finger with a button). Windows that include this moment are skipped. OURS:
  // the paper relies on the quality gate alone.
  void disturbance() { if (cfg.push_flag) { pushed = true; push_tick = tick; } }

  // Feed one sensor reading (both channels). Returns true when a training step ran.
  bool push(const real* y_in) {
    for (int ch = 0; ch < N; ch++) ring[ch][tick % RING] = (float)y_in[ch];
    tick++;
    if (tick < (uint32_t)(TAPS * m) || tick % STRIDE) return maybe_train();
    real y[N][TAPS], est[3][N];
    for (int ch = 0; ch < N; ch++) {
      window(ch, y[ch]);
      real dt = m / cfg.fs, a0 = 0, a1 = 0, a2 = 0;
      for (int i = 0; i < TAPS; i++) { a0 += sg.D0[i] * y[ch][i]; a1 += sg.D1[i] * y[ch][i]; a2 += sg.D2[i] * y[ch][i]; }
      est[0][ch] = a0; est[1][ch] = a1 / dt; est[2][ch] = a2 / (dt * dt);
    }
    if (pushed && tick - push_tick <= (uint32_t)(TAPS * m)) {     // window spans the push
      if (calibrated) held++;
      return maybe_train();
    }
    if (!calibrated) {
      // OURS: the quality gate also screens calibration windows, so the pushes that
      // re-excite the pendulum do not inflate the noise and scale estimates.
      if (gate_ok(y, true)) calibrate_step(y, est);
      if (tick >= (uint32_t)(cfg.cal_seconds * cfg.fs)) finish_calibration();
      return false;
    }
    windows++;
    if (!gate_ok(y)) { rejected++; return maybe_train(); }
    Sample s;
    for (int ch = 0; ch < N; ch++) { s.x[ch] = est[0][ch]; s.xd[ch] = est[1][ch]; s.xdd[ch] = est[2][ch]; }
    offer(s);
    return maybe_train();
  }

  void calibrate_step(real y[N][TAPS], real est[3][N]) {
    for (int ch = 0; ch < N; ch++) {
      cal_x2[ch] += (double)est[0][ch] * est[0][ch];
      cal_d1[ch] += (double)est[1][ch] * est[1][ch];
      cal_d2[ch] += (double)est[2][ch] * est[2][ch];
      double e = y[ch][HALF] - est[0][ch];
      cal_e2[ch] += e * e;
    }
    cal_n++;
  }

  void finish_calibration() {
    if (cal_n == 0) cal_n = 1;
    // Algorithm 1 lines 3-4
    real denom = 1 - 2 * sg.d0_center + sg.d0_norm2;                  // eq. 23
    real n1 = 0, n2 = 0, rel = 0, d1n2 = 0, dtc = cfg.m_cal / cfg.fs;
    for (int i = 0; i < TAPS; i++) d1n2 += sg.D1[i] * sg.D1[i];
    for (int ch = 0; ch < N; ch++) {
      xrms[ch] = (real)sqrt(cal_x2[ch] / cal_n);
      sigma[ch] = (real)sqrt(cal_e2[ch] / cal_n / denom);
      // OURS: take out the part of each RMS that is filtered noise, known from sigma
      double v1 = cal_d1[ch] / cal_n - d1n2 * sigma[ch] * sigma[ch] / (dtc * dtc);
      double v2 = cal_d2[ch] / cal_n - (double)sg.d2_norm * sg.d2_norm * sigma[ch] * sigma[ch] / ((double)dtc * dtc * dtc * dtc);
      s1[ch] = (real)sqrt(v1 > 0.01 * cal_d1[ch] / cal_n ? v1 : 0.01 * cal_d1[ch] / cal_n);
      s2[ch] = (real)sqrt(v2 > 0.01 * cal_d2[ch] / cal_n ? v2 : 0.01 * cal_d2[ch] / cal_n);
      n1 += s1[ch] * s1[ch]; n2 += s2[ch] * s2[ch];
      rel += sigma[ch] / xrms[ch];
    }
    sigma_rel = rel / N;                                              // OURS: mean over channels
    omega_c = sqrt(n2 / n1);                                          // OURS: ratio of norms
    real srel = sigma_rel < 1e-5f ? 1e-5f : sigma_rel;
    real dt_star = 0.09f / omega_c * pow(srel / 0.01f, 0.2f);         // eq. 24
    m = (int)lround(dt_star * cfg.fs);
    if (m < STRIDE) m = STRIDE;
    if (m > M_MAX) m = M_MAX;
    real dt = m / cfg.fs;
    snr2 = 1e30f;
    for (int ch = 0; ch < N; ch++) {                                  // eq. 25
      real noise2 = sg.d2_norm * sigma[ch] / (dt * dt);
      real r = noise2 > 0 ? s2[ch] / noise2 : 1e30f;
      if (r < snr2) snr2 = r;
    }
    lambda2 = snr2 >= cfg.snr_threshold ? cfg.lambda2_0 : 0;          // eq. 26
    for (int i = 0; i < N; i++) { net.sin_[i] = xrms[i]; net.sout[i] = s1[i]; }
    gate_count = gate_pos = gate_age = 0;                             // new m, new residual scale
    calibrated = true;
  }

  // eq. 27, per channel. strict (OURS, calibration only): 3 x median and no floor.
  bool gate_ok(real y[N][TAPS], bool strict = false) {
    real res[N]; bool ok = true;
    for (int ch = 0; ch < N; ch++) {
      real r2 = 0, y2 = 0;
      for (int i = 0; i < TAPS; i++) {
        real s = 0; for (int k = 0; k < TAPS; k++) s += sg.R[i][k] * y[ch][k];
        r2 += s * s; y2 += y[ch][i] * y[ch][i];
      }
      res[ch] = sqrt(r2);
      if (gate_count >= 32) {
        if (gate_age == 0) {             // refresh the median now and then
          static real tmp[GATE_HIST]; int n = gate_count < GATE_HIST ? gate_count : GATE_HIST;
          memcpy(tmp, gate_hist[ch], n * sizeof(real));
          for (int i = 1; i < n; i++) { real v = tmp[i]; int j = i - 1; while (j >= 0 && tmp[j] > v) { tmp[j + 1] = tmp[j]; j--; } tmp[j + 1] = v; }
          gate_med[ch] = (n & 1) ? tmp[n / 2] : 0.5f * (tmp[n / 2 - 1] + tmp[n / 2]);
        }
        real med = gate_med[ch];
        if (strict ? res[ch] > 3 * med : res[ch] > 6 * med + 0.02f * sqrt(y2 / TAPS)) ok = false;
      }
    }
    for (int ch = 0; ch < N; ch++) gate_hist[ch][gate_pos] = res[ch];
    gate_pos = (gate_pos + 1) % GATE_HIST; if (gate_count < GATE_HIST) gate_count++;
    if (gate_count >= 32) gate_age = (gate_age + 1) % GATE_REFRESH;
    return ok;
  }

  void offer(const Sample& s) {                                       // reservoir sampling
    offered++;
    if (filled < B) { reservoir[filled++] = s; return; }
    uint32_t j = rng.below(offered);
    if (j < (uint32_t)B) reservoir[j] = s;
  }

  bool maybe_train() {
    if (!calibrated || filled < B || updates >= cfg.total_updates) return false;
    uint32_t every = (uint32_t)(cfg.fs / cfg.f_train);
    if (tick % every) return false;
    train_step();
    return true;
  }

  // One Adam step on a minibatch of 64 (Algorithm 1 lines 14-16).
  void train_step() {
    memset(grad, 0, sizeof grad);
    real l1 = 0, l2 = 0;
    for (int b = 0; b < BATCH; b++) l_sample(reservoir[rng.below(filled)], l1, l2);
    real inv = (real)1.0 / BATCH, gn = 0;
    for (int i = 0; i < P; i++) { grad[i] *= inv; gn += grad[i] * grad[i]; }
    gn = sqrt(gn);
    real scale = gn > cfg.clip ? cfg.clip / gn : 1;
    updates++;
    real prog = (real)updates / cfg.total_updates;
    real lr = cfg.lr * (0.02f + 0.98f * 0.5f * (1 + cos(3.14159265f * prog)));
    const real b1 = 0.9f, b2 = 0.999f, eps = 1e-8f;
    real c1 = 1 - pow(b1, (real)updates), c2 = 1 - pow(b2, (real)updates);
    for (int i = 0; i < P; i++) {
      real g = grad[i] * scale;
      adam_m[i] = b1 * adam_m[i] + (1 - b1) * g;
      adam_v[i] = b2 * adam_v[i] + (1 - b2) * g * g;
      theta[i] -= lr * (adam_m[i] / c1) / (sqrt(adam_v[i] / c2) + eps);
      theta_ema[i] = cfg.ema * theta_ema[i] + (1 - cfg.ema) * theta[i];
    }
    last_l1 = l1 * inv; last_l2 = l2 * inv; last_loss = cfg.lambda1 * last_l1 + lambda2 * last_l2;
  }

  // Adds one sample's loss gradient to grad (paper eqs. 10-16).
  void l_sample(const Sample& s, real& l1, real& l2) {
    real Nx[N], fk[N], F[N], JN[N][N], JK[N][N], JF[N][N], e[N] = {1, 0};
    net.forward(theta, s.x, Nx);
    known.f(s.x, fk); known.jac(s.x, JK);
    for (int k = 0; k < N; k++) F[k] = fk[k] + Nx[k];
    real r1[N], u[N];
    for (int k = 0; k < N; k++) { r1[k] = (s.xd[k] - F[k]) / s1[k]; l1 += r1[k] * r1[k]; }
    for (int k = 0; k < N; k++) u[k] = -2 * cfg.lambda1 * r1[k] / s1[k];
    if (lambda2 > 0) {
      for (int i = 0; i < N; i++) {                                   // J_N, one column per JVP
        real col[N]; e[0] = (i == 0); e[1] = (i == 1);
        net.jvp(theta, e, col);
        for (int k = 0; k < N; k++) JN[k][i] = col[k];
      }
      for (int a = 0; a < N; a++) for (int b = 0; b < N; b++) JF[a][b] = JK[a][b] + JN[a][b];
      real G[N], r2[N], w[N];
      for (int a = 0; a < N; a++) { G[a] = 0; for (int b = 0; b < N; b++) G[a] += JF[a][b] * F[b]; }
      for (int k = 0; k < N; k++) { r2[k] = (s.xdd[k] - G[k]) / s2[k]; l2 += r2[k] * r2[k]; w[k] = -2 * r2[k] / s2[k]; }
      for (int b = 0; b < N; b++) {                                   // eq. 14, J_F^T term
        real t = 0; for (int a = 0; a < N; a++) t += JF[a][b] * (r2[a] / s2[a]);
        u[b] += -2 * lambda2 * t;
      }
      real wl[N] = {lambda2 * w[0], lambda2 * w[1]}, jv[N];
      net.jvp(theta, F, jv);                                          // v = sg[F]
      net.vjp_of_jvp(theta, wl, grad);
    }
    net.vjp(theta, u, grad);
  }

  // ------------------------------------------------------------ evaluation
  // Relative field error (eq. 9) on a 41 x 41 grid and the damping the network
  // learnt, c_hat = -sum(N_omega * omega) / sum(omega^2) (Sec. 3.1). The grid spans
  // the largest |theta| and |omega| in the reservoir. "visited" counts only grid
  // points with a reservoir sample in their cell (OURS: the paper does not give the
  // domain).
  struct Eval { real err_all, err_visited, c_hat; int visited; real th_max, om_max; };
  Eval evaluate(const real* th, double c_true = 0.40, double g_true = 9.81) {
    static uint8_t seen[41][41];
    Eval ev; ev.th_max = 1e-3f; ev.om_max = 1e-3f;
    for (int i = 0; i < filled; i++) {
      if (fabs(reservoir[i].x[0]) > ev.th_max) ev.th_max = fabs(reservoir[i].x[0]);
      if (fabs(reservoir[i].x[1]) > ev.om_max) ev.om_max = fabs(reservoir[i].x[1]);
    }
    memset(seen, 0, sizeof seen);
    for (int i = 0; i < filled; i++) {
      int a = (int)lround((reservoir[i].x[0] / ev.th_max + 1) * 20), b = (int)lround((reservoir[i].x[1] / ev.om_max + 1) * 20);
      if (a >= 0 && a < 41 && b >= 0 && b < 41) seen[a][b] = 1;
    }
    double num = 0, den = 0, numv = 0, denv = 0, cn = 0, cd = 0; int nv = 0;
    for (int a = 0; a < 41; a++) for (int b = 0; b < 41; b++) {
      real x[N] = {(real)(ev.th_max * (a / 20.0 - 1)), (real)(ev.om_max * (b / 20.0 - 1))}, Nx[N], fk[N];
      net.forward(th, x, Nx); known.f(x, fk);
      double ft0 = x[1], ft1 = -g_true * sin((double)x[0]) - c_true * x[1];
      double d0 = fk[0] + Nx[0] - ft0, d1 = fk[1] + Nx[1] - ft1;
      num += d0 * d0 + d1 * d1; den += ft0 * ft0 + ft1 * ft1;
      if (seen[a][b]) {
        numv += d0 * d0 + d1 * d1; denv += ft0 * ft0 + ft1 * ft1; nv++;
        cn += Nx[1] * (double)x[1]; cd += (double)x[1] * x[1];
      }
    }
    ev.err_all = (real)sqrt(num / den); ev.err_visited = (real)sqrt(numv / (denv > 0 ? denv : 1));
    ev.c_hat = (real)(cd > 0 ? -cn / cd : 0); ev.visited = nv;
    return ev;
  }

  // Integrate the learnt field and the known physics alone for `seconds` from (th0, 0)
  // with RK4 and compare with the true pendulum: RMS state error / RMS true state.
  void rollout(const real* th, double th0, double seconds, double& err_learnt, double& err_known,
               double c_true = 0.40, double g_true = 9.81) {
    double dt = 0.001, xt[2] = {th0, 0}, xl[2] = {th0, 0}, xk[2] = {th0, 0};
    double el = 0, ek = 0, nt = 0;
    auto learnt = [&](const double* x, double* d) {
      real xr[N] = {(real)x[0], (real)x[1]}, Nx[N], fk[N];
      net.forward(th, xr, Nx); known.f(xr, fk); d[0] = fk[0] + Nx[0]; d[1] = fk[1] + Nx[1];
    };
    auto known_only = [&](const double* x, double* d) {
      real xr[N] = {(real)x[0], (real)x[1]}, fk[N]; known.f(xr, fk); d[0] = fk[0]; d[1] = fk[1];
    };
    auto truth = [&](const double* x, double* d) { d[0] = x[1]; d[1] = -g_true * sin(x[0]) - c_true * x[1]; };
    auto rk4 = [&](auto fn, double* x) {
      double k1[2], k2[2], k3[2], k4[2], t[2];
      fn(x, k1); for (int i = 0; i < 2; i++) t[i] = x[i] + 0.5 * dt * k1[i];
      fn(t, k2); for (int i = 0; i < 2; i++) t[i] = x[i] + 0.5 * dt * k2[i];
      fn(t, k3); for (int i = 0; i < 2; i++) t[i] = x[i] + dt * k3[i];
      fn(t, k4); for (int i = 0; i < 2; i++) x[i] += dt / 6 * (k1[i] + 2 * k2[i] + 2 * k3[i] + k4[i]);
    };
    int steps = (int)(seconds / dt);
    for (int s = 0; s < steps; s++) {
      rk4(truth, xt); rk4(learnt, xl); rk4(known_only, xk);
      for (int i = 0; i < 2; i++) {
        el += (xl[i] - xt[i]) * (xl[i] - xt[i]); ek += (xk[i] - xt[i]) * (xk[i] - xt[i]); nt += xt[i] * xt[i];
      }
    }
    err_learnt = sqrt(el / nt); err_known = sqrt(ek / nt);
  }
};

}  // namespace tude
