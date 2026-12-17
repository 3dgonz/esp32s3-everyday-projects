// Tonight's sky light for an ESP32-S3 board with an RGB LED on GPIO48.
// Green: a long enough run of clear, dark sky tonight. Warm white: clear, but a bright Moon is up.
// Pulsing pink: aurora forecast towards the pole and the sky is clear right now. Off: not tonight.
// Page at http://night-sky.local/  Cloud forecast: Open-Meteo. Aurora forecast: NOAA SWPC (OVATION).
// The go rule follows the defaults of the Nightwatch app (github.com/rsutcliffe/nightwatch).
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <ArduinoJson.h>
#include <time.h>
#include "sky_logic.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const double LAT = -36.85, LON = 174.76;   // Auckland CBD. Use your own spot.
const sky::Rule RULE = {3, 25, -18.0};     // clear for at least 3 h, cloud at most 25 %, Sun 18 deg down
const int AURORA_MIN = 30;                 // aurora alert from this OVATION value (percent)
const int LED_PIN = 48, BRIGHT = 40;
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

const int HOURS = 36;
sky::Hour hours[HOURS];
int hourCount = 0;
sky::Verdict verdict = {};
int auroraHere = -1, auroraPole = -1;      // percent; -1 = not fetched yet
bool auroraNow = false;
unsigned long cloudAt = 0, cloudTry = 0, auroraAt = 0, auroraTry = 0;
String testShow = "";
WebServer server(80);

bool fetchCloud() {
  HTTPClient http;
  http.useHTTP10(true);
  http.begin(String("http://api.open-meteo.com/v1/forecast?latitude=") + String(LAT, 4) + "&longitude=" + String(LON, 4) +
             "&hourly=cloud_cover_low,cloud_cover_mid,cloud_cover_high&timeformat=unixtime&timezone=GMT&forecast_hours=" + HOURS);
  int code = http.GET();
  if (code != 200) { Serial.printf("Cloud forecast HTTP %d\n", code); http.end(); return false; }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return false; }
  JsonObject h = doc["hourly"];
  int n = h["time"].size();
  if (n == 0) return false;
  hourCount = n < HOURS ? n : HOURS;
  for (int i = 0; i < hourCount; i++)   // a missing value counts as overcast
    hours[i] = {h["time"][i].as<uint32_t>(), (uint8_t)(h["cloud_cover_low"][i] | 100),
                (uint8_t)(h["cloud_cover_mid"][i] | 100), (uint8_t)(h["cloud_cover_high"][i] | 100)};
  Serial.printf("Cloud forecast: %d hours\n", hourCount);
  return true;
}

// The OVATION file is about 900 KB, so it is scanned as it arrives and never stored.
bool fetchAurora() {
  NetworkClientSecure client;
  client.setInsecure();   // public read-only data and nothing private is sent, so the certificate isn't checked
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  if (!http.begin(client, "https://services.swpc.noaa.gov/json/ovation_aurora_latest.json")) return false;
  int code = http.GET();
  if (code != 200) { Serial.printf("Aurora forecast HTTP %d\n", code); http.end(); return false; }
  sky::OvationScanner scan(LAT, LON);
  NetworkClient* stream = http.getStreamPtr();
  static char buf[2048];
  unsigned long started = millis(), lastData = millis();
  while (!scan.complete() && http.connected() && millis() - started < 90000 && millis() - lastData < 15000) {
    int n = stream->read((uint8_t*)buf, sizeof buf);   // whatever has arrived, without waiting
    if (n > 0) { scan.feed(buf, n); lastData = millis(); } else delay(2);
  }
  http.end();
  Serial.printf("Aurora forecast: %ld points in %lu ms, overhead %d%%, towards the pole %d%%\n",
                scan.points(), millis() - started, scan.overhead(), scan.towardsPole());
  if (!scan.complete()) return false;
  auroraHere = scan.overhead(); auroraPole = scan.towardsPole();
  return true;
}

bool timeSet() { return time(nullptr) > 1700000000; }
bool clearThisHour() {
  time_t now = time(nullptr);
  for (int i = 0; i < hourCount; i++)
    if (hours[i].t <= now && now < hours[i].t + 3600) return sky::effectiveCloud(hours[i]) <= RULE.maxCloudPct;
  return false;
}
void evaluate() {
  if (!timeSet() || !hourCount) return;
  time_t now = time(nullptr);
  verdict = sky::judge(hours, hourCount, now, LAT, LON, RULE);
  bool fresh = auroraAt && millis() - auroraAt < 45 * 60 * 1000UL;
  auroraNow = fresh && auroraPole >= AURORA_MIN && sky::sunAltitude(now, LAT, LON) < -12 && clearThisHour();
}

const char* state() {
  if (testShow.length()) return testShow.c_str();
  if (!cloudAt || !timeSet()) return "waiting";
  return auroraNow ? "aurora" : !verdict.go ? "off" : verdict.moonlit ? "moon" : "clear";
}
void showLed() {
  String s = state();
  int b = timeSet() && sky::sunAltitude(time(nullptr), LAT, LON) < -6 ? BRIGHT / 4 : BRIGHT;  // dimmer after dark
  if (s == "waiting")     rgbLedWrite(LED_PIN, 0, 0, (millis() / 500) % 2 ? 8 : 0);
  else if (s == "aurora") { int p = abs((int)(millis() % 2000) - 1000) * b / 1000 + 2; rgbLedWrite(LED_PIN, p, 0, p / 2); }
  else if (s == "clear")  rgbLedWrite(LED_PIN, 0, b, 0);
  else if (s == "moon")   rgbLedWrite(LED_PIN, b, b * 3 / 4, b / 3);
  else                    rgbLedWrite(LED_PIN, 0, 0, 0);
}

