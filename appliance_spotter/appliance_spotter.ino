// appliance_spotter - tell which appliance just ran from ONE mains power
// reading: edge detection, on/off pairing, 21 features and a Tsetlin Machine,
// all on the ESP32-S3. Reproduces Wu et al., "A Real-Time Tsetlin
// Machine-based Non-intrusive Load Monitoring System on MCUs"
// (arXiv:2608.18780) with our own code.
//
// Two ways to feed it:
//   replay      type "replay" (or press BOOT): runs the 8.4 days of REDD
//               house 3 stored in flash as fast as it can and prints every
//               event plus timing. Run host/train.py first to make
//               model_data.h and replay_data.h.
//   live        send one reading per line, "W 812.5", at the rate your
//               meter gives them (about every 3 s, like the training data).
//               Each finished on/off event is printed and the LED shows it
//               for 5 s: blue = fridge, orange = microwave, dim white = other.
// Other commands: "bench" (classifier timing, after a replay), "reset"
// (forget the live history), "info".
//
// Board: ESP32S3 Dev Module, 16 MB flash, PSRAM not needed. No Wi-Fi.
#include <Arduino.h>
#include "nilm_core.h"
#include "model_data.h"
#include "replay_data.h"

struct Timing {
  uint64_t sum = 0;
  uint32_t max = 0, n = 0;
  void add(uint32_t us) {
    sum += us;
    n++;
    if (us > max) max = us;
  }
};

#define LED_PIN 48
#define BUTTON_PIN 0
#define LED_LEVEL 40  // 0-255; set 0 for a dark bedroom

static nilm_t live;
static nilm_t rep;  // separate state so a replay doesn't disturb live data
static uint32_t ledUntil = 0;
static char line[64];
static int lineLen = 0;
static nilm_event_t benchEv;  // last event of the replay, reused by "bench"
static bool haveBench = false;

static inline uint32_t fnv(const uint32_t *x, int n) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < n; i++)
    for (int b = 0; b < 4; b++) h = (h ^ ((x[i] >> (8 * b)) & 0xff)) * 16777619u;
  return h;
}

static void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

// classify one event with both models; print the line the desktop also prints
static int classify(const nilm_event_t *e, long n, Timing *t2, Timing *t3) {
  uint32_t x[NILM_WORDS];
  int v2[2], v3[3];
  uint32_t a = micros();
  nilm_booleanise(&TM2, e->feat, x);
  int p2 = nilm_tm_predict(&TM2, x, v2);
  uint32_t b = micros();
  uint32_t h2 = fnv(x, NILM_WORDS);
  uint32_t c = micros();
  nilm_booleanise(&TM3, e->feat, x);
  int p3 = nilm_tm_predict(&TM3, x, v3);
  uint32_t d = micros();
  uint32_t h3 = fnv(x, NILM_WORDS);
  if (t2) t2->add(b - a);
  if (t3) t3->add(d - c);
  Serial.printf("E %ld %ld %ld %.1f %.1f %08lx %d %d %d %08lx %d %d %d %d\n", n, (long)e->start,
                (long)e->end, e->pos, e->neg, (unsigned long)h2, p2, v2[0], v2[1],
                (unsigned long)h3, p3, v3[0], v3[1], v3[2]);
  return p3;
}

static void replay() {
  Serial.printf("REPLAY start %d samples\n", REPLAY_N);
  nilm_init(&rep);
  Timing push, tm2, tm3;
  long nEv = 0;
  uint32_t wall = millis();
  for (int i = 0; i < REPLAY_N; i++) {
    float w = REPLAY[i] * 0.25f;
    uint32_t a = micros();
    int k = nilm_push(&rep, w);
    push.add(micros() - a);
    for (int j = 0; j < k; j++) {
      classify(nilm_event(&rep, j), nEv++, &tm2, &tm3);
      benchEv = *nilm_event(&rep, j);
      haveBench = true;
    }
    if ((i & 0x3fff) == 0) delay(1);  // let the idle task feed the watchdog
  }
  wall = millis() - wall;
  Serial.printf("REPLAY done samples %d edges %u pairs %u dropped %u events %ld\n", REPLAY_N,
                rep.n_edges, rep.n_pairs, rep.n_dropped, nEv);
  Serial.printf("TIME push avg %.2f us max %u us (includes pairing + features)\n",
                (double)push.sum / push.n, push.max);
  Serial.printf("TIME tm2 avg %.1f us max %u us over %u events\n", (double)tm2.sum / tm2.n, tm2.max,
                tm2.n);
  Serial.printf("TIME tm3 avg %.1f us max %u us over %u events\n", (double)tm3.sum / tm3.n, tm3.max,
                tm3.n);
  Serial.printf("TIME wall %u ms (with printing)\n", wall);
}

static long liveEvents = 0;

