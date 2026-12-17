// tinycnn.h - a two-layer CNN with Adam that trains on a microcontroller.
//
// Plain C++ with no dependencies, so the same file builds for the ESP32-S3
// (Arduino) and for a desktop (see host/main.cpp), which is how we check
// the board's numbers.
//
// The network, hyperparameters and training recipe follow
//   J. Ellis, "On-Device Vision Training, Deployment, and Inference on a
//   Thumb-Sized Microcontroller", arXiv:2604.23012, 2026.
// This is an independent rewrite, not a copy of that paper's firmware.
//
//   input   64 x 64 x 3   (bytes, scaled to 0..1)
//   conv1   3x3, 4 filters, leaky ReLU    -> 62 x 62 x 4
//   maxpool 2x2                            -> 31 x 31 x 4
//   conv2   3x3, 8 filters, leaky ReLU    -> 29 x 29 x 8
//   dense   6728 -> CNN_CLASSES, softmax
//
// MIT licence. 3DGo, 2026.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef CNN_CLASSES
#define CNN_CLASSES 3
#endif

#define CNN_IN 64                      // input width and height
#define CNN_PIXELS (CNN_IN * CNN_IN * 3)
#define CNN_F1 4                       // conv1 filters
#define CNN_F2 8                       // conv2 filters
#define CNN_C1 (CNN_IN - 2)            // 62
#define CNN_P1 (CNN_C1 / 2)            // 31
#define CNN_C2 (CNN_P1 - 2)            // 29
#define CNN_A1 (CNN_C1 * CNN_C1 * CNN_F1)   // 15376 conv1 activations
#define CNN_AP (CNN_P1 * CNN_P1 * CNN_F1)   //  3844 pooled activations
#define CNN_A2 (CNN_C2 * CNN_C2 * CNN_F2)   //  6728 conv2 activations

// All trainable numbers live in one array so Adam is a single loop.
#define CNN_OFF_C1W 0
#define CNN_OFF_C1B (CNN_OFF_C1W + CNN_F1 * 27)
#define CNN_OFF_C2W (CNN_OFF_C1B + CNN_F1)
#define CNN_OFF_C2B (CNN_OFF_C2W + CNN_F2 * CNN_F1 * 9)
#define CNN_OFF_DW  (CNN_OFF_C2B + CNN_F2)
#define CNN_OFF_DB  (CNN_OFF_DW + CNN_A2 * CNN_CLASSES)
#define CNN_PARAMS  (CNN_OFF_DB + CNN_CLASSES)      // 20,595 for 3 classes

// Hyperparameters from the paper.
#define CNN_LR 0.0003f
#define CNN_BETA1 0.9f
#define CNN_BETA2 0.999f
#define CNN_EPS 1e-6f
#define CNN_LEAK 0.1f

struct TinyCnn {
  // "cold" buffers: touched once per batch (Adam) or once per image
  float *w, *grad, *m, *v;             // CNN_PARAMS each
  // "hot" buffers: touched for every pixel of every image
  float *in;                           // CNN_PIXELS
  float *a1, *g1;                      // CNN_A1
  float *p1, *gp;                      // CNN_AP
  uint16_t *arg;                       // CNN_AP, which of the 4 pixels won the max
  float *a2, *g2;                      // CNN_A2
  float prob[CNN_CLASSES];
  uint32_t rng;                        // xorshift32 state
};

static inline size_t cnn_cold_bytes() { return 4u * CNN_PARAMS * sizeof(float); }
static inline size_t cnn_hot_bytes() {
  return (CNN_PIXELS + 2u * CNN_A1 + 2u * CNN_AP + 2u * CNN_A2) * sizeof(float) +
         CNN_AP * sizeof(uint16_t);
}

// Hand the network two blocks of memory of cnn_cold_bytes() and cnn_hot_bytes().
static inline void cnn_attach(TinyCnn &n, void *cold, void *hot) {
  float *c = (float *)cold;
  n.w = c; n.grad = c + CNN_PARAMS; n.m = c + 2 * CNN_PARAMS; n.v = c + 3 * CNN_PARAMS;
  float *h = (float *)hot;
  n.in = h; h += CNN_PIXELS;
  n.a1 = h; h += CNN_A1;
  n.g1 = h; h += CNN_A1;
  n.p1 = h; h += CNN_AP;
  n.gp = h; h += CNN_AP;
  n.a2 = h; h += CNN_A2;
  n.g2 = h; h += CNN_A2;
  n.arg = (uint16_t *)h;
}

