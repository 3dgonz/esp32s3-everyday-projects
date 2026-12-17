// Desktop build of the same network, to check the board's numbers.
//   c++ -O2 -ffp-contract=off -std=c++17 -o host/train host/main.cpp && host/train [seed] [runs]
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include "../dataset.h"
#include "../tinycnn.h"

int main(int argc, char **argv) {
  uint32_t seed = argc > 1 ? (uint32_t)strtoul(argv[1], 0, 10) : 2026;
  int runs = argc > 2 ? atoi(argv[2]) : 3;
  TinyCnn net;
  cnn_attach(net, malloc(cnn_cold_bytes()), malloc(cnn_hot_bytes()));
  cnn_init(net, seed);
  static int order[TRAIN_COUNT];
  printf("seed %u, %d parameters, %d train / %d validation images\n", seed, CNN_PARAMS, TRAIN_COUNT, VAL_COUNT);
  for (int run = 1; run <= runs; run++) {
    cnn_reset_optimizer(net);
    int step = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int epoch = 1; epoch <= 20; epoch++) {
      CnnStats s = cnn_train_epoch(net, TRAIN_X, TRAIN_Y, TRAIN_COUNT, 6, order, &step);
      printf("run %d epoch %2d  loss %.4f  train %d/%d\n", run, epoch, s.loss, s.correct, s.count);
    }
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CnnStats tr = cnn_evaluate(net, TRAIN_X, TRAIN_Y, TRAIN_COUNT);
    CnnStats va = cnn_evaluate(net, VAL_X, VAL_Y, VAL_COUNT);
    printf("run %d done in %.1f s: train %d/%d (loss %.4f)  validation %d/%d (loss %.4f)\n",
           run, sec, tr.correct, tr.count, tr.loss, va.correct, va.count, va.loss);
  }
  return 0;
}
