// Solar output estimate for an ESP32-S3 (YD-ESP32-23 or any S3 with an RGB LED on GPIO48).
// Every hour it downloads Open-Meteo's forecast (direct and diffuse sunlight, air temperature, wind),
// works out where the sun is, and runs a pvlib solar-panel model that lives in a 30 KB lookup table
// (a "KAN table", after Yankovskiy, arXiv:2612.29703). Phone page: http://solar-watts.local/
// LED: green = over half your system's rating right now, amber = a fifth to a half, off = less.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include "sun_position.h"
#include "kan_pv.h"
#include "selftest.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// ---------- Your place ----------
const double LAT = -36.85, LON = 174.76;  // Auckland CBD. Use your own suburb (south is negative).
const double PANEL_FACING = 0;            // compass: 0 north, 90 east, 180 south, 270 west
const double SYSTEM_KW = 6.6;             // the panels' total rating (kW), not the inverter's
const double INVERTER_KW = 5.0;           // the most your inverter can put out (kW)
const double LOSSES = 0.14;               // inverter, wiring, dirt and mismatch: PVWatts's default 14 %.
                                          // Set 0 to see what the panels themselves make (DC).
// The table was made for a 30 degree tilt. On a 20 degree roof it reads about 2-4 % high over a year
// and 11-15 % high in June (host/README.md has the numbers and how to make a table for your tilt).

const int LED_PIN = 48, BRIGHT = 40;      // 0-255
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";
const int HOURS = 48;

struct Hour { long t; float dni, dhi, temp, wind, zenith, kw; };
Hour hours[HOURS];
int nHours = 0;
long lastFetch = 0;
char selfTest[96] = "not run";
WebServer server(80);

void setLed(float share) {
  uint8_t r = 0, g = 0;
  if (share >= 0.5f) g = BRIGHT;
  else if (share >= 0.2f) { r = BRIGHT; g = BRIGHT * 2 / 5; }
  rgbLedWrite(LED_PIN, r, g, 0);
}

// The table, the host build and pvlib on 16 fixed points. The host results are bit patterns from a Mac.
void runSelfTest() {
  int same = 0;
  double worst = 0;
  uint32_t t0 = micros();
  for (int k = 0; k < 16; k++) {
    double w = kanTableWatts(SELFTEST[k].in);
    same += memcmp(&w, &SELFTEST[k].host, sizeof w) == 0;
    worst = fmax(worst, fabs(w - SELFTEST[k].pvlib));
  }
  uint32_t us = micros() - t0;
  snprintf(selfTest, sizeof selfTest, "%d/16 bit-identical to the host build, worst %.3f W from pvlib, %.1f us a call",
           same, worst, us / 16.0);
  Serial.printf("selftest: %s\n", selfTest);
}

bool fetchForecast() {
  HTTPClient http;
  String url = String("http://api.open-meteo.com/v1/forecast?latitude=") + String(LAT, 4) + "&longitude=" + String(LON, 4) +
    "&hourly=direct_normal_irradiance,diffuse_radiation,temperature_2m,wind_speed_10m&wind_speed_unit=ms"
    "&forecast_days=2&timeformat=unixtime&timezone=UTC";
  http.useHTTP10(true);                   // no chunked replies, so ArduinoJson can read the stream directly
  http.setTimeout(15000);
  http.begin(url);
  int code = http.GET();
  if (code != 200) { Serial.printf("Forecast HTTP %d\n", code); http.end(); return false; }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  JsonObject h = doc["hourly"];
  JsonArray t = h["time"], dni = h["direct_normal_irradiance"], dhi = h["diffuse_radiation"],
            temp = h["temperature_2m"], wind = h["wind_speed_10m"];
  if (err || t.size() < HOURS) { Serial.printf("Bad forecast: %s\n", err.c_str()); return false; }
  for (int i = 0; i < HOURS; i++) {
    Hour& x = hours[i];
    x.t = t[i];
    x.dni = dni[i] | 0.0f; x.dhi = dhi[i] | 0.0f; x.temp = temp[i] | 15.0f; x.wind = wind[i] | 2.0f;
    // Open-Meteo's sunlight is the average of the hour before the time stamp: use the sun at half past.
    SunPos s = sunPosition(x.t - 1800.0, LAT, LON);
    x.zenith = s.zenith;
    double dc = panelShare(x.dni, x.dhi, s.zenith, s.azimuth, PANEL_FACING, x.temp, x.wind) * SYSTEM_KW;
    x.kw = fmin(dc * (1.0 - LOSSES), INVERTER_KW);
  }
  nHours = HOURS;
  return true;
}

