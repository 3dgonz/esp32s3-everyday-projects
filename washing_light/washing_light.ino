// Washing-line weather light for an ESP32-S3 board with an RGB LED on GPIO48.
// Green: hang it out. Amber: borderline. Red: rain on the way. Flashing blue: bring it in now.
// Forecast from Open-Meteo (free, no key). Phone page at http://washing-light.local/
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
const int LED_PIN = 48, BRIGHT = 40;     // 0-255. 40 is plenty indoors.
const int HANG_FROM = 8, BRING_IN = 17;  // washing hours, 24 h clock
const int LIGHT_OFF = 21, LIGHT_ON = 6;  // LED stays dark overnight
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

enum Verdict { UNKNOWN, GO, MAYBE, NO, BRING_NOW };
const char* NAMES[] = {"Waiting for the forecast", "Hang it out", "Borderline", "Not today", "Bring it in now"};
Verdict verdict = UNKNOWN, forced = UNKNOWN;
String reason = "", forDay = "";
int maxRain = 0; float rainMm = 0, avgVpd = 0, avgWind = 0;
unsigned long lastFetch = 0, lastTry = 0;
WebServer server(80);

// Looks at the washing hours left today, or tomorrow's once it's 2 pm or later.
bool fetchForecast() {
  HTTPClient http;
  String url = String("http://api.open-meteo.com/v1/forecast?latitude=") + LAT + "&longitude=" + LON +
    "&hourly=precipitation_probability,precipitation,vapour_pressure_deficit,wind_speed_10m"
    "&current=precipitation&minutely_15=precipitation&forecast_minutely_15=4"
    "&timezone=Pacific%2FAuckland&forecast_days=2";
  http.useHTTP10(true);  // no chunked replies, so ArduinoJson can read the stream directly
  http.begin(url);
  int code = http.GET();
  if (code != 200) { Serial.printf("Forecast HTTP %d\n", code); http.end(); return false; }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return false; }

  struct tm now; getLocalTime(&now);
  bool tomorrow = now.tm_hour >= 14;
  int from = tomorrow ? 24 + HANG_FROM : max(now.tm_hour, HANG_FROM);
  int to = (tomorrow ? 24 : 0) + BRING_IN;  // hours 0-47 from local midnight today
  forDay = tomorrow ? "tomorrow" : "today";

  JsonArray prob = doc["hourly"]["precipitation_probability"], mm = doc["hourly"]["precipitation"];
  JsonArray vpd = doc["hourly"]["vapour_pressure_deficit"], wind = doc["hourly"]["wind_speed_10m"];
  maxRain = 0; rainMm = 0; avgVpd = 0; avgWind = 0; int n = 0;
  for (int h = from; h < to && h < (int)prob.size(); h++) {
    maxRain = max(maxRain, prob[h].as<int>());
    rainMm += mm[h].as<float>(); avgVpd += vpd[h].as<float>(); avgWind += wind[h].as<float>(); n++;
  }
  if (n) { avgVpd /= n; avgWind /= n; }

  float soonMm = doc["current"]["precipitation"].as<float>();  // now, plus the next hour
  for (JsonVariant v : doc["minutely_15"]["precipitation"].as<JsonArray>()) soonMm += v.as<float>();

  if (soonMm >= 0.2) { verdict = BRING_NOW; reason = "Rain now or within the hour"; }
  else if (n == 0) { verdict = NO; reason = "Too late to dry today"; }
  else if (maxRain >= 50 || rainMm >= 0.5) { verdict = NO; reason = "Rain likely " + forDay; }
  else if (maxRain >= 25) { verdict = MAYBE; reason = "Some chance of a shower " + forDay; }
  else if (avgVpd < 0.3 && avgWind < 8) { verdict = MAYBE; reason = "Dry but damp, still air: slow drying"; }
  else { verdict = GO; reason = avgVpd >= 0.8 ? "Dry and good drying " + forDay : "Dry " + forDay; }
  Serial.printf("%s | %s | hours %d-%d rain %d%% %.1f mm vpd %.2f kPa wind %.0f km/h soon %.1f mm\n",
                NAMES[verdict], reason.c_str(), from, to, maxRain, rainMm, avgVpd, avgWind, soonMm);
  return true;
}

