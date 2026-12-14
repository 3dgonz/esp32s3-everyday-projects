// Wi-Fi CSI motion / presence sensor for an ESP32-S3 board. No extra sensor: the board
// pings your router about 50 times a second, reads the Channel State Information (CSI)
// of each reply, and watches how much the 52 subcarrier amplitudes wobble.
// Method: rolling variance of CSI amplitude (window W = 20 packets), after
// Gad et al. 2026, "WiFi Sensing-Based Human Activity Recognition for Smart Home
// Applications Using Commodity Access Points". The detector on top (calibrate an empty
// room, then threshold) is our simplification; the paper trains classifiers instead.
//
// LED: blue = calibrating (leave the room), dim green = still, red = motion,
//      purple flash = no CSI packets (check Wi-Fi).
// BOOT button: recalibrate. Serial (115200): score/threshold lines for the Serial Plotter.
#include <WiFi.h>
#include "esp_wifi.h"
#include "ping/ping_sock.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const int LED_PIN = 48;
const int BUTTON_PIN = 0;
const int PING_INTERVAL_MS = 20;      // ~50 packets/s from the router
const int W = 20;                     // rolling-variance window in packets (paper default)
const int NSC = 52;                   // LLTF subcarriers kept: -26..-1 and +1..+26
const unsigned long REPORT_MS = 250;  // one score every 250 ms
const unsigned long CALIBRATE_MS = 30000;
const float K_SIGMA = 6.0f;           // threshold = baseline mean + K * baseline std
const float MIN_RATIO = 1.8f;         // ...but never below 1.8x the baseline mean
const unsigned long HOLD_MS = 20000;  // stay "motion" this long after the last trigger

// ---- rolling variance state (written in the Wi-Fi task) ----
static float ring[W][NSC];
static float s1[NSC], s2[NSC];
static int ringPos = 0, ringFill = 0, sinceResum = 0;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static double scoreSum = 0; static uint32_t scoreCount = 0, packetCount = 0;
static uint8_t apMac[6];

static void resum() {  // rebuild the sums now and then so float rounding can't drift
  for (int k = 0; k < NSC; k++) { s1[k] = s2[k] = 0; }
  for (int i = 0; i < ringFill; i++)
    for (int k = 0; k < NSC; k++) { s1[k] += ring[i][k]; s2[k] += ring[i][k] * ring[i][k]; }
}

static void csiCallback(void*, wifi_csi_info_t* info) {
  if (!info || !info->buf || info->len < 128) return;
  if (memcmp(info->mac, apMac, 6) != 0) return;  // only packets sent by our router

  // LLTF buffer: 64 subcarriers, 2 bytes each (imaginary, real), order 0..31 then -32..-1.
  float amp[NSC]; int n = 0; float mean = 0;
  for (int idx = 0; idx < 64; idx++) {
    bool keep = (idx >= 1 && idx <= 26) || (idx >= 38 && idx <= 63);
    if (!keep) continue;
    int src = (info->first_word_invalid && idx < 2) ? 2 : idx;  // first 4 bytes may be junk
    float im = info->buf[2 * src], re = info->buf[2 * src + 1];
    amp[n] = sqrtf(re * re + im * im); mean += amp[n]; n++;
  }
  mean /= NSC;
  if (mean < 1.0f) return;
  for (int k = 0; k < NSC; k++) amp[k] /= mean;  // cancel automatic gain changes (our addition)

  float* slot = ring[ringPos];
  for (int k = 0; k < NSC; k++) {
    if (ringFill == W) { s1[k] -= slot[k]; s2[k] -= slot[k] * slot[k]; }
    slot[k] = amp[k]; s1[k] += amp[k]; s2[k] += amp[k] * amp[k];
  }
  ringPos = (ringPos + 1) % W;
  if (ringFill < W) ringFill++;
  if (++sinceResum >= 500) { resum(); sinceResum = 0; }

  portENTER_CRITICAL(&mux);
  packetCount++;
  if (ringFill == W) {
    float v = 0;
    for (int k = 0; k < NSC; k++) { float m = s1[k] / W; float var = s2[k] / W - m * m; v += var > 0 ? var : 0; }
    scoreSum += 1000.0f * v / NSC;  // mean variance across subcarriers, x1000 for readability
    scoreCount++;
  }
  portEXIT_CRITICAL(&mux);
}

