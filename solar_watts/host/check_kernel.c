// Host check: our kanTableWatts() against the authors' lin16_forward_ref (kan-lookup c/kernels.c), bit for bit,
// on inputs read from stdin (6 doubles per line). Prints ours and theirs as %.9g.
#include <stdio.h>
#include <string.h>
#include "../kan_pv.h"
#include "kernels.h"

int main(void) {
  LutLayer L[3];
  lut16_init(&L[0], KAN_L0_IN, KAN_L0_OUT, KAN_LEVELS, KAN_L0_LO, KAN_L0_HI, KAN_L0_SCALE, KAN_L0_T);
  lut16_init(&L[1], KAN_L1_IN, KAN_L1_OUT, KAN_LEVELS, KAN_L1_LO, KAN_L1_HI, KAN_L1_SCALE, KAN_L1_T);
  lut16_init(&L[2], KAN_L2_IN, KAN_L2_OUT, KAN_LEVELS, KAN_L2_LO, KAN_L2_HI, KAN_L2_SCALE, KAN_L2_T);
  double in[6];
  long n = 0, same = 0;
  while (scanf("%lf %lf %lf %lf %lf %lf", &in[0], &in[1], &in[2], &in[3], &in[4], &in[5]) == 6) {
    double ours = kanTableWatts(in);
    float a[8], b[8];
    for (int i = 0; i < 6; i++) {
      double v = 2.0 * (in[i] - KAN_X_LO[i]) / (KAN_X_HI[i] - KAN_X_LO[i]) - 1.0;
      a[i] = (float)(v < -1.0 ? -1.0 : v > 1.0 ? 1.0 : v);
    }
    lin16_forward_ref(&L[0], a, b); lin16_forward_ref(&L[1], b, a); lin16_forward_ref(&L[2], a, b);
    double theirs = KAN_Y_MEAN + KAN_Y_STD * (double)b[0];
    same += memcmp(&ours, &theirs, sizeof ours) == 0;
    printf("%.17g %.17g\n", ours, theirs);
    n++;
  }
  fprintf(stderr, "%ld inputs, %ld bit-identical to lin16_forward_ref\n", n, same);
  return 0;
}
