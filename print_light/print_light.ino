// print_light: a 3D printer status light for the ESP32-S3's onboard RGB LED.
//
// Watches up to four printers on your own network, no cloud and no account:
//   Bambu Lab (X1, P1, A1, H2 ...) over the printer's local MQTT, with its LAN access code
//   Klipper printers through Moonraker (Creality K1 / K2, Voron, Sovol, Elegoo Neptune 4 ...)
// The LED shows the printer that most needs you:
//   red fast blink failed · amber blink paused · purple double blink access code refused
//   blue finished (until you press BOOT) · green breathing printing, faster in the last 10 minutes
//   off nothing to see (idle or switched off). Overnight everything but "failed" is dimmed.
// A page at http://<board address>/ lists every printer; /api gives the same as JSON.
// Read-only: it never sends the printer anything but a status request.
//
// Board: ESP32-S3 with a WS2812 RGB LED on GPIO48 (YD-ESP32-23 / ESP32-S3-DevKitC-1 N16R8).
// Arduino ESP32 core 3.x; libraries: PubSubClient 2.8, ArduinoJson 7.
// Settings: copy secrets.example.h to secrets.h and fill it in.

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <PubSubClient.h>
#include <time.h>
#include "printer_state.h"

struct PrinterConfig {
  Kind kind;
  const char* name;
  const char* address;      // IP or host name; Moonraker may add :port (default 7125)
  const char* serial;       // Bambu only: the printer's serial number
  const char* accessCode;   // Bambu: LAN access code. Moonraker: API key, or "" if it doesn't ask for one
};

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#define PRINTERS { Kind::Moonraker, "Printer", "192.168.1.60", "", "" },
#endif
#ifndef TIMEZONE
#define TIMEZONE "NZST-12NZDT,M9.5.0,M4.1.0/3"     // New Zealand, with daylight saving
#endif
#ifndef QUIET_FROM
#define QUIET_FROM 21                                // dim from 9 pm ...
#endif
#ifndef QUIET_TO
#define QUIET_TO 7                                   // ... to 7 am (set both the same to never dim)
#endif
#ifndef LED_BRIGHTNESS
#define LED_BRIGHTNESS 60                            // 0-255; the onboard LED is bright at 255
#endif
#ifndef NTP_SERVER
#define NTP_SERVER "pool.ntp.org"
#endif
#ifndef NEARLY_DONE_MIN
#define NEARLY_DONE_MIN 10
#endif

static const PrinterConfig CONFIG[] = { PRINTERS };
static const int N = sizeof(CONFIG) / sizeof(CONFIG[0]);
static_assert(N >= 1 && N <= 4, "list one to four printers in PRINTERS");

static const int LED_PIN = 48, BUTTON_PIN = 0;
static const uint32_t MOONRAKER_EVERY_MS = 5000;
static const uint32_t PUSHALL_EVERY_MS = 10 * 60 * 1000UL;  // full refresh; OpenBambuAPI asks for 5 min or more on a P1P

Printer printers[N];

// Per-printer connection bits
struct Link {
  WiFiClientSecure tls;
  PubSubClient mqtt{tls};
  uint32_t nextTry = 0, backoff = 5000, lastPushall = 0;
  int misses = 0;                  // Moonraker polls in a row that failed
  uint32_t lastOk = 0;
  State logged = State::Unknown;
};
Link links[N];
WebServer web(80);
Show shown = Show::Off;
bool timeKnown = false;

// ---------------------------------------------------------------- helpers
bool quietNow() {
  if (QUIET_FROM == QUIET_TO) return false;
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;           // no clock yet: don't dim
  timeKnown = true;
  int h = t.tm_hour;
  return QUIET_FROM < QUIET_TO ? (h >= QUIET_FROM && h < QUIET_TO) : (h >= QUIET_FROM || h < QUIET_TO);
}

void logChange(int i) {
  Printer& p = printers[i];
  if (p.state == links[i].logged) return;
  links[i].logged = p.state;
  Serial.printf("[%s] %s", CONFIG[i].name, stateName(p.state));
  if (p.percent >= 0) Serial.printf(" %d%%", p.percent);
  if (p.minutesLeft >= 0) Serial.printf(", %d min left", p.minutesLeft);
  if (p.job[0]) Serial.printf(", job %s", p.job);
  Serial.println();
}

// ---------------------------------------------------------------- Bambu Lab (local MQTT over TLS)
void bambuRequestAll(int i) {
  char topic[64];
  snprintf(topic, sizeof topic, "device/%s/request", CONFIG[i].serial);
  links[i].mqtt.publish(topic, "{\"pushing\":{\"sequence_id\":\"0\",\"command\":\"pushall\"}}");
  links[i].lastPushall = millis();
}