// ---- traffic: endless ping to the router so it keeps sending us packets ----
esp_ping_handle_t pinger = nullptr;
void startPing() {
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  IPAddress gw = WiFi.gatewayIP();
  ip_addr_t target = {}; IP_ADDR4(&target, gw[0], gw[1], gw[2], gw[3]);
  cfg.target_addr = target; cfg.count = ESP_PING_COUNT_INFINITE;
  cfg.interval_ms = PING_INTERVAL_MS; cfg.timeout_ms = 1000; cfg.data_size = 16;
  esp_ping_callbacks_t cb = {};
  if (esp_ping_new_session(&cfg, &cb, &pinger) == ESP_OK) esp_ping_start(pinger);
}

void startCsi() {
  memcpy(apMac, WiFi.BSSID(), 6);
  wifi_csi_config_t c = {};
  c.lltf_en = true; c.htltf_en = false; c.stbc_htltf2_en = false;
  c.ltf_merge_en = false; c.channel_filter_en = false; c.manu_scale = false; c.shift = 0;
  ESP_ERROR_CHECK(esp_wifi_set_csi_config(&c));
  ESP_ERROR_CHECK(esp_wifi_set_csi_rx_cb(csiCallback, nullptr));
  ESP_ERROR_CHECK(esp_wifi_set_csi(true));
}

// ---- detector ----
enum State { CALIBRATING, STILL, MOTION };
State state = CALIBRATING;
unsigned long calStart = 0, lastReport = 0, lastTrigger = 0;
double calSum = 0, calSq = 0; int calN = 0, above = 0;
float baseMean = 0, baseStd = 0, threshold = 0;

void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

void beginCalibration() {
  state = CALIBRATING; calStart = millis(); calSum = calSq = 0; calN = 0; above = 0;
  led(0, 0, 40);
  Serial.println("# Calibrating for 30 s: leave the room and keep still things still.");
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  led(0, 0, 40);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // power save would batch packets and starve the CSI stream
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("# Connecting to Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) { delay(300); Serial.print('.'); }
  Serial.printf("\n# Connected, channel %d, RSSI %d dBm\n", WiFi.channel(), WiFi.RSSI());
  startCsi();
  startPing();
  delay(1000);
  beginCalibration();
}

void loop() {
  if (digitalRead(BUTTON_PIN) == LOW) { delay(30); if (digitalRead(BUTTON_PIN) == LOW) { beginCalibration(); while (digitalRead(BUTTON_PIN) == LOW) delay(10); } }
  if (millis() - lastReport < REPORT_MS) { delay(5); return; }
  lastReport = millis();

  double sum; uint32_t cnt, pkts;
  portENTER_CRITICAL(&mux);
  sum = scoreSum; cnt = scoreCount; pkts = packetCount;
  scoreSum = 0; scoreCount = 0; packetCount = 0;
  portEXIT_CRITICAL(&mux);
  float pps = pkts * 1000.0f / REPORT_MS;

  if (cnt == 0) {  // no CSI from the router
    led((millis() / 250) % 2 ? 30 : 0, 0, (millis() / 250) % 2 ? 30 : 0);
    Serial.printf("# no CSI packets (pps %.0f)\n", pps);
    return;
  }
  float score = sum / cnt;

  if (state == CALIBRATING) {
    calSum += score; calSq += score * score; calN++;
    if (millis() - calStart >= CALIBRATE_MS && calN >= 20) {
      baseMean = calSum / calN;
      baseStd = sqrt(max(0.0, calSq / calN - (double)baseMean * baseMean));
      threshold = max(baseMean + K_SIGMA * baseStd, baseMean * MIN_RATIO);
      state = STILL;
      Serial.printf("# Baseline mean %.3f, std %.3f -> threshold %.3f\n", baseMean, baseStd, threshold);
    }
  } else {
    above = score > threshold ? above + 1 : 0;
    if (above >= 2) lastTrigger = millis();  // two reports in a row (0.5 s) above threshold
    state = (lastTrigger && millis() - lastTrigger < HOLD_MS) ? MOTION : STILL;
    if (state == MOTION) led(60, 0, 0); else led(0, 8, 0);
  }
  Serial.printf("score:%.3f,threshold:%.3f,pps:%.0f,motion:%d\n", score,
                state == CALIBRATING ? 0.0f : threshold, pps, state == MOTION ? 1 : 0);
}
