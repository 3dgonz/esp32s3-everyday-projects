// Desktop twin of the sketch: runs nilm_core.h over a mains recording.
//
//   cc -O2 -ffp-contract=off -o events events.c -lm                (features only)
//   cc -O2 -ffp-contract=off -DWITH_MODEL -o events_tm events.c -lm (with ../model_data.h)
//
//   ./events mains.f32 > events.csv         one row per paired on/off event
//   ./events_tm mains.f32 > host_lines.txt  the same "E ..." lines the board prints
#include <stdio.h>
#include <stdlib.h>
#include "../nilm_core.h"
#ifdef WITH_MODEL
#include "../model_data.h"
#endif

static inline uint32_t fnv(const uint32_t *x, int n) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < n; i++)
    for (int b = 0; b < 4; b++) h = (h ^ ((x[i] >> (8 * b)) & 0xff)) * 16777619u;
  return h;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s mains.f32\n", argv[0]);
    return 1;
  }
  FILE *fp = fopen(argv[1], "rb");
  if (!fp) {
    perror(argv[1]);
    return 1;
  }
  static nilm_t s;
  nilm_init(&s);
  float w;
  long n_ev = 0;
#ifndef WITH_MODEL
  printf("start,end,pos,neg");
  for (int j = 0; j < NILM_N_FEAT; j++) printf(",f%d", j);
  printf("\n");
#endif
  while (fread(&w, sizeof w, 1, fp) == 1) {
    int k = nilm_push(&s, w);
    for (int i = 0; i < k; i++) {
      const nilm_event_t *e = nilm_event(&s, i);
#ifdef WITH_MODEL
      uint32_t x[NILM_WORDS];
      int v2[2], v3[3];
      nilm_booleanise(&TM2, e->feat, x);
      int p2 = nilm_tm_predict(&TM2, x, v2);
      uint32_t h2 = fnv(x, NILM_WORDS);
      nilm_booleanise(&TM3, e->feat, x);
      int p3 = nilm_tm_predict(&TM3, x, v3);
      uint32_t h3 = fnv(x, NILM_WORDS);
      printf("E %ld %ld %ld %.1f %.1f %08lx %d %d %d %08lx %d %d %d %d\n", n_ev, (long)e->start,
             (long)e->end, e->pos, e->neg, (unsigned long)h2, p2, v2[0], v2[1], (unsigned long)h3,
             p3, v3[0], v3[1], v3[2]);
#else
      printf("%ld,%ld,%.9g,%.9g", (long)e->start, (long)e->end, e->pos, e->neg);
      for (int j = 0; j < NILM_N_FEAT; j++) printf(",%.17g", e->feat[j]);
      printf("\n");
#endif
      n_ev++;
    }
  }
  fprintf(stderr, "samples %ld edges %u pairs %u dropped %u events %ld\n", (long)s.t, s.n_edges,
          s.n_pairs, s.n_dropped, n_ev);
  return 0;
}
