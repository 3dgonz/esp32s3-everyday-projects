// simd_pixels - your first SIMD assembly on the ESP32-S3.
//
// Runs three greyscale image loops (threshold, brighten, frame difference for
// motion detection) two ways: plain C, and hand-written SIMD that handles 16
// pixels per instruction. It checks both give identical results, then times
// them on a QVGA (320x240) frame in internal RAM and in PSRAM.
//
// No Wi-Fi, no camera, no extra parts. Results print at 115200 baud.
// LED: blue = running, green = every check passed, red = a mismatch.
//
// Board: ESP32S3 Dev Module, Flash 16MB, PSRAM "OPI PSRAM".
// Idea from shraiwi's "SIMD-accelerated computer vision on a $2 microcontroller".

#include "simd_pixels.h"

#define LED_PIN 48
#define W 320
#define H 240
#define N (W * H)
#define RUNS 200

// ---- plain C versions: what you'd normally write ---------------------------
#define O2 __attribute__((optimize("O2"), noinline))

O2 void c_threshold(const uint8_t *s, uint8_t *d, size_t n, uint8_t thr) {
  for (size_t i = 0; i < n; i++) d[i] = s[i] > thr ? 255 : 0;
}
O2 void c_brighten(const uint8_t *s, uint8_t *d, size_t n, uint8_t amt) {
  for (size_t i = 0; i < n; i++) { int v = s[i] + amt; d[i] = v > 255 ? 255 : v; }
}
O2 uint32_t c_diff_count(const uint8_t *a, const uint8_t *b, size_t n, uint8_t thr) {
  uint32_t c = 0;
  for (size_t i = 0; i < n; i++) { int v = a[i] - b[i]; if (v < 0) v = -v; if (v > thr) c++; }
  return c;
}

// ---- test frames -----------------------------------------------------------
static uint32_t rng = 0x3D60C0DE;
static inline uint32_t rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

// A soft gradient with sensor-style noise, plus a bright 60x80 "person" at x.
void makeFrame(uint8_t *f, int personX) {
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      int v = 40 + (x * 120) / W + (y * 60) / H + (int)(rnd() % 7) - 3;
      if (x >= personX && x < personX + 60 && y >= 100 && y < 180) v += 70;
      f[y * W + x] = v > 255 ? 255 : v;
    }
}

void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

// ---- correctness: SIMD must match C exactly --------------------------------
bool selfTest() {
  const size_t n = 4096 + 5;                 // odd length exercises the C tail
  uint8_t *a = simd_alloc(n), *b = simd_alloc(n), *o1 = simd_alloc(n), *o2 = simd_alloc(n);
  if (!a || !b || !o1 || !o2) { Serial.println("self-test: out of memory"); return false; }
  for (size_t i = 0; i < n; i++) { a[i] = rnd(); b[i] = rnd(); }
  for (int i = 0; i < 256; i++) { a[i] = i; b[i] = 255 - i; }   // every value, both ends
  long bad = 0;
  for (int t = 0; t < 256; t++) {
    c_threshold(a, o1, n, t); simd_threshold(a, o2, n, t);
    if (memcmp(o1, o2, n)) bad++;
    c_brighten(a, o1, n, t); simd_brighten(a, o2, n, t);
    if (memcmp(o1, o2, n)) bad++;
    if (c_diff_count(a, b, n, t) != simd_diff_count(a, b, n, t)) bad++;
  }
  free(a); free(b); free(o1); free(o2);
  Serial.printf("self-test: 768 comparisons (3 functions x 256 settings), %ld mismatches\n", bad);
  return bad == 0;
}

// ---- timing ----------------------------------------------------------------
volatile uint32_t sink;

void report(const char *name, int64_t usC, int64_t usS) {
  float msC = usC / 1000.0f / RUNS, msS = usS / 1000.0f / RUNS;
  Serial.printf("  %-11s C %6.3f ms (%5.1f MP/s)   SIMD %6.3f ms (%6.1f MP/s)   %4.1fx\n",
                name, msC, N / 1e6f / (msC / 1000), msS, N / 1e6f / (msS / 1000), msC / msS);
}

bool bench(bool psram) {
  uint8_t *a = simd_alloc(N, psram), *b = simd_alloc(N, psram), *o = simd_alloc(N, psram);
  if (!a || !b || !o) { Serial.printf("%s: allocation failed\n", psram ? "PSRAM" : "internal RAM"); return false; }
  makeFrame(a, 80);
  makeFrame(b, 110);                          // the "person" moved 30 pixels
  Serial.printf("%s, %dx%d greyscale, average of %d runs:\n", psram ? "PSRAM" : "Internal RAM", W, H, RUNS);

  int64_t t0, tc, ts;
  t0 = esp_timer_get_time(); for (int i = 0; i < RUNS; i++) c_threshold(a, o, N, 128);    tc = esp_timer_get_time() - t0;
  t0 = esp_timer_get_time(); for (int i = 0; i < RUNS; i++) simd_threshold(a, o, N, 128); ts = esp_timer_get_time() - t0;
  report("threshold", tc, ts);

  t0 = esp_timer_get_time(); for (int i = 0; i < RUNS; i++) c_brighten(a, o, N, 40);      tc = esp_timer_get_time() - t0;
  t0 = esp_timer_get_time(); for (int i = 0; i < RUNS; i++) simd_brighten(a, o, N, 40);   ts = esp_timer_get_time() - t0;
  report("brighten", tc, ts);

  uint32_t nc = 0, ns = 0;
  t0 = esp_timer_get_time(); for (int i = 0; i < RUNS; i++) sink = nc = c_diff_count(a, b, N, 25);    tc = esp_timer_get_time() - t0;
  t0 = esp_timer_get_time(); for (int i = 0; i < RUNS; i++) sink = ns = simd_diff_count(a, b, N, 25); ts = esp_timer_get_time() - t0;
  report("frame diff", tc, ts);
  Serial.printf("  changed pixels: C %lu, SIMD %lu (%.1f%% of the frame)\n",
                (unsigned long)nc, (unsigned long)ns, 100.0f * ns / N);
  free(a); free(b); free(o);
  return nc == ns;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  led(0, 0, 40);
  Serial.printf("\nsimd_pixels on %s, %lu MHz, PSRAM %lu bytes\n",
                ESP.getChipModel(), (unsigned long)getCpuFrequencyMhz(), (unsigned long)ESP.getPsramSize());
  bool ok = selfTest();
  ok &= bench(false);
  if (ESP.getPsramSize()) ok &= bench(true);
  Serial.println(ok ? "ALL CHECKS PASSED" : "MISMATCH - see above");
  if (ok) led(0, 40, 0); else led(40, 0, 0);
}

void loop() { delay(1000); }
