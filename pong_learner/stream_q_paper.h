// stream_q_paper.h - Stream-Q with the StreamingOptimizer, written from
// Algorithms 1, 3, 8, 9, 10 and 11 of Elsayed, Vasan & Mahmood, "Streaming
// Deep Reinforcement Learning Finally Works" (arXiv:2410.14606v3), using the
// tensors, layers and reverse-mode autodiff of TinyRL
// (https://github.com/mohmdelsayed/TinyRL, MIT licence).
//
// What it does each step: learn from that one transition and throw it away.
// No replay buffer, no target network, no batches.
#pragma once
#include <vector>
#include <cmath>
#include <algorithm>
#include "src/tinyrl/matrix.h"
#include "src/tinyrl/autograd.h"
#include "src/tinyrl/module.h"

// Algorithm 11: Welford running mean and (unbiased) variance, element-wise.
struct TrackMeanVar {
  std::vector<float> mu, p;
  double n = 0;
  explicit TrackMeanVar(int size = 1) : mu(size, 0.0f), p(size, 0.0f) {}
  void update(const float* x) {
    n += 1;
    for (size_t i = 0; i < mu.size(); ++i) {
      float d = x[i] - mu[i];
      float m2 = mu[i] + d / (float)n;
      p[i] += d * (x[i] - m2);
      mu[i] = m2;
    }
  }
  float var(size_t i) const { return n >= 2 ? p[i] / (float)(n - 1) : 1.0f; }
};

// Algorithm 8 (SparseInit): share a budget of (1 - s) * total weights across
// layers in proportion to phi = Cin + Cout + kh + kw (conv) or fan_in + fan_out
// (linear). Returns, per layer, the fraction of each row to zero.
struct LayerShape { int n_weights, row_len; float phi; };
inline std::vector<float> sparse_init_fractions(const std::vector<LayerShape>& L, float s) {
  double total = 0; for (auto& l : L) total += l.n_weights;
  double B = (1.0 - s) * total;
  std::vector<bool> inD(L.size(), false);
  double eps = 0;
  for (;;) {
    double used = 0, phis = 0;
    for (size_t i = 0; i < L.size(); ++i) { if (inD[i]) used += L[i].n_weights; else phis += L[i].phi; }
    eps = phis > 0 ? (B - used) / phis : 0;
    bool grew = false;
    for (size_t i = 0; i < L.size(); ++i)
      if (!inD[i] && eps * L[i].phi >= L[i].n_weights) { inD[i] = true; grew = true; }
    if (!grew) break;
  }
  std::vector<float> zero_frac;
  for (size_t i = 0; i < L.size(); ++i) {
    double d = inD[i] ? 1.0 : std::min(1.0, eps * L[i].phi / L[i].n_weights);
    zero_frac.push_back((float)(1.0 - d));   // TinyRL zeroes ceil(frac * row_len) per row
  }
  return zero_frac;
}

// Switches for the desktop ablations in host/. The board uses the defaults.
struct Ablation {
  bool obs_norm = true, reward_scale = true, sparse_init = true, layer_norm = true, traces = true;
  bool obgd = false;            // use the earlier version's optimizer (ObGD, alpha 1, kappa 2) instead
};

class StreamQPaper {
public:
  Ablation ab;
  // Prescribed configuration from the paper (Appendix E.5)
  float alpha = 3e-4f, beta = 0.99995f, gamma = 0.99f, lambda = 0.8f;
  float eps_start = 1.0f, eps_end = 0.01f, explore_frac = 0.5f, small = 1e-8f;
  long budget;

  StreamQPaper(int obs_h, int obs_w, int stack, int n_actions, long budget_steps)
      : budget(budget_steps), H_(obs_h), W_(obs_w), C_(stack), A_(n_actions),
        obs_stats_(obs_h * obs_w), ret_stats_(1),
        frames_(stack * obs_h * obs_w, 0.0f), x_({1, stack, obs_h, obs_w}) {}

