// nilm_core.h - event-based appliance spotting from one mains power reading.
//
// Steady-state edge detector (after Hart 1992), on/off edge pairing with the
// tolerance and score of Wu et al. (arXiv:2608.18780, eqs. 1-3), the 21
// features of their Table I, thermometer-free 8-bit booleanisation and
// Tsetlin Machine inference. Plain C99, no allocation; the same file is
// compiled into the desktop checker (host/events.c) and the ESP32-S3 sketch,
// so both must print identical events. Our own code, MIT licence.
//
// Feed one power reading (watts) per sample with nilm_push(). When a pair of
// edges has been matched, nilm_push() returns the number of finished events,
// which you read with nilm_event(i).
#ifndef NILM_CORE_H
#define NILM_CORE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- Settings -------------------------------------------------------------
#define NILM_RING 8192         // samples of history kept (about 7 h at 3 s)
#define NILM_BAND_W 15.0f      // a steady state stays inside this band...
#define NILM_BAND_REL 0.02f    // ...or 2 % of its level, whichever is larger
#define NILM_MIN_STEADY 3      // samples before a level counts as steady
#define NILM_MIN_DELTA 50.0f   // smallest step reported as an edge (W)
#define NILM_MAX_DUR 2000      // longest on-period paired (samples)
#define NILM_QUIET 40          // pair edges after this many quiet samples
#define NILM_FORCE 600         // ...or when the oldest off-edge is this old
#define NILM_CTX 32            // samples before / after an event for features
#define NILM_MAX_EDGES 48
#define NILM_MAX_EVENTS 24
#define NILM_N_FEAT 21

typedef struct {
  int32_t t;      // first sample of the new steady level
  float delta;    // new level minus old level (W)
} nilm_edge_t;

typedef struct {
  int32_t start;  // first sample of the on-period (rising edge)
  int32_t end;    // first sample after it (falling edge)
  float pos, neg; // rising step, falling step (both positive)
  double feat[NILM_N_FEAT];
} nilm_event_t;

typedef struct {
  float ring[NILM_RING];
  int32_t t;  // index of the next sample

  // current candidate segment
  int32_t seg_start, seg_n;
  double seg_sum;
  float seg_min, seg_max;
  // last confirmed steady level
  int steady_valid;
  double steady_mean;

  nilm_edge_t rises[NILM_MAX_EDGES];
  int n_rises;
  nilm_edge_t falls[NILM_MAX_EDGES];
  int n_falls;
  int32_t last_edge_t;

  nilm_event_t events[NILM_MAX_EVENTS];
  int n_events;

  uint32_t n_edges, n_pairs, n_dropped;
} nilm_t;

static inline void nilm_init(nilm_t *s) {
  memset(s, 0, sizeof(*s));
  s->last_edge_t = -1;
}

static inline float nilm_at(const nilm_t *s, int32_t t) {
  return s->ring[((uint32_t)t) % NILM_RING];
}

static inline float nilm_band(double mean) {
  float rel = (float)(NILM_BAND_REL * mean);
  return rel > NILM_BAND_W ? rel : NILM_BAND_W;
}

