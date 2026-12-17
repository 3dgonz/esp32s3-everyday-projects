// Checks cnn_backward() against finite differences on a few weights per layer.
// Built in double precision (the macros below), because in 32-bit floats the
// rounding noise of a finite difference is as big as the smaller gradients.
//   c++ -O2 -std=c++17 -o host/gradcheck host/gradcheck.cpp && host/gradcheck
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define float double
#define expf exp
#define logf log
#define sqrtf sqrt
#define powf pow
#include "../dataset.h"
#include "../tinycnn.h"

static double loss_of(TinyCnn &n, int k) {
  cnn_load_image(n, TRAIN_X + (size_t)k * CNN_PIXELS);
  cnn_forward(n);
  return -log((double)n.prob[TRAIN_Y[k]]);
}

int main() {
  TinyCnn net;
  cnn_attach(net, malloc(cnn_cold_bytes()), malloc(cnn_hot_bytes()));
  cnn_init(net, 7);
  for (int i = 0; i < CNN_F1 + 0; i++) net.w[CNN_OFF_C1B + i] = 0.05f * (i - 1);   // non-zero biases
  const int img = 40;                                                              // a cup
  memset(net.grad, 0, CNN_PARAMS * sizeof(float));
  loss_of(net, img);
  cnn_backward(net, TRAIN_Y[img]);
  const struct { const char *name; int off, len; } layers[] = {
      {"conv1 w", CNN_OFF_C1W, CNN_F1 * 27}, {"conv1 b", CNN_OFF_C1B, CNN_F1},
      {"conv2 w", CNN_OFF_C2W, CNN_F2 * CNN_F1 * 9}, {"conv2 b", CNN_OFF_C2B, CNN_F2},
      {"dense w", CNN_OFF_DW, CNN_A2 * CNN_CLASSES}, {"dense b", CNN_OFF_DB, CNN_CLASSES}};
  int bad = 0, total = 0;
  for (auto &L : layers) {
    double worst = 0;
    int n = L.len < 12 ? L.len : 12;
    for (int j = 0; j < n; j++) {
      int i = L.off + (int)((long)j * L.len / n);
      float keep = net.w[i], h = 1e-5;
      net.w[i] = keep + h; double up = loss_of(net, img);
      net.w[i] = keep - h; double dn = loss_of(net, img);
      net.w[i] = keep;
      double num = (up - dn) / (2.0 * h), ana = net.grad[i];
      double err = fabs(num - ana) / (fabs(num) + fabs(ana) + 1e-4);
      if (err > worst) worst = err;
      total++;
      if (err > 1e-4) { bad++; printf("  %s[%d] numeric %.6f analytic %.6f\n", L.name, i - L.off, num, ana); }
    }
    printf("%-8s worst relative error %.1e\n", L.name, worst);
  }
  printf("%d of %d sampled gradients off by more than 0.01%%\n", bad, total);
  return bad ? 1 : 0;
}
