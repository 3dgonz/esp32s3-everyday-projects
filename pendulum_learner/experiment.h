// experiment.h - the paper's single-pendulum run (Algorithm 1), shared by the
// ESP32-S3 sketch and the desktop build. A simulated pendulum stands in for the
// sensor: 1 kHz samples of angle and angular speed with Gaussian noise.
#pragma once
#include <stdarg.h>
#include "jet_matching.h"

namespace tude {

typedef void (*LogFn)(const char* fmt, ...);
typedef uint64_t (*ClockFn)();   // microseconds

struct Result {
  Learner::Eval ev;
  double roll_learnt, roll_known;
  uint32_t windows, rejected, offered;
  int m, updates;
  float sigma_rel, omega_c, snr2, lambda2;
  double us_per_update, us_per_tick;
};

// noise: relative sensor noise (0.01 = 1 %), as a fraction of each channel's RMS.
inline Result run_experiment(Learner& L, const Config& cfg, uint64_t seed, double noise,
                             double data_seconds, LogFn log, ClockFn now_us, int report_every = 1000) {
  L.begin(cfg, seed);
  Rng noise_rng(seed + 1000), kick_rng(seed + 2000);
  Pendulum p; p.kick_seconds = p.next_kick = cfg.kick_seconds;
  // Sensor noise scale: RMS of each true channel over a 20 s noise-free pre-roll
  // of an identical pendulum (this belongs to the simulated sensor, not the learner).
  double rms[2] = {0, 0};
  {
    Pendulum q; q.kick_seconds = q.next_kick = cfg.kick_seconds; Rng r(seed + 2000); long n = 0;
    for (long k = 0; k < (long)(20 * cfg.fs); k++) { q.step(1.0 / cfg.fs, r); rms[0] += q.th * q.th; rms[1] += q.om * q.om; n++; }
    rms[0] = sqrt(rms[0] / n); rms[1] = sqrt(rms[1] / n);
  }
  long total_ticks = (long)((cfg.cal_seconds + data_seconds) * cfg.fs);
  uint64_t t_tick = 0, t_train = 0; long n_tick = 0; int n_train_timed = 0;
  int last_report = 0;
  auto report = [&]() {
    Learner::Eval e = L.evaluate(L.theta_ema);
    log("UPD %5d  loss %.5f  field_err %.4f (visited %.4f)  c_hat %.3f\n", L.updates, (double)L.last_loss,
        (double)e.err_all, (double)e.err_visited, (double)e.c_hat);
  };
  for (long k = 0; k < total_ticks; k++) {
    double before = p.next_kick;
    p.step(1.0 / cfg.fs, kick_rng);
    if (p.next_kick != before) L.disturbance();
    real y[2] = {(real)(p.th + noise * rms[0] * noise_rng.gauss()), (real)(p.om + noise * rms[1] * noise_rng.gauss())};
    bool was_cal = L.calibrated;
    uint64_t t0 = now_us();
    bool trained = L.push(y);
    uint64_t dt = now_us() - t0;
    if (trained) { t_train += dt; n_train_timed++; } else { t_tick += dt; n_tick++; }
    if (!was_cal && L.calibrated)
      log("CAL sigma_rel %.4f  omega_c %.3f rad/s  m %d  SNR2 %.2f  lambda2 %.2f  x_rms %.3f %.3f  s1 %.3f %.3f  s2 %.3f %.3f  sigma %.5f %.5f  cal_n %lu\n",
          (double)L.sigma_rel, (double)L.omega_c, L.m, (double)L.snr2, (double)L.lambda2,
          (double)L.xrms[0], (double)L.xrms[1], (double)L.s1[0], (double)L.s1[1], (double)L.s2[0], (double)L.s2[1], (double)L.sigma[0], (double)L.sigma[1], (unsigned long)L.cal_n);
    if (trained && L.updates - last_report >= report_every) { last_report = L.updates; report(); }
  }
  log("STREAM done: %lu windows, %lu rejected by the gate (%.1f%%), %lu skipped after pushes, %lu kept, %d updates while streaming\n",
      (unsigned long)L.windows, (unsigned long)L.rejected, 100.0 * L.rejected / (L.windows ? L.windows : 1),
      (unsigned long)L.held, (unsigned long)L.offered, L.updates);
  while (L.updates < cfg.total_updates) {   // Algorithm 1 line 19
    uint64_t t0 = now_us();
    L.train_step();
    t_train += now_us() - t0; n_train_timed++;
    if (L.updates - last_report >= report_every) { last_report = L.updates; report(); }
  }
  Result r;
  r.ev = L.evaluate(L.theta_ema);
  L.rollout(L.theta_ema, 1.2, 8.0, r.roll_learnt, r.roll_known);
  r.windows = L.windows; r.rejected = L.rejected; r.offered = L.offered; r.m = L.m; r.updates = L.updates;
  r.sigma_rel = L.sigma_rel; r.omega_c = L.omega_c; r.snr2 = L.snr2; r.lambda2 = L.lambda2;
  r.us_per_update = n_train_timed ? (double)t_train / n_train_timed : 0;
  r.us_per_tick = n_tick ? (double)t_tick / n_tick : 0;
  log("RESULT field_err %.4f  visited %.4f (%d of 1681 grid points)  c_hat %.3f (should be %.3f)  "
      "rollout_8s learnt %.4f known-only %.4f  m %d  us/update %.0f  us/tick %.1f\n",
      (double)r.ev.err_all, (double)r.ev.err_visited, r.ev.visited, (double)r.ev.c_hat, cfg.ude_case == 'B' ? 0.0 : 0.4, r.roll_learnt, r.roll_known,
      r.m, r.us_per_update, r.us_per_tick);
  return r;
}

}  // namespace tude
