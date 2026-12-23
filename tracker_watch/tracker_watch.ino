// Tracker watch: warns you when an item tracker (AirTag, SmartTag, Tile, Google Find Hub tag...) that isn't
// near its owner keeps turning up wherever you go. Made for the car or a bag, powered from USB.
// Reproduces the detection rule of AirGuard (Heinrich, Bittner and Hollick, arXiv:2202.11813) on an ESP32-S3.
// The phone app uses GPS locations; this board has no GPS, so it uses the Wi-Fi networks it can see as places.
// LED: dim green = watching, nothing following; short blue blink = a tracker away from its owner is near
// (common in car parks, not a warning on its own); flashing red = a tracker has followed you (30 min, 3 places).
// Hold BOOT 1.5 s = "I know about it": stop flagging the trackers flagged now (until they change address).
// Page: join the board's own Wi-Fi "tracker-watch" and open http://192.168.4.1/ (or http://tracker-watch.local/
// on your home Wi-Fi if you set it in secrets.h). Serial 115200: a JSON line a minute; type "help".
// Board: ESP32S3 Dev Module, PSRAM OPI, Flash 16MB, Partition "16M Flash (3MB APP/9.9MB FATFS)".
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <FFat.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include "tracker_logic.h"
#include "scenarios.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef AP_PASSWORD
#define AP_PASSWORD "change-this-password"   // 8+ characters; the board's own Wi-Fi for the page
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""                          // optional: your home Wi-Fi, for the page when parked at home
#define WIFI_PASSWORD ""
#endif
#ifndef BRIGHT
#define BRIGHT 24                             // LED brightness 0-255
#endif

const int LED_PIN = 48, BUTTON_PIN = 0;
const uint32_t WIFI_SCAN_EVERY = 60;          // seconds between Wi-Fi place checks
const uint32_t PLACE_VALID = 180;             // a place reading older than this counts as "unknown"
const uint32_t SAVE_EVERY = 300;              // seconds between saves to flash (and on every change of flag)
const char* STATE_FILE = "/tracker_watch.bin";
const uint32_t STATE_MAGIC = 0x54573032;      // "TW02" (change when Saved changes shape)

using namespace tw;

// ------------------------------------------------------------ state (kept in flash across power cycles)
struct Saved {
  uint32_t magic;
  uint32_t clock;     // seconds the board has been running, over all trips
  uint16_t trip;      // power-ups so far
  PlaceBook book;
  Table table;
};
Saved* st;            // in PSRAM

uint32_t bootClock = 0, simOffset = 0;
uint32_t clk() { return bootClock + millis() / 1000 + simOffset; }

// ------------------------------------------------------------ radio input
QueueHandle_t advQ;
volatile uint32_t advDrops = 0, advTotal = 0;
volatile bool bleScanDone = false;
BLEScan* scan;

class Cb : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice d) override {
    advTotal++;
    Adv a;
    uint8_t* raw = d.getAddress().getNative();
    for (int i = 0; i < 6; i++) a.mac[i] = raw[5 - i];   // NimBLE keeps it little-endian; store as displayed
    a.rssi = d.getRSSI();
    size_t n = d.getPayloadLength();
    a.len = n > 31 ? 31 : n;
    memcpy(a.data, d.getPayload(), a.len);
    if (xQueueSend(advQ, &a, 0) != pdTRUE) advDrops++;
  }
};
void onBleScanDone(BLEScanResults) { bleScanDone = true; }

void startBleScan() {
  scan->clearResults();
  bleScanDone = false;
  scan->start(30, onBleScanDone, false);   // 30 s windows, restarted from loop() (keeps the result list small)
}

// ------------------------------------------------------------ places from Wi-Fi
uint16_t place = 0;          // current place number, 0 = unknown
uint32_t placeAt = 0;        // clk() of the last good place reading
int lastAps = 0, scanErrors = 0;
uint32_t lastScanStart = 0;
bool scanning = false;
uint16_t simPlaceSeed = 0;   // used by the "sim" command instead of real Wi-Fi
bool logScans = false;       // "scans on" prints each Wi-Fi fingerprint (hashes only)

