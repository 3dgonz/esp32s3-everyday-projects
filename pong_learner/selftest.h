// selftest.h - same arithmetic on the board and on a computer, no random numbers.
// Fixed weights, synthetic frames, fixed actions and rewards; prints Q-values and
// a weight checksum so the two can be compared. Define SELFTEST_PRINTF first.
#pragma once
#include "stream_q_paper.h"

inline void run_selftest() {
  StreamQPaper ag_(32, 32, 2, 3, 1000);
  ag_.build();
  ag_.set_test_weights();
  static float f[32 * 32];
  auto frame = [&](int t) { for (int i = 0; i < 32 * 32; ++i) f[i] = 0.5f + 0.5f * std::sin(0.1f * i + 0.3f * t); };
  frame(0);
  ag_.begin_episode(f);
  ag::Matrix S = ag_.state().clone();
  for (int t = 1; t <= 300; ++t) {
    frame(t);
    ag_.push_frame(f);
    ag::Matrix S2 = ag_.state().clone();
    float r = ag_.scale_reward((t % 7 == 0) ? 1.0f : ((t % 11 == 0) ? -1.0f : 0.0f));
    float qn[3];
    ag_.q_values(S2, qn);
    float d = ag_.learn(S, t % 3, r, qn, false, (t % 13 == 0));
    if (t == 1 || t == 2 || t == 5 || t == 10 || t == 100)
      SELFTEST_PRINTF("SELFTEST t=%d delta=%.6f q=[%.6f %.6f %.6f] wsum=%.6f\n", t, d, qn[0], qn[1], qn[2], ag_.weight_sum());
    S = S2;
  }
}