void showLed() {
  struct tm now;
  Verdict v = forced != UNKNOWN ? forced : verdict;
  bool night = getLocalTime(&now, 0) && (now.tm_hour >= LIGHT_OFF || now.tm_hour < LIGHT_ON);
  if (night && forced == UNKNOWN) { rgbLedWrite(LED_PIN, 0, 0, 0); return; }
  bool blinkOn = (millis() / 500) % 2;
  switch (v) {
    case GO:        rgbLedWrite(LED_PIN, 0, BRIGHT, 0); break;
    case MAYBE:     rgbLedWrite(LED_PIN, BRIGHT, BRIGHT / 6, 0); break;
    case NO:        rgbLedWrite(LED_PIN, BRIGHT, 0, 0); break;
    case BRING_NOW: rgbLedWrite(LED_PIN, 0, 0, blinkOn ? BRIGHT : 0); break;
    default:        rgbLedWrite(LED_PIN, blinkOn ? BRIGHT / 4 : 0, blinkOn ? BRIGHT / 4 : 0, blinkOn ? BRIGHT / 4 : 0);
  }
}

void handleRoot() {
  const char* colours[] = {"#888", "#2e9d4f", "#e8a317", "#d64040", "#2f6fdc"};
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>Washing light</title><body style='font-family:system-ui;margin:2em;max-width:30em'>");
  h += "<h1 style='color:" + String(colours[verdict]) + "'>" + NAMES[verdict] + "</h1><p>" + reason + "</p>";
  h += "<p>Washing hours " + forDay + ": rain chance up to " + maxRain + "%, " + String(rainMm, 1) +
       " mm, drying power " + String(avgVpd, 2) + " kPa, wind " + String(avgWind, 0) + " km/h.</p>";
  h += F("<p><small>Forecast: Open-Meteo. Refreshes every 15 minutes.</small></p>");
  server.send(200, "text/html", h);
}

void handleApi() {
  String j = String("{\"verdict\":\"") + NAMES[verdict] + "\",\"reason\":\"" + reason + "\",\"for\":\"" + forDay +
    "\",\"maxRainChance\":" + maxRain + ",\"rainMm\":" + String(rainMm, 1) + ",\"vpdKpa\":" + String(avgVpd, 2) +
    ",\"windKmh\":" + String(avgWind, 0) + "}";
  server.send(200, "application/json", j);
}

// /test?show=go|maybe|no|bring|off checks the LED colours. "off" goes back to the forecast.
void handleTest() {
  String s = server.arg("show");
  forced = s == "go" ? GO : s == "maybe" ? MAYBE : s == "no" ? NO : s == "bring" ? BRING_NOW : UNKNOWN;
  server.send(200, "text/plain", String("LED showing: ") + NAMES[forced != UNKNOWN ? forced : verdict] + "\n");
}

void setup() {
  Serial.begin(115200);
  WiFi.setHostname("washing-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { showLed(); delay(100); }
  Serial.printf("Wi-Fi OK, open http://washing-light.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  struct tm now; while (!getLocalTime(&now, 1000)) showLed();
  MDNS.begin("washing-light");
  server.on("/", handleRoot); server.on("/api", handleApi); server.on("/test", handleTest);
  server.begin();
}

void loop() {
  server.handleClient();
  unsigned long gap = lastFetch ? 15 * 60 * 1000UL : 30 * 1000UL;  // retry every 30 s until the first success
  if (millis() - lastTry > gap || !lastTry) {
    lastTry = millis();
    if (WiFi.status() == WL_CONNECTED && fetchForecast()) lastFetch = millis();
  }
  showLed();
  delay(20);
}
