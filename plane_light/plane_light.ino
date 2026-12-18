// Plane light for an ESP32-S3 board with an RGB LED on GPIO48.
// Amber: a plane will be high in your sky within 90 seconds. Green: look up, it's there now. Off: nothing.
// Page at http://plane-light.local/  Live positions: adsb.fi (personal, non-commercial use, https://adsb.fi/).
// Idea from ESP32 Plane Radar by MatixYo and ironicbadger; this is a separate sketch with no display.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <time.h>
#include "plane_logic.h"
#include "page.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const double LAT = -36.8485, LON = 174.7633;   // Auckland CBD. Use your own spot, 3 or 4 decimals.
const float MIN_ELEV = 30;                     // how high counts, in degrees: 0 is the horizon, 90 is straight up
const int LEAD = 90;                           // how many seconds ahead to warn
const int QUIET_FROM = 21, QUIET_TO = 7;       // light off and no downloads from 9 pm to 7 am; same number twice = never
const int LED_PIN = 48, BRIGHT = 40;
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

const int BUSY_S = 10, IDLE_S = 30;            // seconds between downloads: planes about, or an empty sky

planes::Plane list[planes::MAX_PLANES];        // shared by the two tasks, guarded by lock
int count = 0;
unsigned long fetchedAt = 0;                   // millis() of the last good download, 0 = none yet
SemaphoreHandle_t lock;
String testShow = "";
WebServer server(80);

bool quiet() {
  time_t now = time(nullptr);
  if (now < 1700000000 || QUIET_FROM == QUIET_TO) return false;
  struct tm t; localtime_r(&now, &t);
  return QUIET_FROM < QUIET_TO ? t.tm_hour >= QUIET_FROM && t.tm_hour < QUIET_TO
                               : t.tm_hour >= QUIET_FROM || t.tm_hour < QUIET_TO;
}

// Ask for everything within 30 nautical miles (55 km). The question is rounded to 0.1 degree,
// so the service learns your part of town, not your house. Distances use the exact spot, on the board.
int fetchPlanes() {
  NetworkClientSecure client;
  client.setInsecure();                        // public data, nothing private sent, so the certificate isn't checked
  HTTPClient http;
  http.useHTTP10(true);                        // no chunked replies, so the JSON can be read straight off the wire
  http.setTimeout(10000);
  String url = String("https://opendata.adsb.fi/api/v3/lat/") + String(LAT, 1) + "/lon/" + String(LON, 1) + "/dist/30";
  if (!http.begin(client, url)) return -1;
  int code = http.GET();
  unsigned long answeredAt = millis();          // positions are as old as the reply says, counted from now
  if (code != 200) { Serial.printf("HTTP %d\n", code); http.end(); return code; }
  JsonDocument filter, doc;
  planes::makeFilter(filter);
  DeserializationError err = deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return -1; }
  static planes::Plane incoming[planes::MAX_PLANES];
  int n = planes::readPlanes(doc, LAT, LON, incoming);
  if (n < 0) return -1;
  xSemaphoreTake(lock, portMAX_DELAY);
  memcpy(list, incoming, sizeof list); count = n; fetchedAt = answeredAt ? answeredAt : 1;
  xSemaphoreGive(lock);
  return 200;
}

// Downloads run in their own task, so the light and the page never wait for the internet.
void fetchTask(void*) {
  int wait = BUSY_S;
  for (;;) {
    if (WiFi.status() == WL_CONNECTED && !quiet()) {
      unsigned long t0 = millis();
      int code = fetchPlanes();
      if (code == 200) { wait = count ? BUSY_S : IDLE_S; Serial.printf("%d planes, %lu ms, free heap %lu\n", count, millis() - t0, (unsigned long)ESP.getFreeHeap()); }
      else wait = min(wait * 2, 600);          // refused or broken: back off, up to 10 minutes
    }
    delay(wait * 1000UL);
  }
}

// Positions older than a minute are guesswork, so they count as no planes.
float sinceFetch() { return (millis() - fetchedAt) / 1000.0f; }
bool fresh() { return fetchedAt && sinceFetch() < 60; }

