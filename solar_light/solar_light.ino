// Solar timing light for an ESP32-S3 board with an RGB LED on GPIO48.
// Green: good sun now, start it. Amber: better sun later today. Blue: tomorrow's much sunnier, wait if you can.
// Forecast from Open-Meteo (free for home use, no key). Phone page at http://solar-light.local/
// Optional: a small solar panel on GPIO4 teaches it when your roof is shaded.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>
#include "solar_logic.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// ---------- Your place ----------
const float LAT = -36.85, LON = 174.76;   // Auckland CBD. Use your own suburb.
const int ROOF_TILT = 25;                 // degrees from flat
const int ROOF_FACING = 0;                // compass: 0 north, 90 east, 180 south, 270 west
// Small panel: panel mA x resistor ohms should come to about 1300, so 43 ohms for a 30 mA panel.
#ifndef PANEL_PIN
#define PANEL_PIN -1                      // set to 4 once you've wired the small panel, or leave at -1
#endif

const int LED_PIN = 48, BRIGHT = 40;      // 0-255
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";
const char* NAMES[] = {"Waiting for the forecast", "Start it now", "Better sun later today",
                       "Wait for tomorrow if you can", "Dull today and tomorrow"};
const char* COLOURS[] = {"#777", "#1f8a45", "#b86e00", "#2459c4", "#777"};

const int HOURS = 72;
float forecast[HOURS], sun[HOURS];        // W/m2 from Open-Meteo, and the same after your roof's shade
long startsAt = 0, lastGood = 0;          // when forecast[0] begins, and when we last fetched
Roof roof;
Plan plan;
int forced = -1;                          // /test?show=... for checking the LED
WebServer server(80);
Preferences prefs;

bool fetchForecast() {
  HTTPClient http;
  // Open-Meteo counts from south: 0 south, 90 west, -90 east, 180 north
  String url = String("http://api.open-meteo.com/v1/forecast?latitude=") + LAT + "&longitude=" + LON +
    "&hourly=global_tilted_irradiance&tilt=" + ROOF_TILT + "&azimuth=" + (ROOF_FACING - 180) +
    "&forecast_days=3&timeformat=unixtime&timezone=UTC";
  http.useHTTP10(true);                   // no chunked replies, so ArduinoJson can read the stream directly
  http.setTimeout(15000);
  http.begin(url);
  int code = http.GET();
  if (code != 200) { Serial.printf("Forecast HTTP %d\n", code); http.end(); return false; }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  JsonArray when = doc["hourly"]["time"], value = doc["hourly"]["global_tilted_irradiance"];
  if (err || when.size() < HOURS || value.size() < HOURS) { Serial.printf("Bad forecast: %s\n", err.c_str()); return false; }
  for (int i = 0; i < HOURS; i++) forecast[i] = value[i].as<float>();
  startsAt = when[0].as<long>() - 3600;   // each figure is the average of the hour BEFORE its time
  lastGood = time(nullptr);
  return true;
}

long midnightIn(int days) {               // local, so it's right on daylight saving weekends too
  time_t now = time(nullptr);
  struct tm l; localtime_r(&now, &l);
  l.tm_hour = l.tm_min = l.tm_sec = 0; l.tm_mday += days; l.tm_isdst = -1;
  return mktime(&l);
}

void think() {
  if (!startsAt) return;
  for (int i = 0; i < HOURS; i++) sun[i] = forecast[i] * roof.factor((startsAt / 3600 + i) % 24);
  plan = makePlan(sun, HOURS, startsAt, time(nullptr), midnightIn(1), midnightIn(2), HOUSE);
}

