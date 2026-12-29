// pong_env.h - Pong played on a 42x42 arena, observed as a 32x32 grayscale image.
//
// Set up as in Appendix E.5 of Elsayed, Vasan & Mahmood, "Streaming Deep
// Reinforcement Learning Finally Works" (arXiv:2410.14606v3):
//   * 42 x 42 arena, area-downsampled to 32 x 32 grayscale
//   * actions: 0 = no-op, 1 = up, 2 = down, each repeated for 4 frames
//   * reward +1 when the agent scores, -1 when it concedes; game to 21 points
//   * scripted opponent, "medium": moves towards the ball's height plus
//     zero-mean Gaussian noise of 15 pixels, 5-pixel dead zone, 0.7 x paddle
//     speed while the ball comes towards it and 0.4 x while it goes away.
//
// Ball and paddle physics are taken from PongEnv in TinyRL
// (https://github.com/mohmdelsayed/TinyRL, MIT licence, (c) Mohamed Elsayed).
// Differences from that file: Gaussian opponent noise as the paper describes
// (TinyRL's public pong.h uses +-0.3 px uniform noise), the 32x32 downsample,
// a fixed-seed generator, and no 10,000-frame truncation (the paper ends a
// game only at 21 points; we keep a 200,000-frame safety stop).
#pragma once
#include <stdint.h>
#include <math.h>
#include <random>

class PaperPong {
public:
  static constexpr int ARENA = 42;        // game is simulated on 42 x 42
  static constexpr int OBS = 32;          // observation is 32 x 32
  static constexpr int FRAME_SKIP = 4;
  static constexpr int MAX_SCORE = 21;
  static constexpr int SAFETY_FRAMES = 200000;

  static constexpr float PADDLE_H = 6.0f, PADDLE_W = 2.0f, BALL = 1.0f;
  static constexpr float PADDLE_SPEED = 1.0f;
  static constexpr float BALL_VX = 0.75f, BALL_VY = 0.6f;
  static constexpr float PLAYER_X = 1.0f;
  static constexpr float OPP_X = ARENA - 1.0f - PADDLE_W / 2;

  // opponent ("medium" in the paper)
  float opp_toward = 0.7f, opp_away = 0.4f, opp_deadzone = 5.0f, opp_noise = 15.0f;

  explicit PaperPong(uint32_t seed) : rng_(seed), u01_(0.0f, 1.0f), gauss_(0.0f, 1.0f) { reset(); }

  void reset() {
    player_y = opp_y = ARENA / 2.0f;
    player_score = opp_score = 0;
    frames = 0;
    serve();
  }

  // One agent step (4 frames). Returns reward; sets done when a side reaches 21.
  float step(int action, bool& done) {
    float r = 0;
    done = false;
    for (int i = 0; i < FRAME_SKIP; ++i) {
      r += frame(action);
      if (player_score >= MAX_SCORE || opp_score >= MAX_SCORE || frames >= SAFETY_FRAMES) { done = true; break; }
    }
    return r;
  }

  // 32 x 32 grayscale observation in [0, 1], row-major.
  void observe(float* out) const {
    static uint8_t img[ARENA * ARENA];
    for (int i = 0; i < ARENA * ARENA; ++i) img[i] = 0;
    rect(img, PLAYER_X, player_y, PADDLE_W / 2, PADDLE_H / 2);
    rect(img, OPP_X, opp_y, PADDLE_W / 2, PADDLE_H / 2);
    rect(img, ball_x, ball_y, BALL, BALL);
    // area-average downsample 42 -> 32 (each output pixel covers 1.3125 input
    // pixels each way); separable, with the overlap weights worked out once
    static Span span[OBS];
    static bool ready = false;
    if (!ready) { make_spans(span); ready = true; }
    static float rows[ARENA * OBS];   // static: keeps 5 KB off the 8 KB Arduino loop stack
    for (int iy = 0; iy < ARENA; ++iy)
      for (int ox = 0; ox < OBS; ++ox) {
        const Span& sp = span[ox];
        float a = 0;
        for (int k = 0; k < sp.n; ++k) a += sp.w[k] * img[iy * ARENA + sp.first + k];
        rows[iy * OBS + ox] = a;
      }
    const float norm = 1.0f / ((float)ARENA / OBS * (float)ARENA / OBS);
    for (int oy = 0; oy < OBS; ++oy) {
      const Span& sp = span[oy];
      for (int ox = 0; ox < OBS; ++ox) {
        float a = 0;
        for (int k = 0; k < sp.n; ++k) a += sp.w[k] * rows[(sp.first + k) * OBS + ox];
        out[oy * OBS + ox] = a * norm;
      }
    }
  }