  // Network from Appendix E.5: conv 8/16/16 (k 5/3/3, stride 3/2/2), FC 32, 3 outputs,
  // LayerNorm + LeakyReLU after every hidden layer. 4,539 parameters on a 2x32x32 input.
  void build() {
    std::vector<LayerShape> L = {
      {C_ * 8 * 25, C_ * 25, (float)(C_ + 8 + 5 + 5)},
      {8 * 16 * 9, 8 * 9, (float)(8 + 16 + 3 + 3)},
      {16 * 16 * 9, 16 * 9, (float)(16 + 16 + 3 + 3)},
      {16 * 32, 16, (float)(16 + 32)},
      {32 * A_, 32, (float)(32 + A_)},
    };
    zero_frac = sparse_init_fractions(L, 0.95f);
    if (!ab.sparse_init) for (auto& f : zero_frac) f = 0.0f;   // dense LeCun-uniform start
    auto norm = [&]() { if (ab.layer_norm) net.add(nn::LayerNorm()); };
    net.add(nn::Conv2D(C_, 8, 5, 3, 0, zero_frac[0])); norm(); net.add(nn::LeakyReLU());
    net.add(nn::Conv2D(8, 16, 3, 2, 0, zero_frac[1])); norm(); net.add(nn::LeakyReLU());
    net.add(nn::Conv2D(16, 16, 3, 2, 0, zero_frac[2])); norm(); net.add(nn::LeakyReLU());
    net.add(nn::Flatten());
    net.add(nn::Linear(16, 32, zero_frac[3])); norm(); net.add(nn::LeakyReLU());
    net.add(nn::Linear(32, A_, zero_frac[4]));
    n_params = 0;
    for (auto& layer : net.layers())
      if (layer->has_parameters())
        for (auto* p : layer->get_parameters()) {
          params_.push_back(p);
          z_.push_back(ag::Matrix::Zeros(p->shape()));
          v_.push_back(ag::Matrix::Zeros(p->shape()));
          n_params += p->value().size();
        }
  }

  // ---- observation handling (Algorithm 9, statistics per pixel, shared by the stacked frames)
  void begin_episode(const float* first_frame) {
    std::fill(frames_.begin(), frames_.end(), 0.0f);
    for (auto& z : z_) z.zero();
    U_ = 0;
    push_frame(first_frame);
  }
  void push_frame(const float* f) {
    const int n = H_ * W_;
    obs_stats_.update(f);
    std::move(frames_.begin() + n, frames_.end(), frames_.begin());   // oldest frame out
    float* dst = &frames_[(C_ - 1) * n];
    if (!ab.obs_norm) { for (int i = 0; i < n; ++i) dst[i] = f[i]; return; }
    for (int i = 0; i < n; ++i) dst[i] = (f[i] - obs_stats_.mu[i]) / std::sqrt(obs_stats_.var(i) + small);
  }
  const ag::Matrix& state() { std::copy(frames_.begin(), frames_.end(), x_.data()); return x_; }

  // ---- Algorithm 10: divide the reward by the running std of the discounted reward trace
  float scale_reward(float r) {
    U_ = gamma * U_ + r;
    ret_stats_.update(&U_);
    if (!ab.reward_scale) return r;
    return r / std::sqrt(ret_stats_.var(0) + small);
  }

  float epsilon(long t) const {
    float e = eps_start + (eps_end - eps_start) * (float)t / (explore_frac * (float)budget);
    return std::max(e, eps_end);
  }

  // Q-values of a state (values only).
  void q_values(const ag::Matrix& s, float* q) {
    ag::Tensor out = net.forward(ag::Tensor(s, false));
    for (int a = 0; a < A_; ++a) q[a] = out.value()[a];
  }
  int argmax(const float* q) const { int b = 0; for (int a = 1; a < A_; ++a) if (q[a] > q[b]) b = a; return b; }
  int egreedy(const float* q, float eps, bool& nongreedy) {
    int g = argmax(q);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    auto& gen = ag::get_default_generator();
    if (u(gen) < eps) {
      std::uniform_int_distribution<int> d(0, A_ - 1);
      int a = d(gen);
      nongreedy = (a != g);
      return a;
    }
    nongreedy = false;
    return g;
  }