String lightFor(const planes::Pass& p) { return p.in < 0 ? "" : p.in == 0 ? "green" : "amber"; }
String nameOf(const planes::Plane& p) { String s = p.call[0] ? p.call : p.hex; if (p.type[0]) s += String(" (") + p.type + ")"; return s; }

// Works out the light's colour and the sentence at the top of the page.
void judge(String& light, String& headline) {
  light = ""; headline = "Nothing overhead";
  if (quiet()) { headline = "Quiet hours"; return; }
  if (!fresh()) { light = "waiting"; headline = "Waiting for flight data"; return; }
  xSemaphoreTake(lock, portMAX_DELAY);
  planes::Pick k = planes::pick(list, count, sinceFetch(), LEAD, MIN_ELEV);
  if (k.index >= 0) {
    const planes::Plane& p = list[k.index];
    planes::Spot s = planes::spotAt(p, sinceFetch() + p.age + k.pass.in);
    light = lightFor(k.pass);
    headline = k.pass.in ? nameOf(p) + " in " + k.pass.in + " s, coming up in the " + planes::compass(s.bearing)
                         : "Look up: " + nameOf(p) + ", " + planes::compass(s.bearing) + ", " + (int)s.elev + "\u00b0 up";
  }
  xSemaphoreGive(lock);
}

void showLed(const String& light) {
  if (light == "green")        rgbLedWrite(LED_PIN, 0, BRIGHT, 0);
  else if (light == "amber")   rgbLedWrite(LED_PIN, BRIGHT, BRIGHT * 2 / 5, 0);
  else if (light == "waiting") rgbLedWrite(LED_PIN, 0, 0, (millis() / 500) % 2 ? 8 : 0);
  else                         rgbLedWrite(LED_PIN, 0, 0, 0);
}

void handleApi() {
  String light, headline;
  judge(light, headline);
  JsonDocument d;
  d["light"] = light; d["headline"] = headline; d["age"] = fetchedAt ? (int)sinceFetch() : -1;
  JsonArray a = d["planes"].to<JsonArray>();
  if (fresh()) {
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < count; i++) {
      const planes::Plane& p = list[i];
      planes::Spot s = planes::spotAt(p, sinceFetch() + p.age);
      JsonObject o = a.add<JsonObject>();
      o["hex"] = p.hex; o["call"] = p.call; o["type"] = p.type;
      o["x"] = s.x; o["y"] = s.y; o["dist"] = s.dist; o["ft"] = (int)(s.alt / 0.3048f * 10) * 100; o["elev"] = (int)s.elev;
      o["track"] = (int)(atan2f(p.vx, p.vy) * 57.2958f); o["look"] = planes::compass(s.bearing);
      o["reach"] = s.alt / tanf(MIN_ELEV * planes::RAD);      // inside this many km the plane is high enough
      o["light"] = lightFor(planes::predict(p, sinceFetch() + p.age, LEAD, MIN_ELEV));
    }
    xSemaphoreGive(lock);
  }
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

void setup() {
  Serial.begin(115200);
  lock = xSemaphoreCreateMutex();
  WiFi.setHostname("plane-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { showLed("waiting"); delay(100); }
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  Serial.printf("Ready: http://plane-light.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  MDNS.begin("plane-light");
  server.on("/", [] { server.send(200, "text/html", PAGE); });
  server.on("/api", handleApi);
  server.on("/test", [] {                      // /test?show=amber or green tries the LED, /test?show=auto goes back
    String v = server.arg("show");
    testShow = v == "amber" || v == "green" ? v : "";
    server.send(200, "text/plain", testShow.length() ? "LED showing: " + testShow + "\n" : String("LED back to normal\n"));
  });
  server.begin();
  xTaskCreatePinnedToCore(fetchTask, "fetch", 12288, nullptr, 1, nullptr, 0);
}

void loop() {
  server.handleClient();
  static unsigned long last = 0;
  static String light;
  if (millis() - last > 250) {
    last = millis();
    String headline, was = light;
    judge(light, headline);
    if (light != was) Serial.printf("%s: %s\n", light.length() ? light.c_str() : "off", headline.c_str());
  }
  showLed(testShow.length() ? testShow : light);
  delay(10);
}
