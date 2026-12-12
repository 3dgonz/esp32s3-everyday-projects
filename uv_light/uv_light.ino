// Sunscreen (UV index) light for an ESP32-S3 board with an RGB LED on GPIO48.
// Shows the UV index for your suburb in the standard UV colours, and stays off below UV 3.
// Page with today's sun protection times at http://uv-light.local/  Forecast: Open-Meteo.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const float LAT = -36.85, LON = 174.76;  // Auckland CBD. Use your own suburb.
const int LED_PIN = 48, BRIGHT = 40;
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

float uvHour[24];        // today's forecast, one value per hour
float uvNow = 0, testUv = -1;
bool haveForecast = false;
unsigned long lastFetch = 0, lastTry = 0;
WebServer server(80);

bool fetchUv() {
  HTTPClient http;
  http.useHTTP10(true);
  http.begin(String("http://api.open-meteo.com/v1/forecast?latitude=") + LAT + "&longitude=" + LON +
             "&hourly=uv_index&current=uv_index&timezone=Pacific%2FAuckland&forecast_days=1");
  int code = http.GET();
  if (code != 200) { Serial.printf("Forecast HTTP %d\n", code); http.end(); return false; }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return false; }
  JsonArray uv = doc["hourly"]["uv_index"];
  for (int h = 0; h < 24; h++) uvHour[h] = uv[h] | 0.0f;
  uvNow = doc["current"]["uv_index"] | 0.0f;
  haveForecast = true;
  Serial.printf("UV now %.1f\n", uvNow);
  return true;
}

// Standard UV index colours: green, yellow, orange, red, violet.
const char* level(float uv) {
  return uv < 3 ? "Low" : uv < 6 ? "Moderate" : uv < 8 ? "High" : uv < 11 ? "Very high" : "Extreme";
}
void showLed() {
  float uv = testUv >= 0 ? testUv : uvNow;
  if (!haveForecast && testUv < 0) { rgbLedWrite(LED_PIN, 0, 0, (millis() / 500) % 2 ? 8 : 0); return; }
  if (uv < 3)       rgbLedWrite(LED_PIN, 0, 0, 0);                    // no protection needed: off
  else if (uv < 6)  rgbLedWrite(LED_PIN, BRIGHT, BRIGHT / 2, 0);      // yellow
  else if (uv < 8)  rgbLedWrite(LED_PIN, BRIGHT, BRIGHT / 6, 0);      // orange
  else if (uv < 11) rgbLedWrite(LED_PIN, BRIGHT, 0, 0);               // red
  else              rgbLedWrite(LED_PIN, BRIGHT / 2, 0, BRIGHT);      // violet
}

// Minutes after midnight when the hourly UV first rises to 3 (rising) or last falls below it.
int crossing(bool rising) {
  for (int i = 0; i < 23; i++) {
    int h = rising ? i : 22 - i;
    float a = uvHour[h], b = uvHour[h + 1];
    if (rising ? (a < 3 && b >= 3) : (a >= 3 && b < 3)) return h * 60 + (int)(60 * (3 - a) / (b - a));
  }
  return -1;
}
String hhmm(int m) {
  char s[12]; int h = m / 60 % 24;
  snprintf(s, sizeof s, "%d:%02d %s", h % 12 ? h % 12 : 12, m % 60, h < 12 ? "am" : "pm"); return s;
}

void handleRoot() {
  int peakH = 0; for (int h = 1; h < 24; h++) if (uvHour[h] > uvHour[peakH]) peakH = h;
  int from = crossing(true), to = crossing(false);
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>UV light</title><body style='font-family:system-ui;margin:2em;max-width:30em'>");
  h += "<h1>UV " + String(uvNow, 1) + ": " + level(uvNow) + "</h1>";
  if (from >= 0 && to > from) h += "<p><b>Sun protection needed today from " + hhmm(from) + " to " + hhmm(to) + ".</b></p>";
  else h += F("<p>No sun protection times today (UV stays below 3).</p>");
  h += "<p>Peak UV " + String(uvHour[peakH], 1) + " (" + level(uvHour[peakH]) + ") around " + hhmm(peakH * 60) + ".</p>";
  h += F("<p><small>Forecast: Open-Meteo. Refreshes every 30 minutes.</small></p>");
  server.send(200, "text/html", h);
}

void handleApi() {
  String j = "{\"uvNow\":" + String(uvNow, 1) + ",\"level\":\"" + level(uvNow) + "\",\"protectFrom\":\"" +
             (crossing(true) >= 0 ? hhmm(crossing(true)) : "") + "\",\"protectTo\":\"" +
             (crossing(false) >= 0 ? hhmm(crossing(false)) : "") + "\",\"hourly\":[";
  for (int h = 0; h < 24; h++) j += String(uvHour[h], 1) + (h < 23 ? "," : "]}");
  server.send(200, "application/json", j);
}

// /test?uv=9 shows that UV on the LED; /test?uv=off goes back to the forecast.
void handleTest() {
  String v = server.arg("uv");
  testUv = v == "off" ? -1 : v.toFloat();
  float uv = testUv >= 0 ? testUv : uvNow;
  server.send(200, "text/plain", String("LED showing UV ") + String(uv, 1) + ": " + level(uv) + (uv < 3 ? " (LED off)" : "") + "\n");
}

void setup() {
  Serial.begin(115200);
  WiFi.setHostname("uv-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { showLed(); delay(100); }
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  Serial.printf("Ready: http://uv-light.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  MDNS.begin("uv-light");
  server.on("/", handleRoot); server.on("/api", handleApi); server.on("/test", handleTest);
  server.begin();
}

void loop() {
  server.handleClient();
  static int fetchedDay = -1;
  struct tm now;
  bool newDay = getLocalTime(&now, 0) && now.tm_mday != fetchedDay;  // fetch again just after midnight
  unsigned long gap = lastFetch ? 30 * 60 * 1000UL : 30 * 1000UL;
  if (!lastTry || millis() - lastTry > gap || (newDay && lastFetch && millis() - lastTry > 60000)) {
    lastTry = millis();
    if (WiFi.status() == WL_CONNECTED && fetchUv()) { lastFetch = millis(); if (getLocalTime(&now, 0)) fetchedDay = now.tm_mday; }
  }
  showLed();
  delay(20);
}
