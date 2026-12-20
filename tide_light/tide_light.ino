// Tide light for an ESP32-S3 board with an RGB LED on GPIO48.
// Green: the tide suits you now. Amber: under 30 minutes left. Blue: good within two hours. Off: not now, or night.
// Uses LINZ's tide tables, fetched once and kept in flash. Phone page at http://tide-light.local/
// Not for navigation: wind and air pressure shift the real sea, and this only knows the table.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <FFat.h>
#include <time.h>
#include "tide_logic.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// ---------- Your beach ----------
const char* PORT = "Auckland";            // spelt as in LINZ's file names: "Manu Bay", "Port Taranaki", "Whitianga"...
const int UP_FROM = 6, UP_TO = 21;        // the hours you'd go; the light stays off outside them
Rule rule = {true, 2.0};                  // starting rule: good above 2.0 m. Change it on the phone page.

const int LED_PIN = 48, BRIGHT = 40;      // 0-255
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";
const char* NAMES[] = {"No tide table yet", "Good now", "Nearly over", "Good soon", "Not yet"};
const char* COLOURS[] = {"#a33", "#1f8a45", "#b86e00", "#2459c4", "#555"};

std::vector<Turn> tides;
std::vector<Window> good;
State state = NO_TABLE;
long ahead = 0;                           // /test?hours=5 pretends it's five hours later
int forced = -1;                          // /test?show=good for checking the LED
WebServer server(80);
Preferences prefs;

int64_t nowTime() { return time(nullptr) + ahead; }

// ---------- The tables ----------
String fileFor(int year) {                // "Manu Bay", 2026 -> Manu%20Bay%202026.csv, for the web and for flash
  String name = String(PORT) + " " + year + ".csv", out;
  for (unsigned i = 0; i < name.length(); i++) {
    char c = name[i], hex[4];
    if (isalnum(c) || c == '.' || c == '-') out += c;
    else { snprintf(hex, sizeof hex, "%%%02X", (uint8_t)c); out += hex; }
  }
  return out;
}

bool readTable(int year, std::vector<Turn>& into) {
  File f = FFat.open("/" + fileFor(year));
  if (!f) return false;
  size_t before = into.size();
  while (f.available()) parseRow(f.readStringUntil('\n').c_str(), into);
  return into.size() - before > 1300;     // a full year is about 1,410 highs and lows
}

bool fetchTable(int year) {
  NetworkClientSecure tls; tls.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(15000);
  http.begin(tls, "https://static.charts.linz.govt.nz/tide-tables/maj-ports/csv/" + fileFor(year));
  int code = http.GET();
  if (code != 200) { Serial.printf("LINZ table %d: HTTP %d\n", year, code); http.end(); return false; }
  String csv = http.getString();
  http.end();
  File f = FFat.open("/" + fileFor(year), "w");
  bool saved = f && f.print(csv) == csv.length();
  f.close();
  std::vector<Turn> check;
  if (saved && readTable(year, check)) { Serial.printf("Saved %s %d: %d highs and lows\n", PORT, year, check.size()); return true; }
  FFat.remove("/" + fileFor(year));       // half a file is worse than none
  Serial.printf("LINZ table %d was incomplete\n", year);
  return false;
}

// This year's and next year's, plus last year's for the first few hours of January.
void loadTables() {
  static int have = 0;
  static unsigned long lastTry = 0, wait = 60000;
  int year = localParts(nowTime()).tm_year + 1900;
  if (have == year || (lastTry && millis() - lastTry < wait)) return;
  lastTry = millis();
  std::vector<Turn> v;
  bool all = true;
  wait = 86400000;                        // if only next year's is missing, look again tomorrow
  for (int y = year - 1; y <= year + 1; y++) {
    if (readTable(y, v) || (WiFi.status() == WL_CONNECTED && fetchTable(y) && readTable(y, v))) continue;
    if (y >= year) all = false;
    if (y == year) wait = 60000;          // no table for today: keep trying every minute
  }
  tides.swap(v);
  if (all) have = year;
  Serial.printf("%d highs and lows loaded\n", tides.size());
}

// ---------- The light ----------
void think() {
  int64_t now = nowTime();
  good = goodTimes(tides, rule, now, 7, UP_FROM, UP_TO);
  state = stateNow(good, now, segmentAt(tides, now) >= 0);
}

void showLed() {
  int hour = localParts(nowTime()).tm_hour, v = forced >= 0 ? forced : state;
  if (forced < 0 && (hour < UP_FROM || hour >= UP_TO)) v = WAIT;        // dark at night, whatever happens
  switch (v) {
    case GOOD:   rgbLedWrite(LED_PIN, 0, BRIGHT, 0); break;
    case ENDING: rgbLedWrite(LED_PIN, BRIGHT, BRIGHT / 4, 0); break;
    case SOON:   rgbLedWrite(LED_PIN, 0, 0, BRIGHT); break;
    case WAIT:   rgbLedWrite(LED_PIN, 0, 0, 0); break;
    default:     rgbLedWrite(LED_PIN, 8, 0, 0);                         // dim red: no table or no clock
  }
}

// ---------- The phone page ----------
String clockText(int64_t t, const char* form = "%I:%M %p") {
  struct tm l = localParts(t);
  char b[32]; strftime(b, sizeof b, form, &l);
  return String(b[0] == '0' ? b + 1 : b);
}

