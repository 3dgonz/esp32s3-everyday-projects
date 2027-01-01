// machine_sound_monitor - an ESP32-S3 that learns what your pump (or fan, or any
// steady machine) normally sounds like and lights red when it starts sounding wrong.
//
// Method: R. Zewail, Y. Ehab, K. Ali, A. Mahrous, M. Awad, B. Mokhtar,
// "On-Edge Acoustic Continual Anomaly Detection: A Cross-Platform Comparative Study",
// arXiv:2611.15465 (2026): 1 s log spectrogram -> small int8 encoder -> distance to a
// "normal" prototype learned on the spot -> alarm after 3 unusual seconds in a row.
// Our changes, explained in README.md: the encoder is trained so it cannot collapse
// (the paper's loss as written does), and the threshold is set from 30 s of the
// machine itself instead of a fixed 0.7.
//
// Hardware: YD-ESP32-23 (ESP32-S3 N16R8) + INMP441 I2S microphone.
//   INMP441 VDD -> 3V3, GND -> GND, L/R -> GND (left channel),
//   SCK -> GPIO5, WS -> GPIO6, SD -> GPIO7 (the paper's pins).
// Board: "ESP32S3 Dev Module", USB CDC On Boot: Disabled (output on the COM port).
//
// Use: put the mic near the machine, start the machine, power the board. With nothing
// saved it learns for 30 s (blue), checks for 30 s (cyan), then watches (dim green).
// Amber = this second sounded unusual; red = 3 unusual seconds in a row.
// When the machine stops (much quieter than while learning) the LED goes off and
// nothing is scored, so a pump switching off is not an alarm.
// Press BOOT to learn again (do it whenever you move the mic or the machine changes).
// The learned profile is kept in flash, so a power cut doesn't lose it.

#include <ESP_I2S.h>
#include <Preferences.h>
#include "freertos/stream_buffer.h"
#include "msm_dsp.h"
#include "msm_model.h"

#define PIN_I2S_SCK 5
#define PIN_I2S_WS 6
#define PIN_I2S_SD 7
#define PIN_BOOT 0
#define PIN_LED 48            // the board's RGB LED
#define LED_BRIGHTNESS 24     // 0-255; set 0 to keep the LED dark
#define TAU_FACTOR 1.5f       // threshold = 1.5 x the largest distance seen while checking
#define CONTINUAL 0           // 1: let normal-sounding seconds nudge the profile (paper eq. 6)
#define SAMPLE_SHIFT 16       // 32-bit I2S word -> 16-bit sample; 14 = 4x gain, 12 = 16x

I2SClass i2s;
Preferences prefs;
static StreamBufferHandle_t audio;
static int16_t pcm[MSM_RATE];
static float feat[MSM_FEATURES], emb[MSM_EMBED];
static msm_monitor mon;
static volatile bool relearn = false;
static uint32_t window = 0;

static void IRAM_ATTR boot_pressed() { relearn = true; }

