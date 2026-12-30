// Desktop build of the same learner.
//   clang++ -O2 -std=c++17 -o desktop_run desktop_run.cpp
//   ./desktop_run <seed> <noise %> [case A|B|C] [updates] [reservoir is fixed at build]
//   ./desktop_run gradcheck          (build with -DTUDE_REAL=double)
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include "../experiment.h"

using namespace tude;

static void logf_(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); fflush(stdout); }
static uint64_t now_us() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

static Learner L;

// Batch loss with the same definitions as Learner::l_sample, for finite differences.
static double batch_loss(const real* th, const Sample* s, int n) {
  double tot = 0;
  for (int b = 0; b < n; b++) {
    real Nx[N], fk[N], F[N], JK[N][N], JN[N][N];
    L.net.forward(th, s[b].x, Nx);
    L.known.f(s[b].x, fk); L.known.jac(s[b].x, JK);
    for (int k = 0; k < N; k++) F[k] = fk[k] + Nx[k];
    for (int i = 0; i < N; i++) {
      real e[N] = {(real)(i == 0), (real)(i == 1)}, col[N];
      L.net.jvp(th, e, col);
      for (int k = 0; k < N; k++) JN[k][i] = col[k];
    }
    for (int k = 0; k < N; k++) {
      double r1 = (s[b].xd[k] - F[k]) / L.s1[k];
      double G = 0; for (int j = 0; j < N; j++) G += (JK[k][j] + JN[k][j]) * F[j];
      double r2 = (s[b].xdd[k] - G) / L.s2[k];
      tot += L.cfg.lambda1 * r1 * r1 + L.lambda2 * r2 * r2;
    }
  }
  return tot / n;
}

static int gradcheck() {
  if (sizeof(real) != sizeof(double)) { printf("build with -DTUDE_REAL=double\n"); return 2; }
  int worst_case_fail = 0;
  for (int trial = 0; trial < 32; trial++) {
    Config cfg; cfg.ude_case = "ABC"[trial % 3];
    L.begin(cfg, 100 + trial);
    Rng r(500 + trial);
    for (int i = 0; i < P; i++) L.theta[i] += (real)(0.3 * r.gauss());
    for (int i = 0; i < N; i++) {
      L.xrms[i] = (real)(0.5 + r.uni()); L.s1[i] = (real)(0.5 + 2 * r.uni()); L.s2[i] = (real)(1 + 5 * r.uni());
      L.net.sin_[i] = L.xrms[i]; L.net.sout[i] = L.s1[i];
    }
    L.lambda2 = (trial % 4 == 3) ? 0 : (real)(0.05 + 0.5 * r.uni());
    Sample s[8];
    for (auto& q : s) for (int k = 0; k < N; k++) { q.x[k] = (real)(1.5 * r.gauss()); q.xd[k] = (real)(2 * r.gauss()); q.xdd[k] = (real)(5 * r.gauss()); }
    memset(L.grad, 0, sizeof L.grad);
    real l1 = 0, l2 = 0;
    for (auto& q : s) L.l_sample(q, l1, l2);
    double maxrel = 0, maxdiff = 0, maxg = 0;
    for (int i = 0; i < P; i++) {
      real keep = L.theta[i], h = (real)1e-6;
      L.theta[i] = keep + h; double up = batch_loss(L.theta, s, 8);
      L.theta[i] = keep - h; double dn = batch_loss(L.theta, s, 8);
      L.theta[i] = keep;
      double fd = (up - dn) / (2 * h), an = L.grad[i] / 8.0;
      if (fabs(fd - an) > maxdiff) maxdiff = fabs(fd - an);
      if (fabs(an) > maxg) maxg = fabs(an);
    }
    maxrel = maxdiff / maxg;   // largest error relative to the largest gradient entry
    bool ok = maxrel < 1e-6;
    if (!ok) worst_case_fail++;
    printf("gradcheck %2d case %c lambda2 %.3f  max |fd - analytic| / max |analytic| %.2e  %s\n", trial, cfg.ude_case,
           (double)L.lambda2, maxrel, ok ? "ok" : "FAIL");
  }
  printf("gradcheck: %d of 32 failed\n", worst_case_fail);
  return worst_case_fail ? 1 : 0;
}

int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "gradcheck")) return gradcheck();
  uint64_t seed = argc > 1 ? strtoull(argv[1], 0, 10) : 1;
  double noise = argc > 2 ? atof(argv[2]) / 100.0 : 0.01;
  Config cfg;
  if (argc > 3) cfg.ude_case = argv[3][0];
  if (argc > 4) cfg.total_updates = atoi(argv[4]);
  if (getenv("NOFLAG")) cfg.push_flag = false;
  if (getenv("KICK")) cfg.kick_seconds = atof(getenv("KICK"));
  printf("seed %llu noise %.2f%% case %c updates %d reservoir %d real %s\n", (unsigned long long)seed, noise * 100,
         cfg.ude_case, cfg.total_updates, B, sizeof(real) == 4 ? "float" : "double");
  run_experiment(L, cfg, seed, noise, 60.0, logf_, now_us, 2000);
  return 0;
}
