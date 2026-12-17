// train_on_board - train a small image classifier ON the ESP32-S3, no PC, no cloud.
//
// A two-layer CNN (20,595 weights) learns to tell three things apart from
// 81 photos stored in flash, using Adam and backpropagation running on the
// board. 20 passes over the photos is one "run".
//
// Reproduces the training part of J. Ellis, "On-Device Vision Training,
// Deployment, and Inference on a Thumb-Sized Microcontroller",
// arXiv:2604.23012 (2026), on a board with no camera or SD card:
// the paper's photos are baked into dataset.h instead.
//
// Board: ESP32S3 Dev Module, Flash 16MB, PSRAM "OPI PSRAM",
//        Partition "16M Flash (3MB APP/9.9MB FATFS)". No Wi-Fi, no secrets.h.
// Serial monitor at 115200:  t = train one more run   v = test on held-out photos
//                            i = time one prediction   r = forget everything
// BOOT button = train one more run.
// LED (GPIO48): blue flicker = training, green = finished, off = idle.
//
// MIT licence. 3DGo, 2026. https://3dgo.co.nz/blog/esp32-s3-on-device-cnn-training/

#include <FFat.h>
#include <esp_heap_caps.h>
#include "dataset.h"      // must come before tinycnn.h (sets CNN_CLASSES)
#include "tinycnn.h"

#define LED_PIN 48
#define BUTTON_PIN 0
#define EPOCHS_PER_RUN 20
#define BATCH_SIZE 6
#define SEED 2026               // change for a different random start
#define WEIGHTS_FILE "/weights.bin"

// Where the per-pixel work buffers live. 1 = fast internal RAM (default),
// 0 = everything in PSRAM, as a board with little free internal RAM would need.
#ifndef HOT_IN_INTERNAL_RAM
#define HOT_IN_INTERNAL_RAM 1
#endif

TinyCnn net;
int order[TRAIN_COUNT];
int runsDone = 0;
bool fsOk = false;

void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

void saveWeights() {
  if (!fsOk) return;
  File f = FFat.open(WEIGHTS_FILE, FILE_WRITE);
  if (!f) { Serial.println("could not open weights file for writing"); return; }
  uint32_t head[2] = {CNN_PARAMS, (uint32_t)runsDone};
  f.write((uint8_t *)head, sizeof(head));
  f.write((uint8_t *)net.w, CNN_PARAMS * sizeof(float));
  f.close();
  Serial.printf("saved %d weights to flash (%u bytes)\n", CNN_PARAMS, (unsigned)(CNN_PARAMS * sizeof(float)));
}

bool loadWeights() {
  if (!fsOk || !FFat.exists(WEIGHTS_FILE)) return false;
  File f = FFat.open(WEIGHTS_FILE, FILE_READ);
  uint32_t head[2];
  bool ok = f && f.read((uint8_t *)head, sizeof(head)) == sizeof(head) && head[0] == CNN_PARAMS &&
            f.read((uint8_t *)net.w, CNN_PARAMS * sizeof(float)) == CNN_PARAMS * sizeof(float);
  if (f) f.close();
  if (ok) runsDone = head[1];
  return ok;
}

void tick(int batch) { led(0, 0, batch & 1 ? 24 : 2); }

void report(const char *name, const uint8_t *x, const uint8_t *y, int count) {
  int confusion[CNN_CLASSES][CNN_CLASSES] = {};
  CnnStats s = cnn_evaluate(net, x, y, count, confusion);
  Serial.printf("%s: %d/%d correct (%.1f%%), loss %.4f\n", name, s.correct, s.count, 100.0f * s.correct / s.count, s.loss);
  for (int t = 0; t < CNN_CLASSES; t++) {
    Serial.printf("  %-8s ->", CLASS_NAMES[t]);
    for (int p = 0; p < CNN_CLASSES; p++) Serial.printf(" %s:%d", CLASS_NAMES[p], confusion[t][p]);
    Serial.println();
  }
}

