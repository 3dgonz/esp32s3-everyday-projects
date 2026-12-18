// Quake light for an ESP32-S3 board with an RGB LED on GPIO48 and a small I2C accelerometer.
// Decides on the board whether shaking was an earthquake or just the house, and how strong it was.
// Page at http://quake-light.local/   BOOT button: replay a real GeoNet recording as a test.
// NOT an early warning. It tells you what just happened. If it's shaking: drop, cover, hold.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Wire.h>
#include <time.h>
#include "quake_logic.h"
#include "demo_quake.h"
#include "page.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const int SDA_PIN = 8, SCL_PIN = 9, LED_PIN = 48, BUTTON_PIN = 0, BRIGHT = 40;
const int SHOW_MINUTES = 10;                    // how long the LED shows the last earthquake
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

// ---------- accelerometer: LSM6DSO / LSM6DSOX or MPU-6050, whichever answers ----------
struct Sensor { const char* name; uint8_t addr, firstReg; float gal; bool bigEndian; } sensor = {nullptr, 0, 0, 0, false};

int readReg(uint8_t addr, uint8_t reg) {
  Wire.beginTransmission(addr); Wire.write(reg);
  if (Wire.endTransmission(false) || Wire.requestFrom(addr, (uint8_t)1) != 1) return -1;
  return Wire.read();
}
void writeReg(uint8_t addr, uint8_t reg, uint8_t v) { Wire.beginTransmission(addr); Wire.write(reg); Wire.write(v); Wire.endTransmission(); }

bool findSensor() {
  for (uint8_t a : {0x6A, 0x6B}) if (readReg(a, 0x0F) == 0x6C) {
    writeReg(a, 0x12, 0x44);                    // CTRL3_C: whole samples only, auto-increment
    writeReg(a, 0x17, 0x20);                    // CTRL8_XL: low-pass at a tenth of the rate, 42 Hz
    writeReg(a, 0x10, 0x6A);                    // CTRL1_XL: 416 Hz, +-4 g, that low-pass on
    sensor = {"LSM6DSO/LSM6DSOX", a, 0x28, 0.122e-3f * 980.665f, false}; return true;
  }
  for (uint8_t a : {0x68, 0x69}) if (readReg(a, 0x75) == 0x68) {
    writeReg(a, 0x6B, 0x01);                    // PWR_MGMT_1: wake up
    writeReg(a, 0x1A, 0x03);                    // CONFIG: 44 Hz low-pass, 1 kHz sampling
    writeReg(a, 0x1C, 0x08);                    // ACCEL_CONFIG: +-4 g
    sensor = {"MPU-6050", a, 0x3B, 980.665f / 8192, true}; return true;
  }
  return false;
}

bool readSensor(float* v) {
  Wire.beginTransmission(sensor.addr); Wire.write(sensor.firstReg);
  if (Wire.endTransmission(false) || Wire.requestFrom(sensor.addr, (uint8_t)6) != 6) return false;
  for (int i = 0; i < 3; i++) {
    uint8_t a = Wire.read(), b = Wire.read();
    v[i] = (int16_t)(sensor.bigEndian ? a << 8 | b : b << 8 | a) * sensor.gal;
  }
  return true;
}

// ---------- what happened ----------
struct Event { uint32_t when; float gal; uint8_t verdict; bool test; };   // when: unix time, 0 = clock not set yet
const int KEEP = 20;
Event events[KEEP]; int eventCount = 0;         // newest first, earthquakes only, guarded by lock
unsigned long lastEventMs = 0, bumps = 0, readErrors = 0;
float liveRatio = 0;
volatile bool testWanted = false, testRunning = false;
SemaphoreHandle_t lock;
QueueHandle_t samples;
Preferences store;
WebServer server(80);

// Back-to-back recordings are one earthquake: keep the biggest peak.
void addEvent(const quake::Result& q, bool test) {
  xSemaphoreTake(lock, portMAX_DELAY);
  bool same = eventCount && lastEventMs && events[0].test == test && millis() - lastEventMs < 30000;
  if (same) events[0].gal = max(events[0].gal, q.pga);
  else {
    memmove(events + 1, events, sizeof(Event) * (KEEP - 1));
    time_t now = time(nullptr);
    events[0] = {now > 1700000000 ? (uint32_t)(now - quake::SECONDS) : 0, q.pga, (uint8_t)q.verdict, test};
    if (eventCount < KEEP) eventCount++;
  }
  lastEventMs = millis() ? millis() : 1;
  store.putBytes("events", events, sizeof(Event) * eventCount);
  xSemaphoreGive(lock);
}

// Reads the sensor 200 times a second and never waits for anything else.
void sampleTask(void*) {
  TickType_t next = xTaskGetTickCount();
  for (;;) {
    float v[3];
    if (readSensor(v)) xQueueSend(samples, v, 0); else readErrors++;
    vTaskDelayUntil(&next, pdMS_TO_TICKS(1000 / quake::FS));
  }
}