// ---- Features (Table I of Wu et al.) ----------------------------------------
static void nilm_features(const nilm_t *s, nilm_event_t *e) {
  int32_t a = e->start, b = e->end;  // episode = samples a .. b-1
  int32_t n = b - a;
  double sum = 0, sq = 0, mn = 1e30, mx = -1e30;
  for (int32_t t = a; t < b; t++) {
    double v = nilm_at(s, t);
    sum += v;
    sq += v * v;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  double mean = sum / n;
  double var = sq / n - mean * mean;
  double sd = var > 0 ? sqrt(var) : 0;
  double range = mx - mn;
  double pre = 0, post = 0;
  for (int32_t t = a - NILM_CTX; t < a; t++) pre += nilm_at(s, t);
  for (int32_t t = b; t < b + NILM_CTX; t++) post += nilm_at(s, t);
  pre /= NILM_CTX;
  post /= NILM_CTX;

  double pos = e->pos, neg = e->neg;
  double tr = 0.5 * (pos + neg);
  double dur = (double)n;
  double edge_thr = 0.25 * tr > 1.0 ? 0.25 * tr : 1.0;
  double dsum = 0, dmax = 0;
  int edges = 0, big = 0, active = 0;
  double energy = 0;
  for (int32_t t = a; t < b; t++) {
    double v = nilm_at(s, t);
    if (t > a) {
      double d = fabs(v - (double)nilm_at(s, t - 1));
      dsum += d;
      if (d > dmax) dmax = d;
      if (d >= edge_thr) edges++;
      if (d >= 50.0) big++;
    }
    if (range > 0 && v >= mn + 0.25 * range) active++;
    if (v > pre) energy += v - pre;
  }
  double *f = e->feat;
  f[0] = pos;
  f[1] = neg;
  f[2] = tr;
  f[3] = log1p(tr);
  f[4] = dur;
  f[5] = log1p(dur);
  f[6] = tr * (dur > 1 ? dur : 1);
  f[7] = tr / (dur > 1 ? dur : 1);
  f[8] = mean;
  f[9] = sd;
  f[10] = mn;
  f[11] = mx;
  f[12] = range;
  f[13] = n > 1 ? dsum / (n - 1) : 0;
  f[14] = dmax;
  f[15] = edges;
  f[16] = edges > 1 ? edges - 1 : 0;
  f[17] = range > 0 ? (double)active / n : 0;
  f[18] = energy;
  f[19] = post - pre;
  f[20] = big;
}

// ---- Pairing (eqs. 1-3) -----------------------------------------------------
// Every rise before a fall, at most NILM_MAX_DUR earlier, whose steps agree
// within tau = max(100 W, 25 % of the fall) is a candidate with score
// 1 - error/tau. Candidates are accepted best score first, each edge once
// (a greedy stand-in for the paper's dynamic program). Unused falls are
// dropped; unused rises wait for a later fall until they are too old.
static void nilm_pair(nilm_t *s) {
  uint8_t rise_used[NILM_MAX_EDGES] = {0}, fall_used[NILM_MAX_EDGES] = {0};
  for (;;) {
    int bi = -1, bj = -1;
    double best = -1;
    int32_t best_len = 0;
    for (int j = 0; j < s->n_falls; j++) {
      if (fall_used[j] || s->falls[j].t + NILM_CTX > s->t) continue;  // need samples after it
      double fd = -s->falls[j].delta;
      double tau = 0.25 * fd > 100.0 ? 0.25 * fd : 100.0;
      for (int i = 0; i < s->n_rises; i++) {
        if (rise_used[i]) continue;
        int32_t len = s->falls[j].t - s->rises[i].t;
        if (len <= 0 || len > NILM_MAX_DUR) continue;
        double err = fabs((double)s->rises[i].delta + s->falls[j].delta);
        if (err >= tau) continue;
        double score = 1.0 - err / tau;
        if (score > best || (score == best && len < best_len)) {
          best = score;
          best_len = len;
          bi = i;
          bj = j;
        }
      }
    }
    if (bi < 0) break;
    rise_used[bi] = fall_used[bj] = 1;
    nilm_event_t e;
    memset(&e, 0, sizeof(e));
    e.start = s->rises[bi].t;
    e.end = s->falls[bj].t;
    e.pos = s->rises[bi].delta;
    e.neg = -s->falls[bj].delta;
    s->n_pairs++;
    if (s->t - (e.start - NILM_CTX) > NILM_RING || s->n_events >= NILM_MAX_EVENTS) {
      s->n_dropped++;
      continue;
    }
    nilm_features(s, &e);
    s->events[s->n_events++] = e;
  }
  // order the finished events by end time (then start) so output is stable
  for (int i = 1; i < s->n_events; i++) {
    nilm_event_t tmp = s->events[i];
    int j = i - 1;
    while (j >= 0 && (s->events[j].end > tmp.end ||
                      (s->events[j].end == tmp.end && s->events[j].start > tmp.start))) {
      s->events[j + 1] = s->events[j];
      j--;
    }
    s->events[j + 1] = tmp;
  }
  int k = 0;
  for (int i = 0; i < s->n_rises; i++)
    if (!rise_used[i] && s->t - s->rises[i].t <= NILM_MAX_DUR) s->rises[k++] = s->rises[i];
  s->n_rises = k;
  k = 0;  // falls seen now are dropped; ones still waiting for samples stay
  for (int j = 0; j < s->n_falls; j++)
    if (s->falls[j].t + NILM_CTX > s->t) s->falls[k++] = s->falls[j];
  s->n_falls = k;
}

static void nilm_edge(nilm_t *s, int32_t t, float delta) {
  s->n_edges++;
  s->last_edge_t = t;
  nilm_edge_t e = {t, delta};
  if (delta > 0) {
    if (s->n_rises == NILM_MAX_EDGES) {  // forget the oldest rise
      memmove(&s->rises[0], &s->rises[1], sizeof(nilm_edge_t) * (NILM_MAX_EDGES - 1));
      s->n_rises--;
    }
    s->rises[s->n_rises++] = e;
  } else {
    if (s->n_falls == NILM_MAX_EDGES) nilm_pair(s);
    if (s->n_falls == NILM_MAX_EDGES) {  // all still waiting: forget the oldest
      memmove(&s->falls[0], &s->falls[1], sizeof(nilm_edge_t) * (NILM_MAX_EDGES - 1));
      s->n_falls--;
    }
    s->falls[s->n_falls++] = e;
  }
}

// Add one reading. Returns how many events finished (read with nilm_event).
static inline int nilm_push(nilm_t *s, float w) {
  s->n_events = 0;
  int32_t t = s->t;
  s->ring[((uint32_t)t) % NILM_RING] = w;
  s->t = t + 1;

  if (s->seg_n == 0) {
    s->seg_start = t;
    s->seg_n = 1;
    s->seg_sum = w;
    s->seg_min = s->seg_max = w;
  } else {
    float lo = w < s->seg_min ? w : s->seg_min;
    float hi = w > s->seg_max ? w : s->seg_max;
    if (hi - lo <= nilm_band(s->seg_sum / s->seg_n)) {
      s->seg_n++;
      s->seg_sum += w;
      s->seg_min = lo;
      s->seg_max = hi;
      if (s->seg_n == NILM_MIN_STEADY) {
        double m = s->seg_sum / s->seg_n;
        if (s->steady_valid && fabs(m - s->steady_mean) >= NILM_MIN_DELTA)
          nilm_edge(s, s->seg_start, (float)(m - s->steady_mean));
        s->steady_valid = 1;
      }
      if (s->seg_n >= NILM_MIN_STEADY) s->steady_mean = s->seg_sum / s->seg_n;
    } else {
      s->seg_start = t;
      s->seg_n = 1;
      s->seg_sum = w;
      s->seg_min = s->seg_max = w;
    }
  }

  if (s->n_falls > 0) {
    int quiet = s->t - 1 - s->last_edge_t >= NILM_QUIET + NILM_MIN_STEADY;
    int old = s->t - s->falls[0].t >= NILM_FORCE;
    if (quiet || old) nilm_pair(s);
  }
  return s->n_events;
}

static inline const nilm_event_t *nilm_event(const nilm_t *s, int i) { return &s->events[i]; }

// ---- Booleanise + Tsetlin Machine --------------------------------------------
// Each feature becomes an 8-bit code q = round(255 * Phi((f - mean) / sd)),
// most significant bit first (the authors' scheme). The model header stores,
// for every feature, the 255 cut points f_k with q >= k exactly when f >= f_k,
// so the board needs no erf() and gives the same bits as the desktop.
typedef struct {
  int n_class, n_clause, n_words;  // clauses per class (half +, half -)
  const double *cuts;              // [NILM_N_FEAT][255]
  const uint32_t *masks;           // [class][clause][2][n_words]: x mask, not-x mask
} nilm_tm_t;

#define NILM_N_BITS (NILM_N_FEAT * 8)
#define NILM_WORDS ((NILM_N_BITS + 31) / 32)

static inline void nilm_booleanise(const nilm_tm_t *m, const double *f, uint32_t *x) {
  memset(x, 0, sizeof(uint32_t) * NILM_WORDS);
  for (int j = 0; j < NILM_N_FEAT; j++) {
    const double *c = m->cuts + j * 255;
    int lo = 0, hi = 255;  // q = number of cut points <= f
    while (lo < hi) {
      int mid = (lo + hi) / 2;
      if (f[j] >= c[mid]) lo = mid + 1; else hi = mid;
    }
    int q = lo;
    for (int b = 0; b < 8; b++) {
      if ((q >> (7 - b)) & 1) {
        int bit = j * 8 + b;
        x[bit / 32] |= 1u << (bit % 32);
      }
    }
  }
}

// votes[c] = clauses voting for c minus clauses voting against; returns argmax
static inline int nilm_tm_predict(const nilm_tm_t *m, const uint32_t *x, int *votes) {
  int best = 0;
  const uint32_t *mk = m->masks;
  for (int c = 0; c < m->n_class; c++) {
    int v = 0;
    for (int k = 0; k < m->n_clause; k++) {
      int fire = 1;
      for (int w = 0; w < m->n_words && fire; w++) {
        uint32_t pm = mk[w], nm = mk[m->n_words + w];
        if ((x[w] & pm) != pm || (~x[w] & nm) != nm) fire = 0;
      }
      mk += 2 * m->n_words;
      if (fire) v += (k % 2 == 0) ? 1 : -1;  // even clauses vote for, odd against
    }
    votes[c] = v;
    if (v > votes[best]) best = c;
  }
  return best;
}

#ifdef __cplusplus
}
#endif
#endif