  // Full-resolution 42 x 42 picture (for an OLED or the serial "show" command).
  void picture(uint8_t* img) const {
    for (int i = 0; i < ARENA * ARENA; ++i) img[i] = 0;
    rect(img, PLAYER_X, player_y, PADDLE_W / 2, PADDLE_H / 2);
    rect(img, OPP_X, opp_y, PADDLE_W / 2, PADDLE_H / 2);
    rect(img, ball_x, ball_y, BALL, BALL);
  }

  float player_y, opp_y, ball_x, ball_y, ball_vx, ball_vy;
  int player_score, opp_score, frames;

private:
  struct Span { int first, n; float w[3]; };
  static void make_spans(Span* sp) {
    const float s = (float)ARENA / OBS;
    for (int o = 0; o < OBS; ++o) {
      float a = o * s, b = a + s;
      sp[o].first = (int)a; sp[o].n = 0;
      for (int i = (int)a; i < ARENA && i < b; ++i) {
        float w = fminf(b, i + 1.0f) - fmaxf(a, (float)i);
        if (w > 0 && sp[o].n < 3) sp[o].w[sp[o].n++] = w;
      }
    }
  }
  std::mt19937 rng_;
  std::uniform_real_distribution<float> u01_;
  std::normal_distribution<float> gauss_;

  static void rect(uint8_t* img, float cx, float cy, float hw, float hh) {
    int x0 = (int)(cx - hw), x1 = (int)(cx + hw) + 1, y0 = (int)(cy - hh), y1 = (int)(cy + hh) + 1;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > ARENA) x1 = ARENA; if (y1 > ARENA) y1 = ARENA;
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) img[y * ARENA + x] = 1;
  }
  static float clampPaddle(float y) {
    const float lo = PADDLE_H / 2, hi = ARENA - PADDLE_H / 2;
    return y < lo ? lo : (y > hi ? hi : y);
  }
  void serve() {
    ball_x = ARENA / 2.0f; ball_y = ARENA / 2.0f;
    ball_vx = (u01_(rng_) < 0.5f) ? BALL_VX : -BALL_VX;
    ball_vy = BALL_VY * (u01_(rng_) * 3.0f - 1.5f);
  }
  float frame(int action) {
    frames++;
    if (action == 1) player_y -= PADDLE_SPEED; else if (action == 2) player_y += PADDLE_SPEED;
    player_y = clampPaddle(player_y);

    float target = ball_y + gauss_(rng_) * opp_noise;
    float mult = (ball_vx > 0) ? opp_toward : opp_away;
    if (opp_y < target - opp_deadzone) opp_y += PADDLE_SPEED * mult;
    else if (opp_y > target + opp_deadzone) opp_y -= PADDLE_SPEED * mult;
    opp_y = clampPaddle(opp_y);

    ball_x += ball_vx; ball_y += ball_vy;
    if (ball_y <= BALL || ball_y >= ARENA - BALL) {
      ball_vy = -ball_vy;
      ball_y = ball_y < BALL ? BALL : (ball_y > ARENA - BALL ? ARENA - BALL : ball_y);
    }
    if (ball_x <= PLAYER_X + PADDLE_W / 2 + BALL && ball_x >= PLAYER_X - PADDLE_W / 2 &&
        fabsf(ball_y - player_y) <= PADDLE_H / 2) {
      ball_vx = fabsf(ball_vx); ball_x = PLAYER_X + PADDLE_W / 2 + BALL;
      ball_vy += (ball_y - player_y) / (PADDLE_H / 2) * 1.5f;
    }
    if (ball_x >= OPP_X - PADDLE_W / 2 - BALL && ball_x <= OPP_X + PADDLE_W / 2 &&
        fabsf(ball_y - opp_y) <= PADDLE_H / 2) {
      ball_vx = -fabsf(ball_vx); ball_x = OPP_X - PADDLE_W / 2 - BALL;
      ball_vy += (ball_y - opp_y) / (PADDLE_H / 2) * 1.5f;
    }
    if (ball_x < 0) { opp_score++; serve(); return -1.0f; }
    if (ball_x > ARENA) { player_score++; serve(); return 1.0f; }
    return 0.0f;
  }
};