String hhmm(uint32_t t) {
  if (!t) return "-";
  time_t tt = t; struct tm lt; localtime_r(&tt, &lt);
  char s[12]; snprintf(s, sizeof s, "%d:%02d %s", lt.tm_hour % 12 ? lt.tm_hour % 12 : 12, lt.tm_min, lt.tm_hour < 12 ? "am" : "pm");
  return s;
}
String headline() {
  if (!cloudAt || !timeSet()) return "Waiting for the forecast";
  if (!verdict.darkHours) return "No proper darkness tonight";
  if (!verdict.go) return "Not tonight";
  return String(verdict.moonlit ? "Clear, but moonlit: " : "Clear and dark: ") + hhmm(verdict.clearFrom) + " to " + hhmm(verdict.clearTo);
}

void handleRoot() {
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>Tonight's sky</title><body style='font-family:system-ui;margin:2em;max-width:32em'>");
  h += "<h1>" + headline() + "</h1>";
  if (auroraNow) h += F("<p><b>Aurora possible now: look towards the pole, away from lights.</b></p>");
  if (verdict.darkHours) {
    h += "<p>Dark from " + hhmm(verdict.darkFrom) + " to " + hhmm(verdict.darkTo) + " (" + verdict.darkHours + " h). ";
    if (verdict.clearHours) h += "Longest clear run " + String(verdict.clearHours) + " h, from " + hhmm(verdict.clearFrom) +
                                 "; the rule needs " + RULE.minClearHours + " h. Moon " + verdict.moonPct + "% lit, up for " +
                                 verdict.moonUpHours + " h of it.</p>";
    else h += "No clear hour in it.</p>";
  }
  if (auroraPole >= 0) h += "<p>Aurora forecast: " + String(auroraHere) + "% overhead, " + auroraPole + "% towards the pole (alert from " + AURORA_MIN + "%).</p>";
  h += F("<table style='border-collapse:collapse'><tr><th align=left>Hour&nbsp;</th><th>Low</th><th>Mid</th><th>High</th><th></th></tr>");
  time_t now = time(nullptr);
  for (int i = 0; i < hourCount && i < 24; i++) {
    if (hours[i].t + 3600 <= now) continue;
    bool dark = hours[i].t >= verdict.darkFrom && hours[i].t < verdict.darkTo;
    bool clear = sky::effectiveCloud(hours[i]) <= RULE.maxCloudPct;
    h += String("<tr style='background:") + (dark ? (clear ? "#cfe9cf" : "#ddd") : "#fff") + "'><td>" + hhmm(hours[i].t) + "&nbsp;</td><td align=right>" +
         hours[i].low + "</td><td align=right>&nbsp;" + hours[i].mid + "</td><td align=right>&nbsp;" + hours[i].high +
         "</td><td>&nbsp;" + (dark ? (clear ? "clear" : "cloud") : "") + "</td></tr>";
  }
  h += F("</table><p><small>Cloud %: Open-Meteo. Aurora: NOAA SWPC OVATION. Shaded rows are tonight's dark hours.</small></p>");
  server.send(200, "text/html", h);
}

void handleApi() {
  JsonDocument d;
  d["state"] = state(); d["headline"] = headline();
  d["go"] = verdict.go; d["moonlit"] = verdict.moonlit; d["darkHours"] = verdict.darkHours; d["clearHours"] = verdict.clearHours;
  d["darkFrom"] = verdict.darkFrom; d["darkTo"] = verdict.darkTo; d["clearFrom"] = verdict.clearFrom; d["clearTo"] = verdict.clearTo;
  d["moonPct"] = verdict.moonPct; d["moonUpHours"] = verdict.moonUpHours;
  d["auroraOverhead"] = auroraHere; d["auroraTowardsPole"] = auroraPole; d["auroraNow"] = auroraNow;
  if (timeSet()) d["sunAltitude"] = sky::sunAltitude(time(nullptr), LAT, LON);
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

// /test?show=clear, moon or aurora shows that state on the LED; /test?show=auto goes back to the forecast.
void handleTest() {
  String v = server.arg("show");
  testShow = (v == "clear" || v == "moon" || v == "aurora" || v == "off") ? v : "";
  server.send(200, "text/plain", String("LED showing: ") + state() + "\n");
}

void setup() {
  Serial.begin(115200);
  WiFi.setHostname("night-sky");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { showLed(); delay(100); }
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  Serial.printf("Ready: http://night-sky.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  MDNS.begin("night-sky");
  server.on("/", handleRoot); server.on("/api", handleApi); server.on("/test", handleTest);
  server.begin();
}

void loop() {
  server.handleClient();
  unsigned long ms = millis();
  bool online = WiFi.status() == WL_CONNECTED && timeSet();
  // Cloud every 30 minutes (every 30 s until the first one works).
  if (online && (!cloudTry || ms - cloudTry > (cloudAt ? 30 * 60 * 1000UL : 30 * 1000UL))) {
    cloudTry = ms;
    if (fetchCloud()) cloudAt = millis() | 1;
  }
  // Aurora every 15 minutes, only once the Sun is 6 degrees down.
  if (online && cloudAt && sky::sunAltitude(time(nullptr), LAT, LON) < -6 &&
      (!auroraTry || ms - auroraTry > (auroraAt ? 15 * 60 * 1000UL : 60 * 1000UL))) {
    auroraTry = ms | 1;
    if (fetchAurora()) auroraAt = millis() | 1;
  }
  static unsigned long judged = 0;
  if (!judged || ms - judged > 20000) { judged = ms | 1; evaluate(); }
  showLed();
  delay(20);
}