void bambuSetup(int i) {
  Link& L = links[i];
  L.tls.setInsecure();                // the printer's certificate is self-signed and names its serial, not its IP
  L.tls.setHandshakeTimeout(10);
  L.mqtt.setServer(CONFIG[i].address, 8883);
  L.mqtt.setBufferSize(16384);        // a full report is 2-3 KB without an AMS, more with one
  L.mqtt.setKeepAlive(30);
  L.mqtt.setSocketTimeout(10);
  L.mqtt.setCallback([i](char*, uint8_t* payload, unsigned int len) {
    if (applyBambuReport(printers[i], payload, len)) { links[i].lastOk = millis(); logChange(i); }
  });
}

void bambuLoop(int i) {
  Link& L = links[i];
  if (L.mqtt.connected()) {
    L.mqtt.loop();
    if (millis() - L.lastPushall > PUSHALL_EVERY_MS) bambuRequestAll(i);
    return;
  }
  if ((int32_t)(millis() - L.nextTry) < 0) return;
  char id[24];
  snprintf(id, sizeof id, "print-light-%06lx", (unsigned long)(ESP.getEfuseMac() & 0xffffff));
  if (L.mqtt.connect(id, "bblp", CONFIG[i].accessCode)) {
    char topic[64];
    snprintf(topic, sizeof topic, "device/%s/report", CONFIG[i].serial);
    L.mqtt.subscribe(topic);
    bambuRequestAll(i);
    L.backoff = 5000;
    Serial.printf("[%s] connected to the printer's MQTT\n", CONFIG[i].name);
    return;
  }
  int rc = L.mqtt.state();            // 4 bad user name or password, 5 not authorised
  if (rc == MQTT_CONNECT_BAD_CREDENTIALS || rc == MQTT_CONNECT_UNAUTHORIZED) {
    setState(printers[i], State::BadLogin);
    L.nextTry = millis() + 5 * 60 * 1000UL;           // don't keep knocking with a wrong code
  } else {
    setState(printers[i], State::Offline);
    L.nextTry = millis() + L.backoff;
    L.backoff = min<uint32_t>(L.backoff * 2, 5 * 60 * 1000UL);
  }
  Serial.printf("[%s] MQTT connect failed (%d), retry in %lu s\n", CONFIG[i].name, rc,
                (unsigned long)((L.nextTry - millis()) / 1000));
  logChange(i);
}

// ---------------------------------------------------------------- Moonraker (HTTP)
void moonrakerLoop(int i) {
  Link& L = links[i];
  if ((int32_t)(millis() - L.nextTry) < 0) return;
  L.nextTry = millis() + MOONRAKER_EVERY_MS;
  String host = CONFIG[i].address;
  if (host.indexOf(':') < 0) host += ":7125";
  String url = "http://" + host + "/printer/objects/query?print_stats=state,filename,print_duration,info"
               "&display_status=progress&virtual_sdcard=progress,layer,layer_count"
               "&extruder=temperature&heater_bed=temperature";
  HTTPClient http;
  http.setConnectTimeout(2000);
  http.setTimeout(2500);
  http.begin(url);
  if (CONFIG[i].accessCode[0]) http.addHeader("X-Api-Key", CONFIG[i].accessCode);
  int code = http.GET();
  if (code == 200) {
    String body = http.getString();
    if (applyMoonrakerReply(printers[i], body.c_str(), body.length())) {
      L.misses = 0;
      L.lastOk = millis();
    }
  } else if (code == 401 || code == 403) {
    setState(printers[i], State::BadLogin);
  } else if (++L.misses >= 3) {       // three misses in a row (about 15 s): call it offline
    setState(printers[i], State::Offline);
  }
  http.end();
  logChange(i);
}

// ---------------------------------------------------------------- web page
String jsonStatus() {
  JsonDocument doc;
  doc["led"] = showName(shown);
  doc["quiet"] = quietNow();
  doc["uptime_s"] = millis() / 1000;
  JsonArray arr = doc["printers"].to<JsonArray>();
  for (int i = 0; i < N; i++) {
    const Printer& p = printers[i];
    JsonObject o = arr.add<JsonObject>();
    o["name"] = CONFIG[i].name;
    o["type"] = CONFIG[i].kind == Kind::Bambu ? "Bambu Lab" : "Moonraker";
    o["state"] = stateName(p.state);
    if (p.state == State::Done || p.state == State::Failed) o["acknowledged"] = p.acked;
    if (p.percent >= 0) o["percent"] = p.percent;
    if (p.minutesLeft >= 0) o["minutes_left"] = p.minutesLeft;
    if (p.layers > 0) { o["layer"] = p.layer; o["layers"] = p.layers; }
    if (!isnan(p.nozzle)) o["nozzle_c"] = serialized(String(p.nozzle, 1));
    if (!isnan(p.bed)) o["bed_c"] = serialized(String(p.bed, 1));
    if (p.job[0]) o["job"] = p.job;
    if (links[i].lastOk) o["seen_s_ago"] = (millis() - links[i].lastOk) / 1000;
  }
  String out;
  serializeJson(doc, out);
  return out;
}

