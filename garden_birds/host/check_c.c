// Desktop build of the sketch's front-end and model, for comparing with the Python reference.
// Reads raw int16 clips (48000 samples each) from stdin; for each, writes the 64x297 float
// features and the BM_N_CLASSES logits to stdout as binary.
#include <stdio.h>
#include <stdlib.h>
#include "../model_data.h"
#include "../bird_frontend.h"
#include "../bird_model.h"
int main(void) {
  static int16_t x[BF_N_SAMPLES]; static float work[BF_N_SAMPLES], feat[BF_N_MELS * BF_N_FRAMES];
  static uint8_t q[BM_H * BM_W], A[BM_BUF_A]; static int8_t B[BM_BUF_B]; float logits[BM_N_CLASSES];
  bf_init();
  while (fread(x, 2, BF_N_SAMPLES, stdin) == BF_N_SAMPLES) {
    bf_features(x, work, feat);
    bm_quant_input(feat, q);
    bm_run(q, A, B, logits);
    fwrite(feat, 4, BF_N_MELS * BF_N_FRAMES, stdout);
    fwrite(q, 1, BM_H * BM_W, stdout);
    fwrite(logits, 4, BM_N_CLASSES, stdout);
  }
  return 0;
}
