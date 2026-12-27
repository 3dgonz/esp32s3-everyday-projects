// ridge_rls.h - per-sensor Ridge regression + Recursive Least Squares forecaster.
// Method: Purini, Narwadkar & Gangadharan (2026), "From GPU to Microcontroller:
// Online Ridge Regression for Edge-Deployable Traffic Prediction", arXiv:2606.17613.
// This is our own float32 implementation written from the paper's description.
// No heap: all state lives in one RrModel struct (about 36 KB for the lean set).
//
// Features for horizon h at time t (x = the series, one value per step):
//   recent: x[t-j],            j = 0..RR_RECENT-1
//   daily : x[t+h-DAY-j],      j = 0..RR_DAILY-1   (same time of day as the target)
//   weekly: x[t+h-WEEK-j],     j = 0..RR_WEEKLY-1  (same time of week as the target)
// plus a constant 1 for the bias. Target: x[t+h].
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef RR_RECENT
#define RR_RECENT 12
#endif
#ifndef RR_DAILY
#define RR_DAILY 1  // 1 = paper's lean embedded set (d=25); 12 = full set (d=36)
#endif
#ifndef RR_WEEKLY
#define RR_WEEKLY 12
#endif
#ifndef RR_H
#define RR_H 12  // forecast horizons: 1..12 steps ahead
#endif

#ifndef RR_PTRACE_MAX
// Cap on trace(P) per horizon. With forgetting, directions the data never excites grow by
// 1/lambda every step ("covariance windup"). On very regular series P's trace grows without
// limit, and float32 gives out somewhere around 1e7. Above the cap a step skips forgetting.
// Ordinary series stay far below it (traces of about 1-100), so they are unaffected.
#define RR_PTRACE_MAX 1000.0f
#endif

#define RR_D (RR_RECENT + RR_DAILY + RR_WEEKLY)
#define RR_D1 (RR_D + 1)

typedef struct {
  int day, week;      // period lengths in steps (288 and 2016 for 5-minute data)
  float alpha;        // ridge penalty (paper: 1.0)
  float lambda;       // RLS forgetting factor (paper: 0.998-0.9995)
  float mu[RR_H][RR_D], sd[RR_H][RR_D];  // feature standardisation
  float my[RR_H], sy[RR_H];              // target standardisation
  float w[RR_H][RR_D1];                  // weights (+bias)
  float P[RR_H][RR_D1][RR_D1];           // inverse covariance for RLS
} RrModel;

// Earliest t for which every feature exists for every horizon.
static inline int rr_first_t(const RrModel *m) {
  int a = RR_RECENT - 1;
  int b = m->week + RR_WEEKLY - 1 - 1;  // t + h - week - j >= 0 with h >= 1
  int c = m->day + RR_DAILY - 1 - 1;
  int r = a > b ? a : b;
  return r > c ? r : c;
}

// Raw (unstandardised) features. x is indexable at the offsets above.
static inline void rr_raw(const RrModel *m, const float *x, int t, int h, float *z) {
  int k = 0;
  for (int j = 0; j < RR_RECENT; j++) z[k++] = x[t - j];
  for (int j = 0; j < RR_DAILY; j++) z[k++] = x[t + h - m->day - j];
  for (int j = 0; j < RR_WEEKLY; j++) z[k++] = x[t + h - m->week - j];
}

// Standardised features with the bias term appended (hi = horizon index 0..H-1).
static inline void rr_feat(const RrModel *m, const float *x, int t, int hi, float *z) {
  rr_raw(m, x, t, hi + 1, z);
  for (int i = 0; i < RR_D; i++) z[i] = (z[i] - m->mu[hi][i]) / m->sd[hi][i];
  z[RR_D] = 1.0f;
}

// In-place Cholesky of the n x n matrix A (lower triangle used). Returns 0 on success.
static int rr_cholesky(float A[RR_D1][RR_D1], int n) {
  for (int j = 0; j < n; j++) {
    double s = A[j][j];
    for (int k = 0; k < j; k++) s -= (double)A[j][k] * A[j][k];
    if (s <= 0) return -1;
    float l = (float)sqrt(s);
    A[j][j] = l;
    for (int i = j + 1; i < n; i++) {
      double t = A[i][j];
      for (int k = 0; k < j; k++) t -= (double)A[i][k] * A[j][k];
      A[i][j] = (float)(t / l);
    }
  }
  return 0;
}

// Solve L L^T v = b in place (L from rr_cholesky).
static void rr_chol_solve(float L[RR_D1][RR_D1], int n, float *b) {
  for (int i = 0; i < n; i++) {
    double s = b[i];
    for (int k = 0; k < i; k++) s -= (double)L[i][k] * b[k];
    b[i] = (float)(s / L[i][i]);
  }
  for (int i = n - 1; i >= 0; i--) {
    double s = b[i];
    for (int k = i + 1; k < n; k++) s -= (double)L[k][i] * b[k];
    b[i] = (float)(s / L[i][i]);
  }
}

// Cold start: fit every horizon on samples whose target index is below t_end.
// Streams the data twice per horizon (statistics, then X^T X), so the training set is
// never stored as a matrix. The ESP32-S3 FPU is single precision only, so sums run in
// float over blocks of RR_BLOCK samples and each block is folded into double totals.
#ifndef RR_BLOCK
#define RR_BLOCK 256
#endif
typedef struct {            // scratch for rr_train (about 11 KB), caller provides it
  double acc[RR_D1][RR_D1];
  float blk[RR_D1][RR_D1];
  float G[RR_D1][RR_D1];
} RrScratch;

