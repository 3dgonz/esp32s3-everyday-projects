// Bin night light for an ESP32-S3 board with an RGB LED on GPIO48.
// Lights up the evening before collection in the colour of the bin(s) going out.
// Press BOOT once the bins are out and the light goes off. Page at http://bin-night.local/
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// One line per bin: name, LED colour (r, g, b), one recent collection date, collected every N weeks.
// Copy the dates from your council's collection-day page.
struct Bin { const char* name; uint8_t r, g, b; int year, month, day, weeks; };
const Bin BINS[] = {
  {"Rubbish",   40,  0,  0, 2026, 12, 15, 1},
  {"Recycling", 40, 18,  0, 2026, 12, 15, 2},
  {"Food scraps", 0, 30, 0, 2026, 12, 15, 1},
};
const int NBINS = sizeof(BINS) / sizeof(BINS[0]);
const int REMIND_FROM = 16;  // 4 pm the day before collection
const int REMIND_UNTIL = 9;  // until 9 am on collection day
const int LED_PIN = 48, BUTTON_PIN = 0;  // BUTTON_PIN is the BOOT button
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

WebServer server(80);
Preferences prefs;
time_t fakeOffset = 0;  // set by /test?at= to try any date and time
long doneFor = -1;      // collection day already dealt with (BOOT pressed)

long dayNumber(int y, int m, int d) {  // days since 1970-01-01 for a calendar date
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  long yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

bool collectedOn(const Bin& b, long day) {
  long diff = day - dayNumber(b.year, b.month, b.day), period = 7L * b.weeks;
  return ((diff % period) + period) % period == 0;
}

struct tm localNow() {
  time_t t = time(nullptr) + fakeOffset; struct tm now; localtime_r(&t, &now); return now;
}

// The collection day being reminded about right now, or -1.
long reminderDay(const struct tm& now) {
  long today = dayNumber(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday);
  long day = now.tm_hour >= REMIND_FROM ? today + 1 : now.tm_hour < REMIND_UNTIL ? today : -1;
  if (day < 0) return -1;
  for (int i = 0; i < NBINS; i++) if (collectedOn(BINS[i], day)) return day;
  return -1;
}

void showLed() {
  struct tm now = localNow();
  long day = reminderDay(now);
  if (day < 0 || day == doneFor) { rgbLedWrite(LED_PIN, 0, 0, 0); return; }
  int due[NBINS], n = 0;
  for (int i = 0; i < NBINS; i++) if (collectedOn(BINS[i], day)) due[n++] = i;
  const Bin& b = BINS[due[(millis() / 1200) % n]];  // several bins: take turns, 1.2 s each
  rgbLedWrite(LED_PIN, b.r, b.g, b.b);
}

String dateText(long day) {
  time_t t = (time_t)day * 86400 + 12 * 3600; struct tm d; gmtime_r(&t, &d);
  char s[24]; strftime(s, sizeof s, "%a %e %b", &d); return s;
}

void handleRoot() {
  struct tm now = localNow();
  long today = dayNumber(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday), day = reminderDay(now);
  char clock[32]; strftime(clock, sizeof clock, "%a %e %b %H:%M", &now);
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>Bin night</title><body style='font-family:system-ui;margin:2em;max-width:30em'><h1>");
  if (day < 0) h += "Nothing to put out";
  else if (day == doneFor) h += "Done: bins are out";
  else h += String("Put the bins out for ") + (day == today ? "this morning" : "tomorrow");
  h += "</h1><p>Board time: " + String(clock) + (fakeOffset ? " (test time)" : "") + "</p><ul>";
  for (int i = 0; i < NBINS; i++) {
    long next = today + (now.tm_hour >= REMIND_UNTIL ? 1 : 0);
    while (!collectedOn(BINS[i], next)) next++;
    h += "<li><b style='color:rgb(" + String(BINS[i].r * 5) + "," + BINS[i].g * 5 + "," + BINS[i].b * 5 + ")'>&#9679;</b> " +
         BINS[i].name + ": " + dateText(next) + "</li>";
  }
  h += F("</ul><form method=post action=/done><button>Bins are out</button></form>");
  server.send(200, "text/html", h);
}

void markDone() {
  long day = reminderDay(localNow());
  if (day < 0) return;
  doneFor = day;
  if (!fakeOffset) prefs.putLong("doneFor", doneFor);  // test times are never saved
  Serial.printf("Done for day %ld\n", day);
}

// /test?at=2026-12-14T19:30 pretends it's that local time; /test?at=now goes back to the real clock.
void handleTest() {
  String at = server.arg("at");
  struct tm want = {};
  if (at == "now") { fakeOffset = 0; doneFor = prefs.getLong("doneFor", -1); }
  else if (sscanf(at.c_str(), "%d-%d-%dT%d:%d", &want.tm_year, &want.tm_mon, &want.tm_mday, &want.tm_hour, &want.tm_min) == 5) {
    want.tm_year -= 1900; want.tm_mon -= 1; want.tm_isdst = -1;
    fakeOffset = mktime(&want) - time(nullptr);
  }
  struct tm now = localNow();
  long day = reminderDay(now);
  char clock[32]; strftime(clock, sizeof clock, "%Y-%m-%d %H:%M", &now);
  String s = String(clock) + " -> ";
  if (day < 0) s += "off";
  else if (day == doneFor) s += "off (done)";
  else for (int i = 0; i < NBINS; i++) if (collectedOn(BINS[i], day)) s += String(BINS[i].name) + " ";
  server.send(200, "text/plain", s + "\n");
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  prefs.begin("bin-night");
  doneFor = prefs.getLong("doneFor", -1);
  WiFi.setHostname("bin-night");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  struct tm now; while (!getLocalTime(&now, 1000)) {}
  Serial.printf("Ready: http://bin-night.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  MDNS.begin("bin-night");
  server.on("/", handleRoot);
  server.on("/done", HTTP_POST, [] { markDone(); server.sendHeader("Location", "/"); server.send(303); });
  server.on("/test", handleTest);
  server.begin();
}

void loop() {
  server.handleClient();
  static unsigned long pressedAt = 0;
  if (digitalRead(BUTTON_PIN) == LOW) { if (!pressedAt) pressedAt = millis(); }
  else { if (pressedAt && millis() - pressedAt > 50) markDone(); pressedAt = 0; }
  showLed();
  delay(20);
}