static inline uint32_t cnn_rand(TinyCnn &n) {
  uint32_t x = n.rng;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  return n.rng = x;
}
static inline float cnn_uniform(TinyCnn &n) {          // -1 .. 1
  return (float)(cnn_rand(n) >> 8) * (2.0f / 16777216.0f) - 1.0f;
}

// Random start: uniform in +-sqrt(2 / fan_in), biases zero (as in the paper).
static inline void cnn_init(TinyCnn &n, uint32_t seed) {
  n.rng = seed ? seed : 1;
  memset(n.w, 0, CNN_PARAMS * sizeof(float));
  float s1 = sqrtf(2.0f / 27.0f), s2 = sqrtf(2.0f / (9.0f * CNN_F1)), s3 = sqrtf(2.0f / CNN_A2);
  for (int i = 0; i < CNN_F1 * 27; i++) n.w[CNN_OFF_C1W + i] = cnn_uniform(n) * s1;
  for (int i = 0; i < CNN_F2 * CNN_F1 * 9; i++) n.w[CNN_OFF_C2W + i] = cnn_uniform(n) * s2;
  for (int i = 0; i < CNN_A2 * CNN_CLASSES; i++) n.w[CNN_OFF_DW + i] = cnn_uniform(n) * s3;
}

// Adam starts from scratch at the beginning of every training run.
static inline void cnn_reset_optimizer(TinyCnn &n) {
  memset(n.m, 0, CNN_PARAMS * sizeof(float));
  memset(n.v, 0, CNN_PARAMS * sizeof(float));
}

static inline float cnn_clip(float x, float lim) { return x > lim ? lim : (x < -lim ? -lim : x); }
static inline float cnn_act(float x) { x = cnn_clip(x, 100.0f); return x > 0 ? x : CNN_LEAK * x; }

static inline void cnn_load_image(TinyCnn &n, const uint8_t *rgb) {
  for (int i = 0; i < CNN_PIXELS; i++) n.in[i] = rgb[i] * (1.0f / 255.0f);
}

// Forward pass on the image in n.in. Fills n.prob and returns the top class.
static inline int cnn_forward(TinyCnn &n) {
  // conv1 (input is interleaved RGB, weights are [filter][ky][kx][channel])
  for (int f = 0; f < CNN_F1; f++) {
    const float *w = n.w + CNN_OFF_C1W + f * 27;
    float b = n.w[CNN_OFF_C1B + f];
    float *out = n.a1 + f * CNN_C1 * CNN_C1;
    for (int y = 0; y < CNN_C1; y++) {
      const float *r0 = n.in + (y * CNN_IN) * 3;
      const float *r1 = r0 + CNN_IN * 3, *r2 = r1 + CNN_IN * 3;
      for (int x = 0; x < CNN_C1; x++) {
        float s = b;
        for (int k = 0; k < 9; k++)
          s += r0[k] * w[k] + r1[k] * w[9 + k] + r2[k] * w[18 + k];
        out[x] = cnn_act(s);
        r0 += 3; r1 += 3; r2 += 3;
      }
      out += CNN_C1;
    }
  }
  // 2x2 max pool, remembering the winner for the backward pass
  for (int f = 0; f < CNN_F1; f++) {
    const float *a = n.a1 + f * CNN_C1 * CNN_C1;
    int o = f * CNN_P1 * CNN_P1;
    for (int y = 0; y < CNN_P1; y++) {
      for (int x = 0; x < CNN_P1; x++, o++) {
        int i00 = (y * 2) * CNN_C1 + x * 2;
        int cand[4] = {i00, i00 + 1, i00 + CNN_C1, i00 + CNN_C1 + 1};
        int best = cand[0];
        for (int k = 1; k < 4; k++) if (a[cand[k]] > a[best]) best = cand[k];
        n.p1[o] = a[best];
        n.arg[o] = (uint16_t)best;
      }
    }
  }
  // conv2 (weights are [filter][channel][ky][kx])
  for (int f = 0; f < CNN_F2; f++) {
    const float *w = n.w + CNN_OFF_C2W + f * CNN_F1 * 9;
    float b = n.w[CNN_OFF_C2B + f];
    float *out = n.a2 + f * CNN_C2 * CNN_C2;
    for (int y = 0; y < CNN_C2; y++) {
      for (int x = 0; x < CNN_C2; x++) {
        float s = b;
        for (int c = 0; c < CNN_F1; c++) {
          const float *p = n.p1 + c * CNN_P1 * CNN_P1 + y * CNN_P1 + x;
          const float *wc = w + c * 9;
          s += p[0] * wc[0] + p[1] * wc[1] + p[2] * wc[2] +
               p[CNN_P1] * wc[3] + p[CNN_P1 + 1] * wc[4] + p[CNN_P1 + 2] * wc[5] +
               p[2 * CNN_P1] * wc[6] + p[2 * CNN_P1 + 1] * wc[7] + p[2 * CNN_P1 + 2] * wc[8];
        }
        *out++ = cnn_act(s);
      }
    }
  }
  // dense + softmax
  float z[CNN_CLASSES], top = -1e30f;
  for (int c = 0; c < CNN_CLASSES; c++) {
    const float *w = n.w + CNN_OFF_DW + c * CNN_A2;
    float s = 0;
    for (int i = 0; i < CNN_A2; i++) s += n.a2[i] * w[i];
    z[c] = cnn_clip(s + n.w[CNN_OFF_DB + c], 50.0f);
    if (z[c] > top) top = z[c];
  }
  float sum = 0;
  for (int c = 0; c < CNN_CLASSES; c++) { n.prob[c] = expf(z[c] - top); sum += n.prob[c]; }
  int best = 0;
  for (int c = 0; c < CNN_CLASSES; c++) {
    n.prob[c] /= sum;
    if (n.prob[c] > n.prob[best]) best = c;
  }
  return best;
}