String curve(int64_t now) {               // three hours back, twenty-one ahead
  float top = -9, bottom = 9;
  for (auto& t : tides) { top = max(top, t.h); bottom = min(bottom, t.h); }
  auto y = [&](float h) { return 10 + 130 * (top - h) / (top - bottom); };
  String s = F("<svg viewBox='0 0 480 165' width=100%><polyline fill=none stroke=#2459c4 stroke-width=3 points='");
  for (int m = 0; m <= 1440; m += 15) {
    float h = heightAt(tides, now + (m - 180) * 60);
    if (!isnan(h)) s += String(m / 3) + "," + String(y(h), 1) + " ";
  }
  s += "'/><path d='M0 " + String(y(rule.level), 1) + "H480' stroke=#1f8a45 stroke-dasharray=6 />"
       "<path d='M60 5V145' stroke=#999 /><text x=64 y=9 font-size=12>now</text>";
  int64_t from = now - 10800, to = now + 75600;
  for (auto& t : tides) if (t.t > from && t.t < to) {
    int x = constrain((int)((t.t - from) / 180), 30, 450);
    s += "<text text-anchor=middle font-size=12 x=" + String(x) + " y=" + String(y(t.h) + 17, 0) + ">" +
         clockText(t.t) + "</text>";
  }
  return s + "</svg>";
}

void handleRoot() {
  int64_t now = nowTime();
  String h = F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<meta http-equiv=refresh content=300><title>Tide light</title><style>body{font-family:system-ui;margin:1.5em auto;"
    "max-width:32em;padding:0 1em;color:#222}td{padding:.2em 1.2em .2em 0}small{color:#555}input,select,button{font:inherit}</style>");
  h += String("<h1 style='color:") + COLOURS[state] + "'>" + NAMES[state] + "</h1>";
  int i = segmentAt(tides, now);
  if (i >= 0) {
    h += "<p>" + String(PORT) + ": about " + String(heightAt(tides, now), 1) + " m and " +
         (tides[i + 1].h > tides[i].h ? "rising" : "falling") + ". Next " + (tides[i + 1].h > tides[i].h ? "high" : "low") +
         " tide " + clockText(tides[i + 1].t) + ", " + String(tides[i + 1].h, 1) + " m.</p>" + curve(now) +
         "<h2>Good times this week</h2><table>";
    for (auto& w : good) h += "<tr><td>" + clockText(w.from, "%a %d %b") + "<td>" + clockText(w.from) + " to " + clockText(w.to);
    h += good.empty() ? "</table><p>None. Try another height.</p>" : "</table>";
  }
  h += String("<h2>What suits you</h2><form method=post action=/set>Tide <select name=when><option value=above") +
       (rule.above ? " selected" : "") + ">above<option value=below" + (rule.above ? "" : " selected") +
       "></select> <input name=level type=number step=0.1 min=-1 max=6 value=" + String(rule.level, 1) +
       "> m <button>Save</button></form><p><small>Tide times: LINZ. The real sea can be half a metre off in a storm. "
       "Not for navigation.</small></p>";
  server.send(200, "text/html", h);
}

void handleSet() {
  float level = server.arg("level").toFloat();
  if (!server.hasArg("when") || server.arg("level").isEmpty() || level < -1 || level > 6) { server.send(400, "text/plain", "Height must be -1 to 6 m\n"); return; }
  rule = {server.arg("when") != "below", level};
  prefs.putBytes("rule", &rule, sizeof rule);
  think();
  server.sendHeader("Location", "/"); server.send(303);
}

void handleApi() {
  int64_t now = nowTime();
  float h = heightAt(tides, now);
  String s = "{\"now\":" + String((long)now) + ",\"state\":\"" + NAMES[state] + "\",\"height\":" + (isnan(h) ? String("null") : String(h, 3)) +
             ",\"above\":" + (rule.above ? "true" : "false") + ",\"level\":" + String(rule.level, 2) + ",\"turns\":" + tides.size() +
             ",\"freeHeap\":" + ESP.getFreeHeap() + ",\"good\":[";
  for (size_t i = 0; i < good.size(); i++) s += String(i ? "," : "") + "[" + (long)good[i].from + "," + (long)good[i].to + "]";
  server.send(200, "application/json", s + "]}\n");
}

// /test?show=good|ending|soon|off|fault checks the LED. /test?hours=5 pretends it's 5 hours later. /test alone goes back.
void handleTest() {
  String s = server.arg("show");
  forced = s == "good" ? GOOD : s == "ending" ? ENDING : s == "soon" ? SOON : s == "off" ? WAIT : s == "fault" ? NO_TABLE : -1;
  ahead = constrain(server.arg("hours").toInt(), 0L, 8000L) * 3600;
  think();
  server.send(200, "text/plain", "Clock " + clockText(nowTime(), "%a %d %b %H:%M") + ", light " + (forced < 0 ? NAMES[state] : s.c_str()) + "\n");
}

void setup() {
  Serial.begin(115200);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  setenv("TZ", TZ_NZ, 1); tzset();
  prefs.begin("tide-light");
  if (prefs.getBytesLength("rule") == sizeof rule) prefs.getBytes("rule", &rule, sizeof rule);
  if (!FFat.begin(true)) Serial.println("No flash storage: choose the partition scheme with 9.9MB FATFS");
  WiFi.setHostname("tide-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.println("Wi-Fi OK, open http://tide-light.local/");
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  struct tm now; while (!getLocalTime(&now, 1000)) Serial.println("Waiting for the time");
  MDNS.begin("tide-light");
  server.on("/", handleRoot); server.on("/api", handleApi); server.on("/test", handleTest);
  server.on("/set", HTTP_POST, handleSet);
  server.begin();
}

void loop() {
  static unsigned long last = 0;
  static int said = -1;
  server.handleClient();
  if (!last || millis() - last > 5000) {
    last = millis();
    loadTables();
    think();
    if (state != said) { said = state; Serial.printf("%s: %s, %.2f m\n", clockText(nowTime(), "%a %H:%M").c_str(), NAMES[state], heightAt(tides, nowTime())); }
  }
  showLed();
  delay(20);
}