// Reads the microphone without gaps while loop() is busy with the maths.
static void mic_task(void *) {
  static int32_t raw[256];
  static int16_t s16[256];
  for (;;) {
    size_t got = i2s.readBytes((char *)raw, sizeof(raw));
    size_t n = got / 4;
    for (size_t i = 0; i < n; i++) {
      int32_t v = raw[i] >> SAMPLE_SHIFT;
      s16[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
    }
    if (n) xStreamBufferSend(audio, s16, n * 2, portMAX_DELAY);
  }
}

static void led(uint8_t r, uint8_t g, uint8_t b) {
  rgbLedWrite(PIN_LED, (uint16_t)r * LED_BRIGHTNESS / 255, (uint16_t)g * LED_BRIGHTNESS / 255,
              (uint16_t)b * LED_BRIGHTNESS / 255);
}

static void save_profile() {
  prefs.putBytes("proto", mon.det.proto, sizeof(mon.det.proto));
  prefs.putFloat("tau", mon.det.tau);
  prefs.putFloat("quiet", mon.quiet);
}

static bool load_profile() {
  if (prefs.getBytesLength("proto") != sizeof(mon.det.proto)) return false;
  msm_monitor_start(&mon, TAU_FACTOR, CONTINUAL);
  prefs.getBytes("proto", mon.det.proto, sizeof(mon.det.proto));
  mon.det.tau = prefs.getFloat("tau", 0.0f);
  mon.quiet = prefs.getFloat("quiet", 0.0f);
  mon.det.learned = MSM_LEARN_WINDOWS;
  mon.phase = MSM_MONITORING;
  return mon.det.tau > 0.0f;
}

static void start_learning() {
  prefs.remove("proto");
  prefs.remove("tau");
  prefs.remove("quiet");
  msm_monitor_start(&mon, TAU_FACTOR, CONTINUAL);
  Serial.println("Learning: keep the machine running normally for the next 60 s.");
}

void setup() {
  Serial.begin(115200);
  led(0, 0, 0);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_BOOT), boot_pressed, FALLING);
  prefs.begin("msm", false);
  Serial.println("\nMachine sound monitor (arXiv:2611.15465, 3DGo build)");
  if (load_profile()) Serial.printf("Saved profile loaded, tau=%.6f. Press BOOT to learn again.\n", mon.det.tau);
  else start_learning();

  audio = xStreamBufferCreate(3 * sizeof(pcm), 1);
  i2s.setPins(PIN_I2S_SCK, PIN_I2S_WS, -1, PIN_I2S_SD);
  if (!i2s.begin(I2S_MODE_STD, MSM_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT)) {
    Serial.println("I2S start failed: check the microphone wiring.");
    for (;;) { led(255, 0, 0); delay(200); led(0, 0, 0); delay(200); }
  }
  xTaskCreatePinnedToCore(mic_task, "mic", 4096, nullptr, 5, nullptr, 0);
}

void loop() {
  size_t have = 0;
  while (have < sizeof(pcm))
    have += xStreamBufferReceive(audio, (uint8_t *)pcm + have, sizeof(pcm) - have, portMAX_DELAY);

  uint32_t t0 = millis();
  float rms = msm_rms(pcm);
  msm_features(pcm, feat);
  msm_embed(&MSM_MODEL, feat, emb);
  int phase = mon.phase;
  float dist;
  int state = msm_monitor_step(&mon, emb, rms, &dist);
  int alarm = state == MSM_ALARM;
  uint32_t ms = millis() - t0;

  static const char *names[] = {"LEARN", "CHECK", "WATCH"};
  uint32_t db, tb;
  memcpy(&db, &dist, 4);
  memcpy(&tb, &mon.det.tau, 4);
  // First five fields match host/msm_host's "run" output, so the two can be diffed.
  Serial.printf("W %lu %s %08lx %08lx %d  d=%.4f tau=%.4f rms=%.0f %lums\n", (unsigned long)window,
                state == MSM_OFF ? "OFF" : names[phase], (unsigned long)db, (unsigned long)tb, state, dist,
                mon.det.tau, rms, (unsigned long)ms);
  window++;

  if (phase == MSM_CHECKING && mon.phase == MSM_MONITORING) {
    save_profile();
    Serial.printf("Learned. Threshold tau=%.6f. Watching.\n", mon.det.tau);
  }
  if (mon.phase == MSM_LEARNING) led(0, 0, 255);
  else if (mon.phase == MSM_CHECKING) led(0, 160, 255);
  else if (state == MSM_OFF) led(0, 0, 0);
  else if (alarm) led(255, 0, 0);
  else if (mon.det.streak > 0) led(255, 120, 0);
  else led(0, 60, 0);
  if (alarm) Serial.println("ALARM: the machine has sounded unusual for 3 s in a row.");

  if (relearn) {
    delay(50);
    relearn = false;
    start_learning();
  }
}
