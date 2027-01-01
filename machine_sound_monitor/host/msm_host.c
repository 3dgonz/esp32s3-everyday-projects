// Desktop build of the exact same signal chain as the sketch (../msm_dsp.h).
//   msm_host feat  clips.pcm  out.f32          int16 PCM (multiple of 16000) -> 2107 floats per second
//   msm_host embed model.bin  feats.f32 out.f32 features -> 32-number int8 embeddings
//   msm_host run   model.bin  stream.pcm [tau_factor] [adapt] [relearn_after_window]
//                  the sketch's whole loop on a recording; prints the same "W ..." lines
// Build: cc -O2 -ffp-contract=off -o msm_host msm_host.c
#include <stdio.h>
#include <stdlib.h>
#include "../msm_dsp.h"

static void *slurp(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(1); }
  fseek(f, 0, SEEK_END); *len = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
  void *p = malloc(*len ? *len : 1);
  if (fread(p, 1, *len, f) != *len) { perror("read"); exit(1); }
  fclose(f);
  return p;
}

static msm_model load_model(const char *path) {
  size_t mlen; uint8_t *mb = slurp(path, &mlen);
  msm_model m; uint8_t *p = mb;
  memcpy(&m.in_scale, p, 4); p += 4;
  memcpy(&m.in_zp, p, 4); p += 4;
  memcpy(&m.h_scale, p, 4); p += 4;
  m.w1 = (const int8_t *)p; p += MSM_HIDDEN * MSM_FEATURES;
  m.b1 = (const int32_t *)p; p += 4 * MSM_HIDDEN;
  m.s1 = (const float *)p; p += 4 * MSM_HIDDEN;
  m.w2 = (const int8_t *)p; p += MSM_EMBED * MSM_HIDDEN;
  m.s2 = (const float *)p; p += 4 * MSM_EMBED;
  m.b2 = (const float *)p; p += 4 * MSM_EMBED;
  if ((size_t)(p - mb) != mlen) { fprintf(stderr, "model size %zu, expected %zu\n", mlen, (size_t)(p - mb)); exit(1); }
  return m;
}

static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

int main(int argc, char **argv) {
  if ((argc >= 4 && argc <= 7) && !strcmp(argv[1], "run")) {
    msm_model m = load_model(argv[2]);
    size_t len; int16_t *pcm = slurp(argv[3], &len);
    float factor = argc >= 5 ? (float)atof(argv[4]) : 1.5f;
    int adapt = argc >= 6 ? atoi(argv[5]) : 0;
    long relearn = argc >= 7 ? atol(argv[6]) : -1;   // BOOT pressed during this window
    msm_monitor mon; msm_monitor_start(&mon, factor, adapt);
    static const char *ph[] = {"LEARN", "CHECK", "WATCH"};
    static float feat[MSM_FEATURES]; float emb[MSM_EMBED], dist;
    for (size_t s = 0; s < len / (2 * MSM_RATE); s++) {
      msm_features(pcm + s * MSM_RATE, feat);
      msm_embed(&m, feat, emb);
      int phase = mon.phase;
      int state = msm_monitor_step(&mon, emb, msm_rms(pcm + s * MSM_RATE), &dist);
      printf("W %zu %s %08x %08x %d\n", s, state == MSM_OFF ? "OFF" : ph[phase], (unsigned)bits(dist), (unsigned)bits(mon.det.tau), state);
      if ((long)s == relearn) msm_monitor_start(&mon, factor, adapt);
    }
    return 0;
  }
  if (argc == 4 && !strcmp(argv[1], "feat")) {
    size_t len; int16_t *pcm = slurp(argv[2], &len);
    size_t secs = len / (2 * MSM_RATE);
    FILE *o = fopen(argv[3], "wb");
    static float feat[MSM_FEATURES];
    for (size_t s = 0; s < secs; s++) {
      msm_features(pcm + s * MSM_RATE, feat);
      fwrite(feat, sizeof(float), MSM_FEATURES, o);
    }
    fclose(o);
    fprintf(stderr, "%zu windows\n", secs);
    return 0;
  }
  if (argc == 5 && !strcmp(argv[1], "embed")) {
    msm_model m = load_model(argv[2]);
    size_t flen; float *feats = slurp(argv[3], &flen);
    size_t n = flen / (4 * MSM_FEATURES);
    FILE *o = fopen(argv[4], "wb");
    float emb[MSM_EMBED];
    for (size_t i = 0; i < n; i++) {
      msm_embed(&m, feats + i * MSM_FEATURES, emb);
      fwrite(emb, sizeof(float), MSM_EMBED, o);
    }
    fclose(o);
    return 0;
  }
  fprintf(stderr, "usage: msm_host feat clips.pcm out.f32 | embed model.bin feats.f32 out.f32 | run model.bin stream.pcm [tau_factor] [adapt]\n");
  return 2;
}
