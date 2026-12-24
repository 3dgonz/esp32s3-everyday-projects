// garden_birds: names New Zealand garden birds from their calls, on the ESP32-S3 itself.
// After Pyck, Cappelle, De Strycker and Van der Perre, "A Solar-Powered TinyML Node for
// Multi-Species Bird Call Classification over LoRaWAN", arXiv:2612.26533 (2026): PCEN mel
// front-end + 46.8k-parameter INT8 DS-CNN on 3 s clips. Retrained here on CC0 / CC BY
// iNaturalist recordings of 10 NZ species plus a noise class (see host/ and ATTRIBUTION.csv).
//
// Board: ESP32S3 Dev Module, PSRAM OPI, Flash 16MB, partition "16M Flash (3MB APP/9.9MB FATFS)".
// Microphone: INMP441 I2S breakout. SCK -> GPIO5, WS -> GPIO6, SD -> GPIO4, L/R -> GND, VDD -> 3V3.
// No Wi-Fi, no secrets.h. Serial monitor at 115200: type t to rerun the self-test.
#include <Arduino.h>
#include <ESP_I2S.h>
#include "model_data.h"
#include "bird_frontend.h"
#include "bird_model.h"
#include "test_clips.h"

#define LED_PIN 48
#define LED_LEVEL 24          // 0..255; 0 keeps the LED dark
#define I2S_SCK 5
#define I2S_WS 6
#define I2S_SD 4
#define MIC_SHIFT 14          // INMP441 gives 24-bit audio in 32-bit words
#define REPORT_CONF 0.70f     // report a species only at 70 % or more, as in the paper
#define PREROLL (BF_SR / 2)   // keep 0.5 s from before the trigger

static int16_t *clip;         // 3 s to classify
static int16_t *ring;         // pre-roll ring buffer
static float *work, *feat;
static uint8_t *qin, *bufA;
static int8_t *bufB;
static I2SClass i2s;
static bool mic_ok = false;

// LED colour for each class (noise = off)
static const uint8_t COLOURS[BM_N_CLASSES][3] = {
  {0, 0, 255},   {0, 255, 0},   {255, 255, 255}, {0, 255, 160}, {160, 255, 0}, {255, 0, 255},
  {255, 80, 0},  {255, 160, 0}, {255, 0, 40},    {0, 160, 255}, {0, 0, 0}};

static void led(int k) {
  if (k < 0 || LED_LEVEL == 0) { rgbLedWrite(LED_PIN, 0, 0, 0); return; }
  rgbLedWrite(LED_PIN, COLOURS[k][0] * LED_LEVEL / 255, COLOURS[k][1] * LED_LEVEL / 255, COLOURS[k][2] * LED_LEVEL / 255);
}

// Classify clip[]: returns the top class, fills prob[] and logits[], times in microseconds.
static int classify(const int16_t *x, float *prob, float *logits, uint32_t *t_feat, uint32_t *t_model) {
  uint32_t t0 = micros();
  bf_features(x, work, feat);
  uint32_t t1 = micros();
  bm_quant_input(feat, qin);
  bm_run(qin, bufA, bufB, logits);
  uint32_t t2 = micros();
  *t_feat = t1 - t0; *t_model = t2 - t1;
  return bm_softmax_top(logits, prob);
}