int hourNow() {                            // index of the hour that is happening now
  long now = time(nullptr);
  for (int i = 0; i < nHours; i++) if (now > hours[i].t - 3600 && now <= hours[i].t) return i;
  return -1;
}

int dayKey(time_t t) { struct tm m; localtime_r(&t, &m); return (m.tm_year + 1900) * 1000 + m.tm_yday; }

float dayKwh(int dayOffset) {              // NZ calendar day: 0 today, 1 tomorrow
  int want = dayKey(time(nullptr) + dayOffset * 86400L);
  float sum = 0;
  for (int i = 0; i < nHours; i++) if (dayKey(hours[i].t - 1800) == want) sum += hours[i].kw;
  return sum;
}

void handleRoot() {
  int n = hourNow();
  String s = "<!doctype html><meta name=viewport content='width=device-width'><title>Solar estimate</title>"
             "<style>body{font:16px system-ui;margin:1em;max-width:34em}td{padding:2px 6px}"
             ".b{background:#e9a400;height:12px;display:inline-block}</style><h1>Solar estimate</h1>";
  if (!nHours) s += "<p>Waiting for the forecast.</p>";
  else {
    s += "<p>Now: <b>" + String(n >= 0 ? hours[n].kw : 0, 2) + " kW</b> of " + String(SYSTEM_KW, 1) + " kW. Today: <b>" +
         String(dayKwh(0), 1) + " kWh</b>. Tomorrow: <b>" + String(dayKwh(1), 1) + " kWh</b>.</p><table>";
    for (int i = 0; i < nHours; i++) {
      if (hours[i].kw < 0.005f) continue;
      time_t mid = hours[i].t - 3600;
      struct tm m; localtime_r(&mid, &m);
      char when[24]; strftime(when, sizeof when, "%a %H:00", &m);
      s += String("<tr><td>") + when + "<td>" + String(hours[i].kw, 2) + " kW<td><span class=b style='width:" +
           String((int)(hours[i].kw / SYSTEM_KW * 200)) + "px'></span>";
    }
    s += "</table>";
  }
  s += "<p><small>Self-test: " + String(selfTest) + ".<br>Forecast: Open-Meteo. Model: pvlib, as a KAN table.</small>";
  server.send(200, "text/html", s);
}

void handleApi() {
  JsonDocument d;
  d["system_kw"] = SYSTEM_KW;
  d["selftest"] = selfTest;
  int n = hourNow();
  d["now_kw"] = n >= 0 ? hours[n].kw : 0;
  d["today_kwh"] = dayKwh(0);
  d["tomorrow_kwh"] = dayKwh(1);
  JsonArray a = d["hours"].to<JsonArray>();
  for (int i = 0; i < nHours; i++) {
    JsonObject o = a.add<JsonObject>();
    o["end"] = hours[i].t; o["kw"] = hours[i].kw; o["zenith"] = hours[i].zenith;
  }
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

void setup() {
  Serial.begin(115200);
  delay(500);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  runSelfTest();
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("solar-watts");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Wi-Fi");
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) { delay(500); Serial.print('.'); }
  Serial.printf(" %s\n", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "not connected");
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 40 && time(nullptr) < 1700000000; i++) delay(250);
  MDNS.begin("solar-watts");
  server.on("/", handleRoot);
  server.on("/api", handleApi);
  server.begin();
  Serial.println("READY");
}

void loop() {
  server.handleClient();
  long now = time(nullptr);
  if (now > 1700000000 && WiFi.status() == WL_CONNECTED &&
      (lastFetch == 0 || now - lastFetch > 3600 || (nHours && now > hours[nHours - 1].t - 6 * 3600))) {
    lastFetch = now;
    if (fetchForecast()) {
      int n = hourNow();
      Serial.printf("forecast ok: now %.2f kW, today %.1f kWh, tomorrow %.1f kWh\n",
                    n >= 0 ? hours[n].kw : 0.0f, dayKwh(0), dayKwh(1));
    } else lastFetch = now - 3600 + 300;   // try again in 5 minutes
  }
  if (Serial.available()) {               // type "hours" for the forecast and the estimate, hour by hour
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd == "hours")
      for (int i = 0; i < nHours; i++)
        Serial.printf("H %ld %.1f %.1f %.1f %.2f %.4f %.5f\n", hours[i].t, hours[i].dni, hours[i].dhi, hours[i].temp,
                      hours[i].wind, hours[i].zenith, hours[i].kw);
  }
  static uint32_t lastLed = 0;
  if (millis() - lastLed > 10000 || lastLed == 0) {
    lastLed = millis();
    int n = hourNow();
    setLed(n >= 0 ? hours[n].kw / SYSTEM_KW : 0);
  }
  delay(2);
}
