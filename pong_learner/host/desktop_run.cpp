// Desktop build of the same training loop, for extra seeds and for checking
// the board's results. Usage: desktop_run <seed> <steps> [random]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static uint64_t now_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
#define TRAINER_MICROS() now_us()
#include "../trainer.h"
#define SELFTEST_PRINTF(...) printf(__VA_ARGS__)
#include "../selftest.h"

int main(int argc, char** argv) {
  uint32_t seed = argc > 1 ? atoi(argv[1]) : 1;
  long steps = argc > 2 ? atol(argv[2]) : 500000;
  bool random_agent = argc > 3 && !strcmp(argv[3], "random");
  if (argc > 1 && !strcmp(argv[1], "selftest")) { run_selftest(); return 0; }
  if (random_agent) {   // uniform random paddle, to calibrate the opponent
    PaperPong env(seed * 7919u + 13u);
    std::mt19937 g(seed);
    std::uniform_int_distribution<int> d(0, 2);
    long t = 0; int ep = 0;
    while (t < steps) {
      bool done; env.step(d(g), done); t++;
      if (done) { printf("EP %ld %d %d\n", t, env.player_score, env.opp_score); env.reset(); ep++; }
    }
    return 0;
  }
  Trainer tr(seed, steps);
  // ablation switches from the environment, e.g. ABLATE=obs_norm
  if (const char* a = getenv("ABLATE")) {
    std::string w(a);
    if (w == "obs_norm") tr.agent.ab.obs_norm = false;
    else if (w == "reward_scale") tr.agent.ab.reward_scale = false;
    else if (w == "sparse_init") tr.agent.ab.sparse_init = false;
    else if (w == "layer_norm") tr.agent.ab.layer_norm = false;
    else if (w == "traces") tr.agent.ab.traces = false;
    else if (w == "obgd") tr.agent.ab.obgd = true;
    else { fprintf(stderr, "unknown ABLATE=%s\n", a); return 1; }
    printf("# ablation %s\n", a);
  }
  tr.begin();
  printf("# params %zu zero_frac", tr.agent.n_params);
  for (float f : tr.agent.zero_frac) printf(" %.4f", f);
  printf("\n");
  EpisodeLog e;
  uint64_t t0 = now_us();
  while (tr.t < steps) {
    if (tr.step(&e)) { printf("EP %d %d %d\n", e.end_step, e.scored, e.conceded); fflush(stdout); }
    if (tr.t % 50000 == 0) {
      fprintf(stderr, "seed %u step %ld eps %.3f episodes %d wins %d  %.0f us/step (env %.0f act %.0f learn %.0f)\n", seed, tr.t,
              tr.epsilon(), tr.episodes, tr.wins, (double)(now_us() - t0) / tr.t,
              (double)tr.us_env / tr.timed_steps, (double)tr.us_act / tr.timed_steps, (double)tr.us_learn / tr.timed_steps);
    }
  }
  printf("# done steps %ld episodes %d wins %d seconds %.1f\n", tr.t, tr.episodes, tr.wins, (now_us() - t0) / 1e6);
}
