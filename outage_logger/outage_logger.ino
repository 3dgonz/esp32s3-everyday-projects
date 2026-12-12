// Internet outage logger for an ESP32-S3 board. Every 20 s it pings your router and
// connects to two public servers, and keeps a dated list of every drop and power cut.
// Page at http://outage-log.local/  CSV at /outages.csv
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <time.h>
#include "ping/ping_sock.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const int LED_PIN = 48;
const unsigned long CHECK_MS = 20000;  // one check every 20 s
const int FAILS_TO_COUNT = 2;          // two failed checks in a row (about 40 s) count as an outage
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";

enum Kind : uint8_t { NONE, INTERNET, ROUTER, POWER };
const char* KIND[] = {"OK", "Internet down", "Router or Wi-Fi down", "Power cut or unplugged"};
struct Outage { uint32_t start, end; Kind kind; };
const int MAX_LOG = 60;
Outage logBook[MAX_LOG]; int logCount = 0;  // oldest first, kept in flash

Kind state = NONE, failKind = NONE, forced = NONE;
int fails = 0; unsigned long failStartMs = 0, forcedUntil = 0, lastCheck = 0, lastSeenSave = 0;
bool inOutage = false;
WebServer server(80);
Preferences prefs;

bool clockSet() { return time(nullptr) > 1700000000; }
uint32_t msToEpoch(unsigned long ms) { return time(nullptr) - (millis() - ms) / 1000; }

// ---- checks ----
static SemaphoreHandle_t pingDone; static int pingReplies;  // written by the ping task, read after it ends
bool pingOnce(IPAddress ip) {
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  ip_addr_t target = {}; IP_ADDR4(&target, ip[0], ip[1], ip[2], ip[3]);
  cfg.target_addr = target; cfg.count = 3; cfg.interval_ms = 300; cfg.timeout_ms = 1000;
  esp_ping_callbacks_t cb = {};
  cb.on_ping_success = [](esp_ping_handle_t, void*) { pingReplies++; };
  cb.on_ping_end = [](esp_ping_handle_t, void*) { xSemaphoreGive(pingDone); };
  esp_ping_handle_t h; pingReplies = 0;
  if (esp_ping_new_session(&cfg, &cb, &h) != ESP_OK) return false;
  esp_ping_start(h);
  xSemaphoreTake(pingDone, pdMS_TO_TICKS(5000));
  esp_ping_delete_session(h);
  return pingReplies > 0;
}

bool reachable(const char* ip, uint16_t port) {
  WiFiClient c; bool ok = c.connect(ip, port, 3000); c.stop(); return ok;
}

Kind checkNow() {
  if (forced != NONE && millis() < forcedUntil) return forced;  // /test simulation
  forced = NONE;
  if (WiFi.status() != WL_CONNECTED) return ROUTER;
  if (!pingOnce(WiFi.gatewayIP())) return ROUTER;
  if (reachable("1.1.1.1", 443) || reachable("8.8.8.8", 443)) return NONE;
  return INTERNET;
}

// ---- log ----
void saveLog() { prefs.putBytes("log", logBook, sizeof(Outage) * logCount); prefs.putInt("count", logCount); }
void addOutage(uint32_t start, uint32_t end, Kind kind) {
  if (logCount == MAX_LOG) { memmove(logBook, logBook + 1, sizeof(Outage) * (MAX_LOG - 1)); logCount--; }
  logBook[logCount++] = {start, end, kind};
  saveLog();
  Serial.printf("Logged: %s for %lu s\n", KIND[kind], (unsigned long)(end - start));
}

void runCheck() {
  Kind k = checkNow();
  if (k == NONE) {
    if (inOutage && clockSet()) addOutage(msToEpoch(failStartMs), time(nullptr), failKind);
    inOutage = false; fails = 0; state = NONE;
    return;
  }
  if (fails == 0) { failStartMs = millis() - CHECK_MS / 2; failKind = k; }  // started since the last good check
  if (k == ROUTER) failKind = ROUTER;  // the bigger fault wins
  if (++fails >= FAILS_TO_COUNT) { inOutage = true; state = failKind; }
  Serial.printf("Check failed (%d): %s\n", fails, KIND[k]);
}

// ---- page ----
String when(uint32_t t) { time_t tt = t; struct tm d; localtime_r(&tt, &d); char s[24]; strftime(s, sizeof s, "%a %e %b %H:%M", &d); return s; }
String mins(uint32_t s) { return s < 120 ? String(s) + " s" : String((s + 30) / 60) + " min"; }