// time 1000 classifications of one event: model read from flash, then from RAM
static void benchModel(const char *name, const nilm_tm_t *m) {
  uint32_t x[NILM_WORDS];
  int v[3];
  const int N = 1000;
  uint32_t a = micros();
  for (int i = 0; i < N; i++) nilm_booleanise(m, benchEv.feat, x);
  uint32_t b = micros();
  volatile int p = 0;
  for (int i = 0; i < N; i++) p += nilm_tm_predict(m, x, v);
  uint32_t c = micros();
  Serial.printf("BENCH %s booleanise %.1f us, clauses %.1f us\n", name, (b - a) / (double)N,
                (c - b) / (double)N);
}

static void bench() {
  if (!haveBench) {
    Serial.println("run replay first");
    return;
  }
  benchModel("TM2 flash", &TM2);
  benchModel("TM3 flash", &TM3);
  double *c2 = (double *)malloc(sizeof(TM2_CUTS)), *c3 = (double *)malloc(sizeof(TM3_CUTS));
  uint32_t *m2 = (uint32_t *)malloc(sizeof(TM2_MASKS)), *m3 = (uint32_t *)malloc(sizeof(TM3_MASKS));
  if (!c2 || !c3 || !m2 || !m3) {
    Serial.println("no RAM for copies");
  } else {
    memcpy(c2, TM2_CUTS, sizeof(TM2_CUTS));
    memcpy(c3, TM3_CUTS, sizeof(TM3_CUTS));
    memcpy(m2, TM2_MASKS, sizeof(TM2_MASKS));
    memcpy(m3, TM3_MASKS, sizeof(TM3_MASKS));
    nilm_tm_t r2 = TM2, r3 = TM3;
    r2.cuts = c2; r2.masks = m2;
    r3.cuts = c3; r3.masks = m3;
    benchModel("TM2 RAM", &r2);
    benchModel("TM3 RAM", &r3);
  }
  free(c2); free(c3); free(m2); free(m3);
}

static void liveReading(float w) {
  int k = nilm_push(&live, w);
  for (int j = 0; j < k; j++) {
    int p = classify(nilm_event(&live, j), liveEvents++, nullptr, nullptr);
    const nilm_event_t *e = nilm_event(&live, j);
    Serial.printf("EVENT %s +%.0f W for %ld samples\n", TM3_NAMES[p], e->pos,
                  (long)(e->end - e->start));
    if (p == 0) led(0, 0, LED_LEVEL);
    else if (p == 1) led(LED_LEVEL, LED_LEVEL / 3, 0);
    else led(LED_LEVEL / 4, LED_LEVEL / 4, LED_LEVEL / 4);
    ledUntil = millis() + 5000;
  }
}

static void info() {
  Serial.printf("appliance_spotter: TM2 %s/%s, TM3 %s/%s/%s, %d clauses per class\n", TM2_NAMES[0],
                TM2_NAMES[1], TM3_NAMES[0], TM3_NAMES[1], TM3_NAMES[2], TM3.n_clause);
  Serial.printf("model bytes: TM2 %u masks + %u cuts, TM3 %u masks + %u cuts; replay %u bytes\n",
                (unsigned)sizeof(TM2_MASKS), (unsigned)sizeof(TM2_CUTS), (unsigned)sizeof(TM3_MASKS),
                (unsigned)sizeof(TM3_CUTS), (unsigned)sizeof(REPLAY));
  Serial.printf("state %u bytes, live samples %ld, free heap %u\n", (unsigned)sizeof(nilm_t),
                (long)live.t, ESP.getFreeHeap());
}

static void command(char *s) {
  if (s[0] == 'W' && s[1] == ' ') {
    liveReading(strtof(s + 2, nullptr));
  } else if (!strcmp(s, "replay")) {
    replay();
  } else if (!strcmp(s, "bench")) {
    bench();
  } else if (!strcmp(s, "reset")) {
    nilm_init(&live);
    liveEvents = 0;
    Serial.println("OK reset");
  } else if (!strcmp(s, "info")) {
    info();
  } else if (s[0]) {
    Serial.println("? commands: W <watts> | replay | bench | reset | info");
  }
}

void setup() {
  Serial.setRxBufferSize(16384);  // room for readings while an event is worked out
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  led(0, 0, 0);
  nilm_init(&live);
  delay(300);
  Serial.println();
  Serial.println("appliance_spotter ready");
  info();
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line[lineLen] = 0;
      command(line);
      lineLen = 0;
    } else if (lineLen < (int)sizeof(line) - 1) {
      line[lineLen++] = c;
    }
  }
  if (digitalRead(BUTTON_PIN) == LOW) {
    delay(30);
    if (digitalRead(BUTTON_PIN) == LOW) {
      replay();
      while (digitalRead(BUTTON_PIN) == LOW) delay(10);
    }
  }
  if (ledUntil && (int32_t)(millis() - ledUntil) >= 0) {
    led(0, 0, 0);
    ledUntil = 0;
  }
}
