// INT8 DS-CNN for garden_birds (after Pyck et al., arXiv:2612.26533).
// Bit-exact with QModel.forward_q in host/quantize.py. Needs model_data.h.
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

#define BM_H 64
#define BM_W 297
// Scratch the caller provides: A holds the 64 x 297 x 16 first layer, B the largest depthwise output.
#define BM_BUF_A (BM_H * BM_W * 16)
#define BM_BUF_B (32 * 149 * 16)

static inline int32_t bm_rq(int64_t acc, int32_t m, int sh, int32_t lo, int32_t hi) {
  int64_t v = (acc * (int64_t)m + ((int64_t)1 << (sh - 1))) >> sh;
  return v < lo ? lo : (v > hi ? hi : (int32_t)v);
}

// feat: 64 x 297 PCEN features [mel][frame]. Fills q (uint8 input, same layout).
static void bm_quant_input(const float *feat, uint8_t *q) {
  for (int i = 0; i < BM_H * BM_W; i++) {
    float v = floorf(feat[i] / BM_INPUT_SCALE + 0.5f);
    q[i] = v < 0.0f ? 0 : (v > 255.0f ? 255 : (uint8_t)v);
  }
}

// q: uint8 input. A, B: scratch (BM_BUF_A, BM_BUF_B bytes). logits: BM_N_CLASSES floats.
static void bm_run(const uint8_t *q, uint8_t *A, int8_t *B, float *logits) {
  int H = BM_H, W = BM_W, C = BM_CH[0];
  // conv 3x3, 1 -> 16, stride 1, pad 1, ReLU -> A [y][x][c]
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++)
      for (int c = 0; c < C; c++) {
        int32_t acc = BM_C1_B[c];
        for (int ky = 0; ky < 3; ky++) {
          int yy = y + ky - 1; if (yy < 0 || yy >= H) continue;
          for (int kx = 0; kx < 3; kx++) {
            int xx = x + kx - 1; if (xx < 0 || xx >= W) continue;
            acc += (int32_t)q[yy * W + xx] * BM_C1_W[(ky * 3 + kx) * C + c];
          }
        }
        A[(y * W + x) * C + c] = (uint8_t)bm_rq(acc, BM_C1_M[c], BM_C1_S[c], 0, 255);
      }
  for (int l = 0; l < 5; l++) {
    int Ho = (H - 1) / 2 + 1, Wo = (W - 1) / 2 + 1, Co = BM_CH[l + 1];
    const int8_t *dw = BM_DW_W[l];
    // depthwise 3x3 stride 2 pad 1 -> B (int8, no ReLU)
    for (int y = 0; y < Ho; y++)
      for (int x = 0; x < Wo; x++)
        for (int c = 0; c < C; c++) {
          int32_t acc = 0;
          for (int ky = 0; ky < 3; ky++) {
            int yy = 2 * y + ky - 1; if (yy < 0 || yy >= H) continue;
            for (int kx = 0; kx < 3; kx++) {
              int xx = 2 * x + kx - 1; if (xx < 0 || xx >= W) continue;
              acc += (int32_t)A[(yy * W + xx) * C + c] * dw[(ky * 3 + kx) * C + c];
            }
          }
          B[(y * Wo + x) * C + c] = (int8_t)bm_rq(acc, BM_DW_M[l][c], BM_DW_S[l][c], -127, 127);
        }
    // pointwise C -> Co, ReLU -> A
    const int8_t *pw = BM_PW_W[l];
    for (int p = 0; p < Ho * Wo; p++) {
      const int8_t *in = B + p * C;
      for (int co = 0; co < Co; co++) {
        int32_t acc = BM_PW_B[l][co];
        const int8_t *w = pw + co * C;
        for (int ci = 0; ci < C; ci++) acc += (int32_t)in[ci] * w[ci];
        A[p * Co + co] = (uint8_t)bm_rq(acc, BM_PW_M[l][co], BM_PW_S[l][co], 0, 255);
      }
    }
    H = Ho; W = Wo; C = Co;
  }
  // global average pooling (as a sum) + dense
  int32_t sum[256];
  for (int c = 0; c < C; c++) sum[c] = 0;
  for (int p = 0; p < H * W; p++) for (int c = 0; c < C; c++) sum[c] += A[p * C + c];
  for (int k = 0; k < BM_N_CLASSES; k++) {
    int32_t acc = 0;
    for (int c = 0; c < C; c++) acc += (int32_t)BM_FC_W[k * C + c] * sum[c];
    logits[k] = (float)acc * BM_FC_SCALE[k] + BM_FC_B[k];
  }
}

static int bm_softmax_top(const float *logits, float *prob) {
  float mx = logits[0]; int top = 0;
  for (int k = 1; k < BM_N_CLASSES; k++) if (logits[k] > mx) { mx = logits[k]; top = k; }
  float s = 0.0f;
  for (int k = 0; k < BM_N_CLASSES; k++) { prob[k] = expf(logits[k] - mx); s += prob[k]; }
  for (int k = 0; k < BM_N_CLASSES; k++) prob[k] /= s;
  return top;
}