void wifiPlaceStep() {
  uint32_t now = clk();
  if (!scanning && (lastScanStart == 0 || now - lastScanStart >= WIFI_SCAN_EVERY) && !simPlaceSeed) {
    if (WiFi.scanNetworks(true, false, false, 120) == WIFI_SCAN_FAILED) { scanErrors++; lastScanStart = now; return; }
    scanning = true; lastScanStart = now;
    return;
  }
  if (!scanning) return;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) return;
  scanning = false;
  if (n < 0) { scanErrors++; return; }
  // strongest usable access points first
  int idx[64]; int m = 0;
  for (int i = 0; i < n && m < 64; i++) if (usableBssid(WiFi.BSSID(i))) idx[m++] = i;
  for (int a = 1; a < m; a++) for (int b = a; b > 0 && WiFi.RSSI(idx[b]) > WiFi.RSSI(idx[b - 1]); b--) { int t = idx[b]; idx[b] = idx[b - 1]; idx[b - 1] = t; }
  Fingerprint fp; fp.n = 0;
  for (int i = 0; i < m && fp.n < FP_MAX; i++) fp.h[fp.n++] = hashBssid(WiFi.BSSID(idx[i]));
  lastAps = m;
  place = st->book.lookup(fp);
  placeAt = now;
  if (logScans) {   // hashed access points only (no names or addresses), for replaying place matching on a desktop
    Serial.printf("{\"scan\":%u,\"place\":%u,\"h\":[", now, place);
    for (int i = 0; i < fp.n; i++) Serial.printf("%s%lu", i ? "," : "", (unsigned long)fp.h[i]);
    Serial.println("]}");
  }
  WiFi.scanDelete();
}
uint16_t currentPlace() { return (placeAt && clk() - placeAt <= PLACE_VALID) ? place : 0; }

// ------------------------------------------------------------ counting what we hear (for the minute log)
struct Seen { uint32_t h[192]; uint16_t n = 0; void clear() { n = 0; }
  bool add(uint32_t x) { for (int i = 0; i < n; i++) if (h[i] == x) return false; if (n < 192) h[n++] = x; return true; } };
Seen minuteSeen, sessionSeen;
uint16_t minuteCount[K_COUNT][2], sessionCount[K_COUNT][2];   // unique addresses by [kind][separated?]
uint32_t minuteTrackerAdvs = 0;

bool dirty = false;
int lastFlagged = 0;

void handleAdv(const Adv& a) {
  Parsed p = parseAdv(a.data, a.len);
  if (p.kind == K_NONE) return;
  minuteTrackerAdvs++;
  uint32_t key = hashBssid(a.mac) ^ (p.kind * 0x9E3779B1u) ^ (p.state * 0x85EBCA6Bu);
  int sep = p.state != S_NEAR_OWNER;
  if (minuteSeen.add(key)) minuteCount[p.kind][sep]++;
  if (sessionSeen.add(key)) sessionCount[p.kind][sep]++;
  if (st->table.sighting(a.mac, p, a.rssi, clk(), st->trip, currentPlace()) >= 0) dirty = true;
}

// ------------------------------------------------------------ saving
bool fsOk = false;
uint32_t lastSave = 0;
void saveState() {
  if (!fsOk) return;
  st->clock = clk();
  File f = FFat.open("/tw.tmp", FILE_WRITE);
  if (!f) return;
  size_t w = f.write((const uint8_t*)st, sizeof(Saved));
  f.close();
  if (w == sizeof(Saved)) { FFat.remove(STATE_FILE); FFat.rename("/tw.tmp", STATE_FILE); }
  lastSave = millis() / 1000; dirty = false;
}
void loadState() {
  memset(st, 0, sizeof(Saved));
  bool ok = false;
  if (fsOk && FFat.exists(STATE_FILE)) {
    File f = FFat.open(STATE_FILE, FILE_READ);
    ok = f && f.size() == sizeof(Saved) && f.read((uint8_t*)st, sizeof(Saved)) == sizeof(Saved) && st->magic == STATE_MAGIC;
    if (f) f.close();
  }
  if (!ok) { memset(st, 0, sizeof(Saved)); st->magic = STATE_MAGIC; st->book.nextId = 1; }
  st->trip++;
  bootClock = st->clock;
}

// ------------------------------------------------------------ LED and button
void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }
uint32_t pressStart = 0, whiteUntil = 0;
bool waitRelease = false;
void ledStep() {
  uint32_t ms = millis();
  if (ms < whiteUntil) { led(BRIGHT, BRIGHT, BRIGHT); return; }
  if (st->table.flagged()) { led((ms / 300) % 2 ? BRIGHT * 2 : 0, 0, 0); return; }
  if (st->table.nearbyNow(clk()) && ms % 3000 < 120) { led(0, 0, BRIGHT); return; }
  led(0, BRIGHT / 3, 0);
}
void buttonStep() {
  bool down = digitalRead(BUTTON_PIN) == LOW;
  if (!down) { pressStart = 0; waitRelease = false; return; }
  if (waitRelease) return;
  if (!pressStart) pressStart = millis();
  if (millis() - pressStart > 1500) {
    int c = st->table.ignoreFlagged();
    Serial.printf("{\"event\":\"ignored\",\"count\":%d}\n", c);
    saveState(); whiteUntil = millis() + 800; waitRelease = true;
  }
}