const char* NAMES[] = {"", "steady vibration", "structure", "EARTHQUAKE", "too small", "too sharp", "knock"};

void report(const quake::Result& q, bool test, unsigned long ms) {
  Serial.printf("%s%s: peak %.2f gal, MMI about %.1f, steadiness %.3f, below 10 Hz %.2f, worked out in %lu ms\n",
                test ? "[test] " : "", NAMES[q.verdict], q.pga, quake::mmi(q.pga), q.steadiness, q.low, ms);
  if (q.verdict == quake::EARTHQUAKE) addEvent(q, test); else if (!test) bumps++;
}

void detectTask(void*) {
  static quake::Detector live, demo;
  live.begin(quake::HOUSE);
  for (;;) {
    float v[3];
    if (xQueueReceive(samples, v, pdMS_TO_TICKS(100))) {
      unsigned long t0 = millis();
      if (live.push(v[0], v[1], v[2])) report(live.last, false, millis() - t0);
      liveRatio = live.ratio;
    }
    if (testWanted) {                           // the same detector code, fed from flash instead of the sensor
      testWanted = false; testRunning = true;
      unsigned long t0 = millis();
      demo.begin(quake::HOUSE);
      for (int i = 0; i < DEMO_SAMPLES; i++) {
        if (demo.push(DEMO[i][0] * DEMO_GAL, DEMO[i][1] * DEMO_GAL, DEMO[i][2] * DEMO_GAL)) report(demo.last, true, millis() - t0);
        if (i % 200 == 199) delay(1);
      }
      xQueueReset(samples); live.begin(quake::HOUSE);      // samples were missed meanwhile, so start afresh
      testRunning = false;
    }
  }
}

void showLed() {
  static uint32_t shown = 1; uint32_t c = 0;
  xSemaphoreTake(lock, portMAX_DELAY);
  bool recent = eventCount && lastEventMs && millis() - lastEventMs < SHOW_MINUTES * 60000UL;
  float m = recent ? quake::mmi(events[0].gal) : 0;
  xSemaphoreGive(lock);
  if (testRunning) c = 0x000028;                           // blue: replaying the test recording
  else if (recent) c = m >= 5 ? BRIGHT << 16 : BRIGHT << 16 | (BRIGHT * 2 / 5) << 8;      // red: MMI 5 or more, amber: less
  else if (!sensor.name) c = millis() / 500 % 2 ? 0x100010 : 0;                           // blinking purple: no sensor found
  if (c != shown) { rgbLedWrite(LED_PIN, c >> 16, c >> 8 & 255, c & 255); shown = c; }
}

void handleApi() {
  String s = "{\"sensor\":\"" + String(sensor.name ? sensor.name : "") + "\",\"ratio\":" + String(liveRatio, 2) +
             ",\"bumps\":" + bumps + ",\"errors\":" + readErrors + ",\"testing\":" + (testRunning || testWanted ? "true" : "false") + ",\"events\":[";
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0; i < eventCount; i++)
    s += String(i ? "," : "") + "{\"when\":" + events[i].when + ",\"gal\":" + String(events[i].gal, 1) + ",\"mmi\":" + String(quake::mmi(events[i].gal), 1) + ",\"test\":" + (events[i].test ? "true" : "false") + "}";
  xSemaphoreGive(lock);
  server.send(200, "application/json", s + "]}");
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  lock = xSemaphoreCreateMutex();
  samples = xQueueCreate(quake::FS * 2, sizeof(float) * 3);
  store.begin("quake");
  eventCount = store.getBytes("events", events, sizeof events) / sizeof(Event);
  Wire.begin(SDA_PIN, SCL_PIN, 400000);
  if (findSensor()) { Serial.printf("sensor: %s at 0x%02X\n", sensor.name, sensor.addr); xTaskCreatePinnedToCore(sampleTask, "sample", 4096, nullptr, 10, nullptr, 1); }
  else Serial.println("no accelerometer found: check the wiring. The test recording still works.");
  xTaskCreatePinnedToCore(detectTask, "detect", 8192, nullptr, 2, nullptr, 1);
  WiFi.setHostname("quake-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);         // detection doesn't wait for Wi-Fi, and works without it
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  server.on("/", [] { server.send(200, "text/html", PAGE); });
  server.on("/api", handleApi);
  server.on("/test", HTTP_POST, [] { testWanted = true; server.send(200, "text/plain", "ok"); });
}

void loop() {
  static bool online = false;
  if (!online && WiFi.status() == WL_CONNECTED) {
    online = true; MDNS.begin("quake-light"); server.begin();
    Serial.printf("Ready: http://quake-light.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  }
  if (online) server.handleClient();
  static bool was = HIGH; bool now = digitalRead(BUTTON_PIN);
  if (was == HIGH && now == LOW) testWanted = true;
  was = now;
  showLed();
  delay(10);
}