// Backward pass for the image just run through cnn_forward().
// ADDS this image's gradient to n.grad; the caller zeroes n.grad once per batch.
static inline void cnn_backward(TinyCnn &n, int label) {
  // dense: error = prob - onehot (softmax + cross-entropy)
  memset(n.g2, 0, CNN_A2 * sizeof(float));
  for (int c = 0; c < CNN_CLASSES; c++) {
    float e = n.prob[c] - (c == label ? 1.0f : 0.0f);
    const float *w = n.w + CNN_OFF_DW + c * CNN_A2;
    float *gw = n.grad + CNN_OFF_DW + c * CNN_A2;
    for (int i = 0; i < CNN_A2; i++) {
      gw[i] += e * n.a2[i];
      n.g2[i] += e * w[i];
    }
    n.grad[CNN_OFF_DB + c] += e;
  }
  // conv2
  memset(n.gp, 0, CNN_AP * sizeof(float));
  for (int f = 0; f < CNN_F2; f++) {
    const float *w = n.w + CNN_OFF_C2W + f * CNN_F1 * 9;
    float *gw = n.grad + CNN_OFF_C2W + f * CNN_F1 * 9;
    const float *act = n.a2 + f * CNN_C2 * CNN_C2;
    const float *gin = n.g2 + f * CNN_C2 * CNN_C2;
    float gb = 0;
    for (int y = 0; y < CNN_C2; y++) {
      for (int x = 0; x < CNN_C2; x++) {
        int i = y * CNN_C2 + x;
        float g = gin[i] * (act[i] > 0 ? 1.0f : CNN_LEAK);
        gb += g;
        for (int c = 0; c < CNN_F1; c++) {
          int base = c * CNN_P1 * CNN_P1 + y * CNN_P1 + x;
          const float *p = n.p1 + base;
          float *q = n.gp + base;
          const float *wc = w + c * 9;
          float *gc = gw + c * 9;
          for (int ky = 0; ky < 3; ky++) {
            for (int kx = 0; kx < 3; kx++) {
              gc[ky * 3 + kx] += g * p[ky * CNN_P1 + kx];
              q[ky * CNN_P1 + kx] += g * wc[ky * 3 + kx];
            }
          }
        }
      }
    }
    n.grad[CNN_OFF_C2B + f] += gb;
  }
  // max pool: the gradient goes to the pixel that won
  memset(n.g1, 0, CNN_A1 * sizeof(float));
  for (int f = 0; f < CNN_F1; f++) {
    float *g = n.g1 + f * CNN_C1 * CNN_C1;
    const float *act = n.a1 + f * CNN_C1 * CNN_C1;
    int o = f * CNN_P1 * CNN_P1;
    for (int i = 0; i < CNN_P1 * CNN_P1; i++, o++) {
      int a = n.arg[o];
      g[a] = n.gp[o] * (act[a] > 0 ? 1.0f : CNN_LEAK);
    }
  }
  // conv1 (first layer, so nothing to pass further back)
  for (int f = 0; f < CNN_F1; f++) {
    float *gw = n.grad + CNN_OFF_C1W + f * 27;
    const float *gin = n.g1 + f * CNN_C1 * CNN_C1;
    float gb = 0;
    for (int y = 0; y < CNN_C1; y++) {
      const float *r0 = n.in + (y * CNN_IN) * 3;
      const float *r1 = r0 + CNN_IN * 3, *r2 = r1 + CNN_IN * 3;
      for (int x = 0; x < CNN_C1; x++) {
        float g = gin[y * CNN_C1 + x];
        if (g != 0.0f) {                 // 3 in 4 are zero after the max pool
          gb += g;
          for (int k = 0; k < 9; k++) {
            gw[k] += g * r0[k]; gw[9 + k] += g * r1[k]; gw[18 + k] += g * r2[k];
          }
        }
        r0 += 3; r1 += 3; r2 += 3;
      }
    }
    n.grad[CNN_OFF_C1B + f] += gb;
  }
}