// ---------- The small panel: one lesson an hour ----------
void watchPanel() {
#if PANEL_PIN >= 0
  static long hour = 0; static double sum = 0; static int count = 0;
  static float said = -1; static unsigned long last = 0;
  if (!startsAt || millis() - last < 10000) return;
  last = millis();
  long now = time(nullptr), h = now / 3600;
  if (h != hour) {
    if (count > 300 && said >= 0) {       // at least 50 minutes of readings, so no half-seen hours
      float panel = sum / count / 1000;
      roof.learn(hour % 24, said / 1000, panel);
      prefs.putBytes("roof", &roof, sizeof roof);
      Serial.printf("Lesson for UTC hour %ld: forecast %.0f W/m2, panel %.3f, factor now %.2f\n",
                    hour % 24, said, panel, roof.factor(hour % 24));
    }
    hour = h; sum = 0; count = 0; said = -1;
  }
  long i = (now - startsAt) / 3600;
  if (i >= 0 && i < HOURS) said = forecast[i];
  sum += analogReadMilliVolts(PANEL_PIN); count++;
#endif
}

void showLed() {
  int v = forced >= 0 ? forced : plan.verdict;
  bool blink = (millis() / 500) % 2;
  if (forced < 0 && v != NO_DATA && plan.nowSun < 1) v = DULL;   // it's dark out: LED off
  switch (v) {
    case GO:       rgbLedWrite(LED_PIN, 0, BRIGHT, 0); break;
    case LATER:    rgbLedWrite(LED_PIN, BRIGHT, BRIGHT / 4, 0); break;
    case TOMORROW: rgbLedWrite(LED_PIN, 0, 0, BRIGHT); break;
    case DULL:     rgbLedWrite(LED_PIN, 0, 0, 0); break;
    default:       rgbLedWrite(LED_PIN, blink ? 10 : 0, blink ? 10 : 0, blink ? 10 : 0);
  }
}

String clockTime(long t) {
  time_t x = t; struct tm l; localtime_r(&x, &l);
  char b[12]; strftime(b, sizeof b, "%I:%M %p", &l);
  return String(b[0] == '0' ? b + 1 : b);
}

String advice() {
  switch (plan.verdict) {
    case GO:       return "Best start today: " + clockTime(plan.bestToday) + ". Now is as good or close to it.";
    case LATER:    return "Best start today: " + clockTime(plan.bestToday) + ".";
    case TOMORROW: return "Best start tomorrow: " + clockTime(plan.bestTomorrow) + ".";
    case DULL:     return "Not much sun to catch. Run it when it suits you.";
    default:       return "No forecast yet.";
  }
}

void handleRoot() {
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<meta http-equiv=refresh content=300><title>Solar light</title>"
    "<style>body{font-family:system-ui;margin:1.5em auto;max-width:32em;padding:0 1em;color:#222}"
    ".d{display:flex;align-items:flex-end;height:120px;gap:2px;border-bottom:1px solid #999}"
    ".d i{flex:1;background:#f0b429;min-height:1px}.d i.p{background:#ddd}small{color:#555}</style>");
  h += String("<h1 style='color:") + COLOURS[plan.verdict] + "'>" + NAMES[plan.verdict] + "</h1><p>" + advice() + "</p>";
  long now = time(nullptr);
  for (int day = 0; day < 2 && startsAt; day++) {
    long from = midnightIn(day), best = day ? plan.bestTomorrow : plan.bestToday;
    h += String("<h2>") + (day ? "Tomorrow" : "Today") + "</h2><div class=d>";
    for (int k = 5; k < 21; k++) {
      long t = from + k * 3600L, i = (t - startsAt) / 3600;
      float v = t >= startsAt && i < HOURS ? sun[i] : 0;
      h += String("<i") + (t + 3600 <= now ? " class=p" : "") + " style='height:" + String(min(100.0f, v / 11), 0) + "%'></i>";
    }
    h += "</div><small>5 am to 9 pm" + (best ? ", best start " + clockTime(best) + ", about " +
         String(day ? plan.tomorrowSun : plan.todaySun, 0) + " W/m&sup2;" : String("")) + "</small>";
  }
