// trainer.h - the Stream-Q / Pong training loop, shared by the board sketch
// and the desktop build in host/. Define TRAINER_MICROS() before including.
#pragma once
#include "pong_env.h"
#include "stream_q_paper.h"

struct EpisodeLog { int32_t end_step; uint8_t scored, conceded; };

class Trainer {
public:
  static constexpr int OBS = PaperPong::OBS;
  long t = 0;                    // agent steps so far
  int episodes = 0, wins = 0;
  int last_reward = 0;           // +1 / -1 on the step a point was scored / conceded
  // time spent, microseconds, since the last reset_timers()
  uint64_t us_env = 0, us_act = 0, us_learn = 0; long timed_steps = 0;

  Trainer(uint32_t seed, long budget) : env(seed * 7919u + 13u), agent(OBS, OBS, 2, 3, budget), S_({1, 2, OBS, OBS}) {
    ag::manual_seed(seed);
  }

  void begin() {
    agent.build();
    start_episode();
  }

  // One agent step. Returns true when a game (episode) has just finished.
  bool step(EpisodeLog* finished) {
    uint64_t t0 = TRAINER_MICROS();
    bool done;
    float r = env.step(A_, done);
    env.observe(obs_);
    agent.push_frame(obs_);
    const ag::Matrix& S2 = agent.state();
    uint64_t t1 = TRAINER_MICROS();
    t++;
    float rs = agent.scale_reward(r);
    float eps = agent.epsilon(t);
    float qn[3]; bool cut = false; int A2 = 0;
    agent.q_values(S2, qn);
    if (!done) A2 = agent.egreedy(qn, eps, cut);
    uint64_t t2 = TRAINER_MICROS();
    agent.learn(S_, A_, rs, qn, done, cut);
    uint64_t t3 = TRAINER_MICROS();
    us_env += t1 - t0; us_act += t2 - t1; us_learn += t3 - t2; timed_steps++;
    last_reward = (int)r;
    if (done) {
      episodes++;
      bool won = env.player_score > env.opp_score;
      if (won) wins++;
      if (finished) { finished->end_step = (int32_t)t; finished->scored = env.player_score; finished->conceded = env.opp_score; }
      start_episode();
      return true;
    }
    S_ = S2.clone();
    A_ = A2;
    return false;
  }

  void reset_timers() { us_env = us_act = us_learn = 0; timed_steps = 0; }
  float epsilon() const { return agent.epsilon(t); }

  PaperPong env;
  StreamQPaper agent;

private:
  float obs_[OBS * OBS];
  ag::Matrix S_;
  int A_ = 0;

  void start_episode() {
    env.reset();
    env.observe(obs_);
    agent.begin_episode(obs_);
    S_ = agent.state().clone();
    float q[3]; bool ng;
    agent.q_values(S_, q);
    A_ = agent.egreedy(q, agent.epsilon(t), ng);
  }
};