void trainRun() {
  Serial.printf("\n=== run %d: %d epochs, batch %d, %d photos ===\n", runsDone + 1, EPOCHS_PER_RUN, BATCH_SIZE, TRAIN_COUNT);
  cnn_reset_optimizer(net);
  int step = 0;
  uint32_t t0 = millis();
  for (int epoch = 1; epoch <= EPOCHS_PER_RUN; epoch++) {
    uint32_t e0 = millis();
    CnnStats s = cnn_train_epoch(net, TRAIN_X, TRAIN_Y, TRAIN_COUNT, BATCH_SIZE, order, &step, tick);
    Serial.printf("epoch %2d  loss %.4f  train %d/%d  %lu ms\n", epoch, s.loss, s.correct, s.count, (unsigned long)(millis() - e0));
  }
  uint32_t ms = millis() - t0;
  runsDone++;
  Serial.printf("run %d finished in %.1f s (%.0f ms per photo)\n", runsDone, ms / 1000.0f, (float)ms / (EPOCHS_PER_RUN * TRAIN_COUNT));
  report("training photos", TRAIN_X, TRAIN_Y, TRAIN_COUNT);
  report("held-out photos", VAL_X, VAL_Y, VAL_COUNT);
  saveWeights();
  led(0, 24, 0);
}

void timeInference() {
  const int reps = 50;
  uint32_t t0 = micros();
  int pred = 0;
  for (int i = 0; i < reps; i++) {
    cnn_load_image(net, VAL_X + (size_t)(i % VAL_COUNT) * CNN_PIXELS);
    pred = cnn_forward(net);
  }
  float ms = (micros() - t0) / 1000.0f / reps;
  Serial.printf("one prediction: %.1f ms (%.0f per second), last answer %s\n", ms, 1000.0f / ms, CLASS_NAMES[pred]);
}

void forget() {
  cnn_init(net, SEED);
  runsDone = 0;
  if (fsOk && FFat.exists(WEIGHTS_FILE)) FFat.remove(WEIGHTS_FILE);
  Serial.println("weights reset to random, saved file removed");
  led(0, 0, 0);
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  led(0, 0, 0);
  delay(500);
  Serial.println("\ntrain_on_board: CNN training on the ESP32-S3");

  if (!psramFound()) {
    Serial.println("No PSRAM found. Set Tools > PSRAM > OPI PSRAM and upload again.");
    while (true) { led(24, 0, 0); delay(300); led(0, 0, 0); delay(300); }
  }
  void *cold = heap_caps_malloc(cnn_cold_bytes(), MALLOC_CAP_SPIRAM);
  void *hot = heap_caps_malloc(cnn_hot_bytes(), HOT_IN_INTERNAL_RAM ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM);
  if (!cold || !hot) {
    Serial.println("Out of memory.");
    while (true) { led(24, 0, 0); delay(300); led(0, 0, 0); delay(300); }
  }
  cnn_attach(net, cold, hot);
  Serial.printf("%d weights. Optimizer buffers %u KB in PSRAM, work buffers %u KB in %s.\n", CNN_PARAMS,
                (unsigned)(cnn_cold_bytes() / 1024), (unsigned)(cnn_hot_bytes() / 1024),
                HOT_IN_INTERNAL_RAM ? "internal RAM" : "PSRAM");
  Serial.printf("free now: internal %u KB, PSRAM %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

  fsOk = FFat.begin(true);          // formats the FAT partition on first use
  if (!fsOk) Serial.println("FAT partition not available: weights will not survive a reset");

  cnn_init(net, SEED);
  if (loadWeights()) {
    Serial.printf("loaded weights from flash (%d run%s so far)\n", runsDone, runsDone == 1 ? "" : "s");
    report("held-out photos", VAL_X, VAL_Y, VAL_COUNT);
    led(0, 24, 0);
  } else {
    Serial.println("no saved weights: starting from random and training now");
    report("held-out photos (untrained)", VAL_X, VAL_Y, VAL_COUNT);
    trainRun();
  }
  Serial.println("keys: t = train another run, v = test, i = time a prediction, r = forget. BOOT = train.");
}

void loop() {
  char c = Serial.available() ? Serial.read() : 0;
  if (digitalRead(BUTTON_PIN) == LOW) {
    delay(30);
    if (digitalRead(BUTTON_PIN) == LOW) {
      while (digitalRead(BUTTON_PIN) == LOW) delay(10);
      c = 't';
    }
  }
  if (c == 't') trainRun();
  else if (c == 'v') { report("training photos", TRAIN_X, TRAIN_Y, TRAIN_COUNT); report("held-out photos", VAL_X, VAL_Y, VAL_COUNT); }
  else if (c == 'i') timeInference();
  else if (c == 'r') forget();
  delay(10);
}