#if PANEL_PIN >= 0
  h += "<h2>What your roof has taught it</h2><p>";
  for (int k = 6; k < 20; k++) {
    int u = ((midnightIn(0) + k * 3600L) / 3600) % 24;
    if (roof.said[u] > Roof::TRUST) h += clockTime(midnightIn(0) + k * 3600L) + ": " + String(100 * roof.factor(u), 0) + "%<br>";
  }
  h += "</p><form method=post action=/forget><button>Forget it and start again</button></form>";
#endif
  h += "<p><small>Forecast by <a href=https://open-meteo.com/>Open-Meteo</a>" +
       (lastGood ? ", fetched " + clockTime(lastGood) : String("")) + ".</small></p>";
  server.send(200, "text/html", h);
}

void handleApi() {
  JsonDocument d;
  d["verdict"] = NAMES[plan.verdict]; d["advice"] = advice(); d["now"] = (long)time(nullptr);
  d["nowSun"] = plan.nowSun; d["todaySun"] = plan.todaySun; d["tomorrowSun"] = plan.tomorrowSun;
  d["bestToday"] = plan.bestToday; d["bestTomorrow"] = plan.bestTomorrow;
  d["startsAt"] = startsAt; d["freeHeap"] = ESP.getFreeHeap();
  for (int i = 0; i < HOURS; i++) d["sun"][i] = sun[i];
  for (int i = 0; i < 24; i++) d["roof"][i] = roof.factor(i);
  String s; serializeJson(d, s);
  server.send(200, "application/json", s);
}

// /test?show=go|later|tomorrow|off checks the LED colours. Anything else goes back to the forecast.
void handleTest() {
  String s = server.arg("show");
  forced = s == "go" ? GO : s == "later" ? LATER : s == "tomorrow" ? TOMORROW : s == "off" ? DULL : -1;
  server.send(200, "text/plain", forced < 0 ? "LED back to the forecast\n" : "LED showing: " + s + "\n");
}

void handleForget() {
  roof = Roof(); prefs.remove("roof"); think();
  server.sendHeader("Location", "/"); server.send(303);
}

void setup() {
  Serial.begin(115200);
  prefs.begin("solar-light");
  Roof saved;
  if (prefs.getBytesLength("roof") == sizeof saved && prefs.getBytes("roof", &saved, sizeof saved)) roof = saved;
#if PANEL_PIN >= 0
  analogSetPinAttenuation(PANEL_PIN, ADC_6db);   // reads up to about 1.7 V
#endif
  WiFi.setHostname("solar-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { showLed(); delay(100); }
  Serial.println("Wi-Fi OK, open http://solar-light.local/");
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  struct tm now; while (!getLocalTime(&now, 1000)) showLed();
  MDNS.begin("solar-light");
  server.on("/", handleRoot); server.on("/api", handleApi); server.on("/test", handleTest);
  server.on("/forget", HTTP_POST, handleForget);
  server.begin();
}

void loop() {
  static unsigned long lastTry = 0, lastThink = 0;
  static bool tried = false;
  server.handleClient();
  // Hourly once it has a forecast, every 30 s until then, every 5 minutes if it's overdue.
  long age = time(nullptr) - lastGood;
  unsigned long gap = !lastGood ? 30000UL : 300000UL;
  if ((!lastGood || age > 3600) && (!tried || millis() - lastTry > gap)) {
    tried = true; lastTry = millis();
    if (WiFi.status() == WL_CONNECTED && fetchForecast()) {
      think();
      Serial.printf("%s | %s | now %.0f, today %.0f, tomorrow %.0f W/m2\n", NAMES[plan.verdict], advice().c_str(),
                    plan.nowSun, plan.todaySun, plan.tomorrowSun);
    }
  }
  if (millis() - lastThink > 15000) { lastThink = millis(); think(); }
  watchPanel();
  showLed();
  delay(20);
}