static void self_test() {
  Serial.printf("SELFTEST %d clips\n", TC_N);
  int agree = 0, exact = 0;
  for (int i = 0; i < TC_N; i++) {
    float prob[BM_N_CLASSES], logits[BM_N_CLASSES]; uint32_t tf, tm;
    int top = classify(TC_AUDIO[i], prob, logits, &tf, &tm);
    float maxd = 0;
    for (int k = 0; k < BM_N_CLASSES; k++) maxd = fmaxf(maxd, fabsf(logits[k] - TC_LOGITS[i][k]));
    bool same = top == TC_TOP[i];
    agree += same; exact += maxd == 0.0f;
    Serial.printf("clip %d label=%s got=%s %.2f expected=%s maxdiff=%.6g feat_ms=%.1f model_ms=%.1f\n", i,
                  BM_CLASSES[TC_LABEL[i]], BM_CLASSES[top], prob[top], BM_CLASSES[TC_TOP[i]], maxd, tf / 1000.0, tm / 1000.0);
  }
  Serial.printf("SELFTEST done: same top class as desktop %d/%d, identical logits %d/%d\n", agree, TC_N, exact, TC_N);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  led(-1);
  clip = (int16_t *)ps_malloc(BF_N_SAMPLES * 2);
  ring = (int16_t *)ps_malloc(PREROLL * 2);
  work = (float *)ps_malloc(BF_N_SAMPLES * 4);
  feat = (float *)ps_malloc(BF_N_MELS * BF_N_FRAMES * 4);
  qin = (uint8_t *)ps_malloc(BM_H * BM_W);
  bufA = (uint8_t *)ps_malloc(BM_BUF_A);
  bufB = (int8_t *)ps_malloc(BM_BUF_B);
  if (!clip || !ring || !work || !feat || !qin || !bufA || !bufB) {
    Serial.println("ERROR: not enough PSRAM (set Tools > PSRAM to OPI PSRAM)");
    while (true) delay(1000);
  }
  bf_init();
  Serial.printf("garden_birds ready, PSRAM free %u\n", (unsigned)ESP.getFreePsram());
  self_test();
  i2s.setPins(I2S_SCK, I2S_WS, -1, I2S_SD);
  mic_ok = i2s.begin(I2S_MODE_STD, BF_SR, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
  Serial.println(mic_ok ? "microphone started, listening" : "no I2S microphone, self-test only");
}

// Read n samples from the microphone as int16. Returns false on a read error.
static bool mic_read(int16_t *dst, int n) {
  static int32_t raw[256];
  while (n > 0) {
    int k = n < 256 ? n : 256;
    size_t got = i2s.readBytes((char *)raw, k * 4);
    if (got == 0) return false;
    k = got / 4;
    for (int i = 0; i < k; i++) {
      int32_t v = raw[i] >> MIC_SHIFT;
      dst[i] = v > 32767 ? 32767 : (v < -32768 ? -32768 : v);
    }
    dst += k; n -= k;
  }
  return true;
}

void loop() {
  if (Serial.available()) { if (Serial.read() == 't') self_test(); }
  if (!mic_ok) { delay(50); return; }
  // Software trigger, like the paper's first prototype: 0.1 s blocks, fire when a block is
  // well above the slowly tracked background level.
  static int16_t block[BF_SR / 10];
  static float floor_rms = 0; static int ring_pos = 0; static uint32_t blocks = 0;
  if (!mic_read(block, BF_SR / 10)) return;
  double e = 0; long dc = 0;
  for (int i = 0; i < BF_SR / 10; i++) dc += block[i];
  float mean = dc / (float)(BF_SR / 10);
  for (int i = 0; i < BF_SR / 10; i++) { float v = block[i] - mean; e += v * v; }
  float rms = sqrtf(e / (BF_SR / 10));
  blocks++;
  bool fire = blocks > 20 && rms > 3.0f * floor_rms && rms > 30.0f;
  floor_rms = floor_rms == 0 ? rms : (fire ? floor_rms : 0.98f * floor_rms + 0.02f * rms);
  if (!fire) {
    for (int i = 0; i < BF_SR / 10; i++) { ring[ring_pos] = block[i]; ring_pos = (ring_pos + 1) % PREROLL; }
    return;
  }
  // 0.5 s pre-roll + this block + the rest of 3 s
  for (int i = 0; i < PREROLL; i++) clip[i] = ring[(ring_pos + i) % PREROLL];
  memcpy(clip + PREROLL, block, sizeof(block));
  int have = PREROLL + BF_SR / 10;
  if (!mic_read(clip + have, BF_N_SAMPLES - have)) return;
  float prob[BM_N_CLASSES], logits[BM_N_CLASSES]; uint32_t tf, tm;
  int top = classify(clip, prob, logits, &tf, &tm);
  bool bird = top != BM_N_CLASSES - 1 && prob[top] >= REPORT_CONF;
  Serial.printf("%s %s %.2f (level %.0f, floor %.0f, features %lu ms, model %lu ms)\n", bird ? "BIRD" : "skip",
                BM_CLASSES[top], prob[top], rms, floor_rms, tf / 1000, tm / 1000);
  if (bird) { led(top); delay(1500); led(-1); }
  ring_pos = 0; memset(ring, 0, PREROLL * 2);
}