// ------------------------------------------------------------ web page
WebServer server(80);
String macShort(const uint8_t* m) { char b[16]; snprintf(b, sizeof b, "%02X:%02X:…", m[0], m[1]); return b; }
String ago(uint32_t s) {
  if (s < 90) return String(s) + " s";
  if (s < 5400) return String(s / 60) + " min";
  return String(s / 3600.0f, 1) + " h";
}
void pageRoot() {
  uint32_t now = clk();
  int fl = st->table.flagged();
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><meta http-equiv=refresh content=20>"
               "<title>Tracker watch</title><style>body{font-family:system-ui;margin:16px;max-width:760px}"
               "table{border-collapse:collapse;width:100%;font-size:14px}td,th{padding:5px;border-bottom:1px solid #ddd;text-align:left}"
               ".bad{background:#fde2e1}.b{padding:12px;border-radius:8px;margin:10px 0}button{font-size:16px;padding:10px 14px}</style>"
               "<h2>Tracker watch</h2>");
  if (fl) h += "<div class='b bad'><b>" + String(fl) + " tracker" + (fl > 1 ? "s have" : " has") +
               " been with you</b> for 30+ minutes at 3+ places. Check the car or bag (boot, wheel arches, under seats, "
               "bag linings). If you know whose it is, tap the button.</div><form method=post action=/ignore><button>I know about these</button></form>";
  else h += "<div class='b' style='background:#e5f5e8'>Nothing has followed you.</div>";
  h += "<p>Trip " + String(st->trip) + " · place " + String(currentPlace()) + " (" + String(lastAps) + " Wi-Fi networks) · " +
       String(st->table.nearbyNow(now)) + " tracker(s) away from their owner within range now.</p>";
  h += F("<table><tr><th>Tracker</th><th>ID</th><th>With you</th><th>Seen</th><th>Places</th><th>Trips</th><th>Last</th><th>Signal</th></tr>");
  for (int i = 0; i < st->table.n; i++) {
    Track& t = st->table.t[i];
    bool f = t.alerted && !t.ignored;
    h += String("<tr") + (f ? " class=bad" : "") + "><td>" + kindName(t.kind) + (t.ignored ? " (ignored)" : "") + "</td><td>" + macShort(t.mac) +
         "</td><td>" + ago(t.span) + "</td><td>" + t.sightings + "×</td><td>" + t.nplaces + "</td><td>" + t.trips + "</td><td>" +
         ago(now - t.last) + " ago</td><td>" + t.rssi + " dBm</td></tr>";
  }
  h += F("</table><p style='color:#666;font-size:13px'>Only trackers away from their owner are listed. Addresses are shortened. "
         "A tracker is flagged after 3+ sightings over 30+ minutes at 3+ Wi-Fi places (offline iPhones/Macs: 150 min; Tile: 4 places), "
         "after AirGuard (Heinrich et al., 2022).</p>");
  server.send(200, "text/html; charset=utf-8", h);
}
void pageApi() {
  uint32_t now = clk();
  String j = "{\"clock\":" + String(now) + ",\"up\":" + String(millis() / 1000) + ",\"reset_reason\":" + String((int)esp_reset_reason()) + ",\"trip\":" + st->trip + ",\"place\":" + currentPlace() + ",\"aps\":" + lastAps +
             ",\"flagged\":" + st->table.flagged() + ",\"near_now\":" + st->table.nearbyNow(now) + ",\"heap\":" + ESP.getFreeHeap() +
             ",\"tracks\":[";
  for (int i = 0; i < st->table.n; i++) {
    Track& t = st->table.t[i];
    if (i) j += ",";
    j += "{\"kind\":\"" + String(kindKey(t.kind)) + "\",\"id\":\"" + macShort(t.mac) + "\",\"span\":" + t.span + ",\"sightings\":" +
         t.sightings + ",\"places\":" + t.nplaces + ",\"trips\":" + t.trips + ",\"ago\":" + (now - t.last) + ",\"rssi\":" + t.rssi +
         ",\"flagged\":" + ((t.alerted && !t.ignored) ? "true" : "false") + ",\"ignored\":" + (t.ignored ? "true" : "false") + "}";
  }
  server.send(200, "application/json", j + "]}");
}
void pageIgnore() {
  int c = st->table.ignoreFlagged();
  saveState();
  Serial.printf("{\"event\":\"ignored\",\"count\":%d,\"from\":\"web\"}\n", c);
  server.sendHeader("Location", "/"); server.send(303);
}

