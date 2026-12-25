// A pvlib solar-panel model stored as a KAN table: 30 KB of int16 tables, read with linear interpolation.
// Method and training code: Yankovskiy, "KAN Tables for Firmware" (arXiv:2612.29703), github.com/enthropy7/kan-lookup.
// The kernel follows lin16_forward_ref in that repository's c/kernels.c (Apache-2.0).
#pragma once
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include "kan_pv_tables.h"

// One KAN layer: every input reads two neighbouring entries of each of its edge tables and blends them
// with an 8-bit fraction; each output is the sum over its inputs. Tables are laid out [out][in][level].
static void kanLayer(int nin, int nout, const float* lo, const float* hi, const float* scale, const int16_t* t,
                     const float* x, float* y) {
  int32_t acc[KAN_MAX_W] = {0};
  for (int i = 0; i < nin; i++) {
    float u = (x[i] - lo[i]) / (hi[i] - lo[i]) * (float)(KAN_LEVELS - 1);
    u = u < 0.0f ? 0.0f : u > (float)(KAN_LEVELS - 1) ? (float)(KAN_LEVELS - 1) : u;
    int k = (int)floorf(u);
    if (k > KAN_LEVELS - 2) k = KAN_LEVELS - 2;
    int f = (int)nearbyintf((u - (float)k) * 256.0f);
    for (int o = 0; o < nout; o++) {
      const int16_t* r = t + ((size_t)o * nin + i) * KAN_LEVELS + k;
      acc[o] += r[0] * (256 - f) + r[1] * f;
    }
  }
  for (int o = 0; o < nout; o++) y[o] = scale[o] * (1.0f / 256.0f) * (float)acc[o];
}

// Watts from the reference 220 W panel for six inputs inside the training box (see kan_pv_tables.h).
static double kanTableWatts(const double in[6]) {
  float a[KAN_MAX_W], b[KAN_MAX_W];
  for (int i = 0; i < 6; i++) {
    double v = 2.0 * (in[i] - KAN_X_LO[i]) / (KAN_X_HI[i] - KAN_X_LO[i]) - 1.0;
    a[i] = (float)(v < -1.0 ? -1.0 : v > 1.0 ? 1.0 : v);
  }
  kanLayer(KAN_L0_IN, KAN_L0_OUT, KAN_L0_LO, KAN_L0_HI, KAN_L0_SCALE, KAN_L0_T, a, b);
  kanLayer(KAN_L1_IN, KAN_L1_OUT, KAN_L1_LO, KAN_L1_HI, KAN_L1_SCALE, KAN_L1_T, b, a);
  kanLayer(KAN_L2_IN, KAN_L2_OUT, KAN_L2_LO, KAN_L2_HI, KAN_L2_SCALE, KAN_L2_T, a, b);
  return KAN_Y_MEAN + KAN_Y_STD * (double)b[0];
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

// Expected output of the reference panel, as a share of its 220 W rating (1.0 = 220 W).
// dni, dhi: W/m2. zenith: apparent sun zenith, degrees. sunAz, panelAz: compass degrees (0 north).
// The table covers zenith 0-85, DNI 0-1000, DHI 20-500, -10 to 45 C and 0-12 m/s. Outside that we clamp
// (zenith 85-90 is read at 85), and scale down linearly when the diffuse light is under 20 W/m2.
static double panelShare(double dni, double dhi, double zenith, double sunAz, double panelAz, double tAir, double wind) {
  if (zenith >= 90.0 || dni + dhi <= 0.0) return 0.0;
  if (zenith > 85.0) zenith = 85.0;         // the table stops at 85; holding it there beat zero (see host/README.md)
  double rel = fmod(sunAz - panelAz + 540.0, 360.0) - 180.0;
  double in[6] = {clampd(dni, 0, 1000), clampd(dhi, 20, 500), zenith, rel, clampd(tAir, -10, 45), clampd(wind, 0, 12)};
  double w = kanTableWatts(in);
  if (dhi < 20.0) {                         // dim dawn or dusk light: below the table's range
    double cz = cos(zenith * M_PI / 180.0);
    double g = in[0] * cz, ghi = g + dhi, ghi20 = g + 20.0;
    w *= ghi20 > 0 ? ghi / ghi20 : 0;
  }
  return w < 0 ? 0 : w / 220.0;
}