// One Adam step on the summed gradient of a batch. step counts from 1.
static inline void cnn_adam_step(TinyCnn &n, int step) {
  float lr = CNN_LR * sqrtf(1.0f - powf(CNN_BETA2, (float)step)) / (1.0f - powf(CNN_BETA1, (float)step));
  for (int i = 0; i < CNN_PARAMS; i++) {
    float g = n.grad[i];
    n.m[i] = CNN_BETA1 * n.m[i] + (1.0f - CNN_BETA1) * g;
    n.v[i] = CNN_BETA2 * n.v[i] + (1.0f - CNN_BETA2) * g * g;
    n.w[i] = cnn_clip(n.w[i] - lr * n.m[i] / (sqrtf(n.v[i]) + CNN_EPS), 10.0f);
  }
}

struct CnnStats { float loss; int correct; int count; };

// One pass over the training set in shuffled mini-batches.
// x: count images of CNN_PIXELS bytes each; y: labels; order: scratch array of count ints.
// step: running Adam step counter (set to 0 before the first epoch of a run).
// tick: optional, called after every batch (blink an LED, feed a watchdog).
static inline CnnStats cnn_train_epoch(TinyCnn &n, const uint8_t *x, const uint8_t *y, int count,
                                       int batch, int *order, int *step, void (*tick)(int) = nullptr) {
  for (int i = 0; i < count; i++) order[i] = i;
  for (int i = count - 1; i > 0; i--) {              // Fisher-Yates shuffle
    int j = (int)(cnn_rand(n) % (uint32_t)(i + 1));
    int t = order[i]; order[i] = order[j]; order[j] = t;
  }
  CnnStats s = {0, 0, count};
  for (int start = 0, b = 0; start < count; start += batch, b++) {
    int end = start + batch < count ? start + batch : count;
    memset(n.grad, 0, CNN_PARAMS * sizeof(float));   // once per batch, not per image
    for (int i = start; i < end; i++) {
      int k = order[i];
      cnn_load_image(n, x + (size_t)k * CNN_PIXELS);
      int pred = cnn_forward(n);
      float p = n.prob[y[k]];
      s.loss += -logf(p > 1e-7f ? p : 1e-7f);
      if (pred == y[k]) s.correct++;
      cnn_backward(n, y[k]);
    }
    cnn_adam_step(n, ++(*step));
    if (tick) tick(b);
  }
  s.loss /= count;
  return s;
}

// Accuracy and mean loss on a set, no learning. confusion[true][predicted] is optional.
static inline CnnStats cnn_evaluate(TinyCnn &n, const uint8_t *x, const uint8_t *y, int count,
                                    int (*confusion)[CNN_CLASSES] = nullptr) {
  CnnStats s = {0, 0, count};
  for (int k = 0; k < count; k++) {
    cnn_load_image(n, x + (size_t)k * CNN_PIXELS);
    int pred = cnn_forward(n);
    float p = n.prob[y[k]];
    s.loss += -logf(p > 1e-7f ? p : 1e-7f);
    if (pred == y[k]) s.correct++;
    if (confusion) confusion[y[k]][pred]++;
  }
  if (count) s.loss /= count;
  return s;
}