  // Lines 20-25 of Algorithm 1 for one transition (S, A, R, S').
  // q_next: Q(S', .) computed with the current weights; terminal: S' ends the game.
  // cut: A' was exploratory, so the eligibility trace is cleared after the update.
  float learn(const ag::Matrix& s, int a, float r, const float* q_next, bool terminal, bool cut) {
    ag::Tensor q = net.forward(ag::Tensor(s, false));
    ag::Matrix onehot = ag::Matrix::Zeros(1, A_);
    onehot(0, a) = 1.0f;
    ag::Tensor qsa = ag::sum(q * ag::Tensor(onehot, false));
    float max_next = terminal ? 0.0f : q_next[argmax(q_next)];
    float delta = r + gamma * max_next - qsa.item();
    for (auto* p : params_) p->zero_grad();
    qsa.backward();
    const float gl = ab.traces ? gamma * lambda : 0.0f;
    if (ab.obgd) { obgd_step(delta, gl); qsa.clear_graph(); if (cut || terminal) for (auto& z : z_) z.zero(); return delta; }
    for (size_t i = 0; i < params_.size(); ++i) {
      float* z = z_[i].data();
      float* v = v_[i].data();
      const float* g = params_[i]->grad().data();
      float* w = const_cast<ag::Matrix&>(params_[i]->value()).data();
      const size_t n = z_[i].size();
      for (size_t k = 0; k < n; ++k) {
        z[k] = gl * z[k] + g[k];                 // z <- gamma*lambda*z + grad q(S,A)
        float u = delta * z[k];                  // raw increment
        float av = std::fabs(u), bv = beta * v[k];
        v[k] = av > bv ? av : bv;                // leaky running max (Algorithm 3)
        w[k] += alpha * u / (v[k] + small);      // |step| < alpha for every weight
      }
    }
    qsa.clear_graph();
    if (cut || terminal) for (auto& z : z_) z.zero();
    return delta;
  }

  // Overshooting-bounded gradient descent from the 2024 version of the paper:
  // step = a / max(1, a * kappa * max(1, |delta|) * ||z||_1), w += step * delta * z
  void obgd_step(float delta, float gl) {
    const float a = 1.0f, kappa = 2.0f;
    double l1 = 0;
    for (size_t i = 0; i < params_.size(); ++i) {
      float* z = z_[i].data(); const float* g = params_[i]->grad().data();
      for (size_t k = 0; k < z_[i].size(); ++k) { z[k] = gl * z[k] + g[k]; l1 += std::fabs(z[k]); }
    }
    float b = a * kappa * std::max(1.0f, std::fabs(delta)) * (float)l1;
    float step = b > 1.0f ? a / b : a;
    for (size_t i = 0; i < params_.size(); ++i) {
      float* w = const_cast<ag::Matrix&>(params_[i]->value()).data(); const float* z = z_[i].data();
      for (size_t k = 0; k < z_[i].size(); ++k) w[k] += step * delta * z[k];
    }
  }

  // For the board-vs-desktop self-test: fixed weights, and a checksum.
  void set_test_weights() {
    size_t k = 0;
    for (auto* p : params_) {
      float* w = const_cast<ag::Matrix&>(p->value()).data();
      for (size_t i = 0; i < p->value().size(); ++i, ++k) w[i] = 0.2f * std::sin(0.37f * (float)k + 0.1f);
    }
  }
  double weight_sum() const {
    double s = 0;
    for (auto* p : params_) { const float* w = p->value().data(); for (size_t i = 0; i < p->value().size(); ++i) s += w[i]; }
    return s;
  }

  nn::Sequential net;
  std::vector<float> zero_frac;
  size_t n_params = 0;

private:
  int H_, W_, C_, A_;
  TrackMeanVar obs_stats_, ret_stats_;
  float U_ = 0;
  std::vector<float> frames_;
  ag::Matrix x_;
  std::vector<ag::Tensor*> params_;
  std::vector<ag::Matrix> z_, v_;
};