// ------------------------------------------------------------ serial commands
void printTracks() {
  uint32_t now = clk();
  for (int i = 0; i < st->table.n; i++) {
    Track& t = st->table.t[i];
    Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X %-22s span %5us sightings %3u places %u trips %u last %us ago rssi %d%s%s\n",
                  t.mac[0], t.mac[1], t.mac[2], t.mac[3], t.mac[4], t.mac[5], kindName(t.kind), t.span, t.sightings, t.nplaces,
                  t.trips, now - t.last, t.rssi, t.alerted ? " FLAGGED" : "", t.ignored ? " (ignored)" : "");
  }
  Serial.printf("%u tracks, %d flagged\n", st->table.n, st->table.flagged());
}
// A scripted 36-minute drive with a separated AirTag, fed through the same path as real advertisements,
// one simulated minute per second. Moves the board's clock on by 36 minutes and adds made-up places.
void runSim() {
  Adv a; memset(&a, 0, sizeof a);
  const uint8_t mac[6] = {0xC0, 0xDE, 0x5E, 0x1F, 0x00, 0x01};
  memcpy(a.mac, mac, 6); a.rssi = -63;
  a.len = advFindMy(a.data, 1, true);   // 31 bytes, fits Adv::data
  for (int m = 0; m < 36; m++) {
    simPlaceSeed = 40000 + m / 3;   // new place every 3 minutes
    Fingerprint fp; fp.n = 6;
    for (int i = 0; i < 6; i++) { uint8_t b[6] = {0x00, 0x22, uint8_t(simPlaceSeed >> 8), uint8_t(simPlaceSeed), uint8_t(i), 0x01}; fp.h[i] = hashBssid(b); }
    place = st->book.lookup(fp); placeAt = clk();
    for (int k = 0; k < 6; k++) { handleAdv(a); simOffset += 10; placeAt = clk(); }
    int i = st->table.find(mac);
    Serial.printf("{\"sim_minute\":%d,\"place\":%u,\"span\":%u,\"sightings\":%u,\"places\":%u,\"flagged\":%d}\n", m + 1, place,
                  st->table.t[i].span, st->table.t[i].sightings, st->table.t[i].nplaces, st->table.flagged());
    uint32_t until = millis() + 1000;
    while (millis() < until) { ledStep(); server.handleClient(); delay(5); }
  }
  simPlaceSeed = 0; placeAt = 0;
  saveState();
}
// The scripted cases build whole tracker tables on the stack (about 7 KB each), more than loop() has spare,
// so they run in their own task with a 48 KB stack while loop() waits.
volatile bool selftestDone;
void selftestTask(void*) {
  uint32_t t0 = micros();
  int n = 0;
  int fails = runScenarios([&](const char* name, bool ok, long got) { n++; Serial.printf("%s  %s (got %ld)\n", ok ? "PASS" : "FAIL", name, got); });
  Serial.printf("selftest: %d of %d passed in %lu ms\n", n - fails, n, (unsigned long)((micros() - t0) / 1000));
  selftestDone = true;
  vTaskDelete(nullptr);
}
void runSelftest() {
  selftestDone = false;
  if (xTaskCreatePinnedToCore(selftestTask, "selftest", 48 * 1024, nullptr, 1, nullptr, 1) != pdPASS) { Serial.println("selftest: no memory"); return; }
  while (!selftestDone) delay(10);
}
void serialStep() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (line.length() < 60) line += c; continue; }
    line.trim();
    if (line == "selftest") runSelftest();
    else if (line == "dump") printTracks();
    else if (line == "sim") runSim();
    else if (line == "save") { saveState(); Serial.println("saved"); }
    else if (line == "scans on" || line == "scans off") { logScans = line == "scans on"; Serial.println(line); }
    else if (line == "forget yes") { memset(&st->table, 0, sizeof(Table)); st->book = PlaceBook(); saveState(); Serial.println("forgotten"); }
    else if (line.length()) Serial.println("commands: selftest, dump, sim, save, scans on|off, forget yes");
    line = "";
  }
}