static int rr_train(RrModel *m, const float *x, int t_end, RrScratch *S) {
  int t0 = rr_first_t(m);
  float z[RR_D1];
  for (int hi = 0; hi < RR_H; hi++) {
    int h = hi + 1, n = 0;
    double s1[RR_D + 1] = {0}, s2[RR_D + 1] = {0};  // last slot: target
    float b1[RR_D + 1], b2[RR_D + 1];
    int cnt = 0;
    memset(b1, 0, sizeof(b1)); memset(b2, 0, sizeof(b2));
    for (int t = t0; t + h < t_end; t++, n++) {
      rr_raw(m, x, t, h, z);
      z[RR_D] = x[t + h];
      for (int i = 0; i <= RR_D; i++) { b1[i] += z[i]; b2[i] += z[i] * z[i]; }
      if (++cnt == RR_BLOCK || t + h + 1 >= t_end) {
        for (int i = 0; i <= RR_D; i++) { s1[i] += b1[i]; s2[i] += b2[i]; }
        memset(b1, 0, sizeof(b1)); memset(b2, 0, sizeof(b2));
        cnt = 0;
      }
    }
    if (n < RR_D1) return -1;
    for (int i = 0; i <= RR_D; i++) {
      double mu = s1[i] / n, var = s2[i] / n - mu * mu;
      float sd = (float)sqrt(var > 0 ? var : 0) + 1e-6f;
      if (i < RR_D) { m->mu[hi][i] = (float)mu; m->sd[hi][i] = sd; }
      else { m->my[hi] = (float)mu; m->sy[hi] = sd; }
    }

    // G = Z^T Z (lower triangle) and b = Z^T y, blocked the same way.
    double b[RR_D1] = {0};
    float bb[RR_D1] = {0};
    memset(S->acc, 0, sizeof(S->acc));
    memset(S->blk, 0, sizeof(S->blk));
    cnt = 0;
    for (int t = t0; t + h < t_end; t++) {
      rr_feat(m, x, t, hi, z);
      float y = (x[t + h] - m->my[hi]) / m->sy[hi];
      for (int i = 0; i < RR_D1; i++) {
        float zi = z[i];
        bb[i] += zi * y;
        float *row = S->blk[i];
        for (int j = 0; j <= i; j++) row[j] += zi * z[j];
      }
      if (++cnt == RR_BLOCK || t + h + 1 >= t_end) {
        for (int i = 0; i < RR_D1; i++) {
          b[i] += bb[i]; bb[i] = 0;
          for (int j = 0; j <= i; j++) { S->acc[i][j] += S->blk[i][j]; S->blk[i][j] = 0; }
        }
        cnt = 0;
      }
    }
    float (*G)[RR_D1] = S->G;
    for (int i = 0; i < RR_D1; i++)
      for (int j = 0; j <= i; j++) G[i][j] = G[j][i] = (float)S->acc[i][j] + (i == j ? m->alpha : 0.0f);
    if (rr_cholesky(G, RR_D1)) return -2;
    for (int i = 0; i < RR_D1; i++) m->w[hi][i] = (float)b[i];
    rr_chol_solve(G, RR_D1, m->w[hi]);
    // P0 = (Z^T Z + alpha I)^-1, one column at a time from the same factor.
    for (int c = 0; c < RR_D1; c++) {
      float e[RR_D1] = {0};
      e[c] = 1.0f;
      rr_chol_solve(G, RR_D1, e);
      for (int r = 0; r < RR_D1; r++) m->P[hi][r][c] = e[r];
    }
  }
  return 0;
}

// Forecast x[t+h] (hi = h-1) in original units.
static inline float rr_predict(const RrModel *m, const float *x, int t, int hi) {
  float z[RR_D1];
  rr_feat(m, x, t, hi, z);
  float s = 0;
  for (int i = 0; i < RR_D1; i++) s += m->w[hi][i] * z[i];
  return s * m->sy[hi] + m->my[hi];
}

// RLS update (Sherman-Morrison) with the sample made at time ts for horizon hi,
// whose target x[ts+h] has just been observed.
static void rr_update(RrModel *m, const float *x, int ts, int hi) {
  float z[RR_D1], Pz[RR_D1];
  rr_feat(m, x, ts, hi, z);
  float y = (x[ts + hi + 1] - m->my[hi]) / m->sy[hi];
  float (*P)[RR_D1] = m->P[hi];
  float den = m->lambda, e = y, tr = 0;
  for (int i = 0; i < RR_D1; i++) {
    float s = 0;
    for (int j = 0; j < RR_D1; j++) s += P[i][j] * z[j];
    Pz[i] = s;
    den += z[i] * s;
    e -= m->w[hi][i] * z[i];
    tr += P[i][i];
  }
  float inv = 1.0f / den, il = 1.0f / m->lambda;
  for (int i = 0; i < RR_D1; i++) tr -= Pz[i] * Pz[i] * inv;  // trace after the update
  if (tr * il > RR_PTRACE_MAX) il = 1.0f;  // anti-windup: no forgetting this step
  for (int i = 0; i < RR_D1; i++) m->w[hi][i] += Pz[i] * inv * e;  // k = Pz / den
  // P is symmetric, so z^T P = (P z)^T: P <- (P - k (Pz)^T) / lambda.
  // Compute one triangle and mirror it. Updating every element separately lets float32
  // rounding make P lopsided; with forgetting (lambda < 1) that error grows step by step
  // until P stops being positive definite and the forecasts blow up (we saw this on the
  // NZ grid data at lambda = 0.998). Mirroring keeps P symmetric and halves the work.
  for (int i = 0; i < RR_D1; i++) {
    float ki = Pz[i] * inv;
    for (int j = i; j < RR_D1; j++) P[i][j] = P[j][i] = (P[i][j] - ki * Pz[j]) * il;
  }
}