void handleRoot() {
  uint32_t now = time(nullptr), down24 = 0, down7 = 0; int n24 = 0, n7 = 0;
  for (int i = 0; i < logCount; i++) {
    uint32_t len = logBook[i].end - logBook[i].start;
    if (logBook[i].end > now - 86400) { n24++; down24 += len; }
    if (logBook[i].end > now - 7 * 86400) { n7++; down7 += len; }
  }
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><title>Outage log</title>"
               "<body style='font-family:system-ui;margin:2em;max-width:36em'><h1>");
  h += state == NONE ? "Online" : KIND[state];
  h += "</h1><p>Last 24 hours: " + String(n24) + " outages, " + mins(down24) + " down.<br>Last 7 days: " + n7 +
       " outages, " + mins(down7) + " down.</p><table border=1 cellpadding=4 style='border-collapse:collapse'>"
       "<tr><th>Started</th><th>Lasted</th><th>What</th></tr>";
  for (int i = logCount - 1; i >= 0; i--)
    h += "<tr><td>" + when(logBook[i].start) + "</td><td>" + mins(logBook[i].end - logBook[i].start) + "</td><td>" + KIND[logBook[i].kind] + "</td></tr>";
  h += F("</table><p><a href=/outages.csv>Download CSV</a></p>");
  server.send(200, "text/html", h);
}

void handleCsv() {
  String c = "start,end,seconds,what\n";
  for (int i = 0; i < logCount; i++) {
    char a[24], b[24]; time_t s = logBook[i].start, e = logBook[i].end; struct tm d;
    localtime_r(&s, &d); strftime(a, sizeof a, "%Y-%m-%d %H:%M:%S", &d);
    localtime_r(&e, &d); strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &d);
    c += String(a) + "," + b + "," + (logBook[i].end - logBook[i].start) + "," + KIND[logBook[i].kind] + "\n";
  }
  server.send(200, "text/csv", c);
}

// /test?fail=internet|router&minutes=2 makes every check fail for that long, to try the log and the LED.
void handleTest() {
  String f = server.arg("fail");
  forced = f == "internet" ? INTERNET : f == "router" ? ROUTER : NONE;
  forcedUntil = millis() + server.arg("minutes").toFloat() * 60000;
  server.send(200, "text/plain", String("Simulating: ") + KIND[forced] + "\n");
}

void showLed() {
  bool on = (millis() / 400) % 2;
  if (state == INTERNET) rgbLedWrite(LED_PIN, on ? 40 : 0, 0, 0);       // flashing red
  else if (state == ROUTER) rgbLedWrite(LED_PIN, on ? 40 : 0, on ? 7 : 0, 0);  // flashing amber
  else rgbLedWrite(LED_PIN, 0, 3, 0);                                  // faint green: all good
}

void setup() {
  Serial.begin(115200);
  pingDone = xSemaphoreCreateBinary();
  prefs.begin("outages");
  logCount = constrain((int)prefs.getInt("count", 0), 0, MAX_LOG);
  prefs.getBytes("log", logBook, sizeof(Outage) * logCount);
  WiFi.setHostname("outage-log");
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  server.on("/", handleRoot); server.on("/outages.csv", handleCsv); server.on("/test", handleTest);
  server.begin();
}

void loop() {
  server.handleClient();
  static bool mdnsUp = false;
  if (!mdnsUp && WiFi.status() == WL_CONNECTED) mdnsUp = MDNS.begin("outage-log");
  // Once the clock is set after a start-up, log the gap since the board was last seen running.
  static bool bootLogged = false;
  if (!bootLogged && clockSet()) {
    bootLogged = true;
    uint32_t lastSeen = prefs.getUInt("lastSeen", 0), now = time(nullptr);
    if (lastSeen && now - lastSeen > 6 * 60 && esp_reset_reason() == ESP_RST_POWERON) addOutage(lastSeen, now, POWER);
    Serial.printf("Clock set. http://outage-log.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  }
  if (clockSet() && (millis() - lastSeenSave > 5 * 60000UL || !lastSeenSave)) {  // every 5 min
    lastSeenSave = millis(); prefs.putUInt("lastSeen", time(nullptr));
  }
  if (millis() - lastCheck > CHECK_MS) { lastCheck = millis(); runCheck(); }
  showLed();
  delay(20);
}