// ------------------------------------------------------------ minute log
uint32_t lastMinute = 0;
void minuteLog() {
  Serial.printf("{\"clock\":%u,\"up\":%lu,\"trip\":%u,\"place\":%u,\"aps\":%d,\"adv\":%lu,\"tracker_adv\":%lu,\"drops\":%lu,\"scan_err\":%d,",
                clk(), millis() / 1000, st->trip, currentPlace(), lastAps, (unsigned long)advTotal, (unsigned long)minuteTrackerAdvs,
                (unsigned long)advDrops, scanErrors);
  Serial.print("\"near\":{");
  bool first = true;
  for (int k = 1; k < K_COUNT; k++) if (minuteCount[k][0]) { Serial.printf("%s\"%s\":%u", first ? "" : ",", kindKey(k), minuteCount[k][0]); first = false; }
  Serial.print("},\"away\":{");
  first = true;
  for (int k = 1; k < K_COUNT; k++) if (minuteCount[k][1]) { Serial.printf("%s\"%s\":%u", first ? "" : ",", kindKey(k), minuteCount[k][1]); first = false; }
  Serial.print("},\"session_near\":{");
  first = true;
  for (int k = 1; k < K_COUNT; k++) if (sessionCount[k][0]) { Serial.printf("%s\"%s\":%u", first ? "" : ",", kindKey(k), sessionCount[k][0]); first = false; }
  Serial.print("},\"session_away\":{");
  first = true;
  for (int k = 1; k < K_COUNT; k++) if (sessionCount[k][1]) { Serial.printf("%s\"%s\":%u", first ? "" : ",", kindKey(k), sessionCount[k][1]); first = false; }
  Serial.printf("},\"tracks\":%u,\"flagged\":%d,\"places_known\":%u,\"ip\":\"%s\",\"heap\":%u,\"psram\":%u}\n", st->table.n,
                st->table.flagged(), st->book.count, WiFi.localIP().toString().c_str(), ESP.getFreeHeap(), ESP.getFreePsram());
  memset(minuteCount, 0, sizeof minuteCount); minuteSeen.clear(); minuteTrackerAdvs = 0; advTotal = 0;
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  led(BRIGHT, BRIGHT, BRIGHT);
  st = (Saved*)ps_malloc(sizeof(Saved));
  if (!st) st = (Saved*)malloc(sizeof(Saved));
  fsOk = FFat.begin(true);
  loadState();
  Serial.printf("\n{\"event\":\"boot\",\"trip\":%u,\"clock\":%u,\"tracks\":%u,\"fs\":%d,\"state_bytes\":%u,\"reset_reason\":%d}\n",
                st->trip, st->clock, st->table.n, fsOk, (unsigned)sizeof(Saved), (int)esp_reset_reason());

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("tracker-watch", AP_PASSWORD);
  if (strlen(WIFI_SSID)) WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  MDNS.begin("tracker-watch");
  server.on("/", pageRoot);
  server.on("/api", pageApi);
  server.on("/ignore", HTTP_POST, pageIgnore);
  server.begin();

  advQ = xQueueCreate(128, sizeof(Adv));
  BLEDevice::init("");
  scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new Cb(), true, false);   // every advertisement, raw bytes
  scan->setActiveScan(false);                                   // listen only, never ask trackers for more
  scan->setInterval(100);
  scan->setWindow(99);
  startBleScan();
  st->table.forgetOld(clk());
  saveState();
}

void loop() {
  Adv a;
  int k = 0;
  while (k++ < 64 && xQueueReceive(advQ, &a, 0) == pdTRUE) handleAdv(a);
  if (bleScanDone) startBleScan();
  wifiPlaceStep();
  int fl = st->table.flagged();
  if (fl != lastFlagged) {
    if (fl > lastFlagged) Serial.printf("{\"event\":\"flagged\",\"count\":%d}\n", fl);
    lastFlagged = fl; saveState();
  }
  uint32_t up = millis() / 1000;
  if (up - lastMinute >= 60) { lastMinute = up; minuteLog(); st->table.forgetOld(clk()); }
  if (dirty && up - lastSave >= SAVE_EVERY) saveState();
  if (!dirty && up - lastSave >= 3600) saveState();   // keep the clock moving even on quiet days
  ledStep();
  buttonStep();
  serialStep();
  server.handleClient();
  delay(2);
}
