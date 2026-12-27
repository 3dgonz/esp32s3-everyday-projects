// rr_eval.h - replay a stored series through the forecaster exactly as a live device
// would see it: train on the first 60 %, then step through the rest one reading at a
// time. At each step every horizon first learns from the reading that just arrived
// (RLS update), then forecasts the next 1..12 steps. Errors are scored on the last 20 %.
#pragma once
#include "ridge_rls.h"

#ifndef RR_NOW_US
#include <time.h>
static inline int64_t rr_now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
#define RR_NOW_US() rr_now_us()
#endif

typedef struct {
  double abs_sum, sq_sum, ape_sum, pred_sum;
  long n, n_ape;
} RrScore;

typedef struct {
  int train_rc;
  int64_t train_us;         // cold-start fit, all horizons
  int64_t step_us_total;    // all update+predict cycles
  int64_t step_us_max;
  long steps;
  RrScore val, test;
  float first_test_pred[RR_H];  // forecasts made at the first test step (for cross-checks)
} RrReport;

static void rr_score(RrScore *s, float pred, float truth) {
  double e = (double)pred - truth;
  s->abs_sum += e < 0 ? -e : e;
  s->sq_sum += e * e;
  s->pred_sum += pred;
  s->n++;
  if (truth > 5.0f) { s->ape_sum += (e < 0 ? -e : e) / truth; s->n_ape++; }
}

static void rr_run(RrModel *m, RrScratch *S, const float *x, int T, RrReport *r) {
  memset(r, 0, sizeof(*r));
  int n_tr = (int)(T * 0.6), n_va = (int)(T * 0.8);
  int64_t t0 = RR_NOW_US();
  r->train_rc = rr_train(m, x, n_tr, S);
  r->train_us = RR_NOW_US() - t0;
  if (r->train_rc) return;
  for (int t = n_tr - RR_H; t < T - 1; t++) {
    int64_t a = RR_NOW_US();
    for (int hi = 0; hi < RR_H; hi++) {
      int h = hi + 1, start = n_tr - h;
      if (t < start) continue;
      if (m->lambda > 0 && t - h >= start) rr_update(m, x, t - h, hi);  // target x[t] just arrived
      if (t + h < T) {
        float p = rr_predict(m, x, t, hi);
        if (t + h >= n_va) rr_score(&r->test, p, x[t + h]);
        else if (t + h >= n_tr) rr_score(&r->val, p, x[t + h]);
        if (t == n_va - 1) r->first_test_pred[hi] = p;
      }
    }
    int64_t d = RR_NOW_US() - a;
    if (t >= n_tr - 1) {  // full 12-horizon cycles only
      r->step_us_total += d;
      if (d > r->step_us_max) r->step_us_max = d;
      r->steps++;
    }
  }
}

static inline double rr_mae(const RrScore *s) { return s->abs_sum / s->n; }
static inline double rr_rmse(const RrScore *s) { return sqrt(s->sq_sum / s->n); }
static inline double rr_mape(const RrScore *s) { return 100.0 * s->ape_sum / s->n_ape; }