const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Print light</title>
<style>body{font:16px system-ui,sans-serif;margin:1rem;max-width:40rem;color:#222}
.p{border:1px solid #ccc;border-radius:.5rem;padding:.7rem 1rem;margin:.6rem 0}
.s{font-weight:600}.bar{height:.5rem;background:#eee;border-radius:.25rem;overflow:hidden;margin:.4rem 0}
.bar i{display:block;height:100%;background:#2a7}small{color:#666}button{font-size:1rem;padding:.4rem .9rem}</style>
<h1>Print light</h1><p id="led"></p><div id="list"></div>
<button onclick="fetch('/ack',{method:'POST'}).then(load)">Clear finished / failed</button>
<script>
function load(){fetch('/api').then(r=>r.json()).then(d=>{
 document.getElementById('led').textContent='LED: '+d.led+(d.quiet?' (dimmed for the night)':'');
 document.getElementById('list').innerHTML=d.printers.map(p=>{
  let t=p.minutes_left!=null?(p.minutes_left>=60?Math.floor(p.minutes_left/60)+' h '+p.minutes_left%60+' min':p.minutes_left+' min')+' left':'';
  let l=p.layers?'layer '+p.layer+' / '+p.layers:'';
  let temp=p.nozzle_c!=null?'nozzle '+p.nozzle_c+' °C, bed '+p.bed_c+' °C':'';
  return '<div class="p"><b>'+p.name+'</b> <small>'+p.type+'</small><br><span class="s">'+p.state+
   (p.percent!=null?' · '+p.percent+' %':'')+'</span>'+(p.percent!=null?'<div class="bar"><i style="width:'+p.percent+'%"></i></div>':'<br>')+
   '<small>'+[t,l,temp].filter(x=>x).join(' · ')+(p.job?'<br>'+p.job.replace(/[<&]/g,''):'')+'</small></div>'}).join('')})}
load();setInterval(load,5000);
</script></html>)HTML";

void acknowledge() {
  int n = 0;
  for (auto& p : printers)
    if ((p.state == State::Done || p.state == State::Failed) && !p.acked) { p.acked = true; n++; }
  Serial.printf("BOOT: cleared %d finished / failed printer(s)\n", n);
}

// ---------------------------------------------------------------- setup and loop
void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  delay(300);
  Serial.printf("\nprint_light: watching %d printer(s)\n", N);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("print-light");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) delay(250);
#ifdef TEST_START_EPOCH                             // tests only: start the clock here, no time server
  struct timeval tv = {(time_t)TEST_START_EPOCH, 0};
  settimeofday(&tv, nullptr);
  setenv("TZ", TIMEZONE, 1);
  tzset();
#else
  configTzTime(TIMEZONE, NTP_SERVER);
#endif
  for (int i = 0; i < N; i++) if (CONFIG[i].kind == Kind::Bambu) bambuSetup(i);
  web.on("/", [] { web.send_P(200, "text/html", PAGE); });
  web.on("/api", [] { web.send(200, "application/json", jsonStatus()); });
  web.on("/ack", HTTP_POST, [] { acknowledge(); web.send(200, "application/json", jsonStatus()); });
  web.begin();
  xTaskCreate(ledTask, "led", 4096, nullptr, 2, nullptr);
  Serial.printf("Wi-Fi %s, page at http://%s/\n", WiFi.status() == WL_CONNECTED ? "connected" : "not connected yet",
                WiFi.localIP().toString().c_str());
}

// LED and BOOT button in their own task, so a slow printer reply never freezes the animation.
void ledTask(void*) {
  uint32_t pressedAt = 0;
  bool wasDown = false;
  for (;;) {
    bool down = digitalRead(BUTTON_PIN) == LOW;        // BOOT: clear "finished" and "failed"
    if (down && !wasDown) pressedAt = millis();
    if (!down && wasDown && millis() - pressedAt > 40) acknowledge();
    wasDown = down;

    Show s = pickShow(printers, N, NEARLY_DONE_MIN);
    if (s != shown) {
      shown = s;
      Serial.printf("LED: %s\n", showName(s));
    }
    Rgb c = colourAt(shown, millis(), LED_BRIGHTNESS, quietNow());
    rgbLedWrite(LED_PIN, c.r, c.g, c.b);
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    for (int i = 0; i < N; i++) {
      if (CONFIG[i].kind == Kind::Bambu) bambuLoop(i);
      else moonrakerLoop(i);
      web.handleClient();
    }
  }
  web.handleClient();
  delay(2);
}
