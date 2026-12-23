// Sip coaster for an ESP32-S3 board with an RGB LED on GPIO48: put your glass or bottle on it and it nudges you
// to drink. Yellow flash at half the wait, cyan at three quarters, red/blue until you lift the glass when it's due.
// Lifting it for 2 s or more and putting it back counts as a sip and restarts the wait.
// Idea from Alain's T.A.S.C. "Take A Sip Coaster" (https://github.com/awall9999/T.A.S.C.); our own code.
// Sensor, either:
//   touch:  a pad of kitchen foil under the coaster, wired to GPIO4 (a touch pin). Calibrate on the phone page.
//   switch: a microswitch, or an IR obstacle module's OUT pin, on GPIO5. LOW = glass there.
// Phone page at http://sip-coaster.local/  Press BOOT to log a drink you had somewhere else.
// No libraries needed beyond the ESP32 Arduino core 3.x.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <time.h>
#include "sip_logic.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const int TOUCH_PIN = 4, SWITCH_PIN = 5, LED_PIN = 48, BUTTON_PIN = 0;
const char* TZ_NZ = "NZST-12NZDT,M9.5.0,M4.1.0/3";
#ifndef LED_MAX
#define LED_MAX 255              // build with -DLED_MAX=0 to keep the LED dark (we tested at night)
#endif

WebServer server(80);
Preferences prefs;
SipTimer sips;
DayLog days;
TouchSense touch;
bool useTouch = true;            // false: switch / IR module on SWITCH_PIN
uint8_t bright = 60;
float raw = 0;                   // latest smoothed touch reading
bool present = false;
int8_t simCup = -1;              // -1 use the sensor, 0/1 pretend (testing without a sensor)
uint32_t greenUntil = 0;         // confirmation glow after a sip
String calMsg = "";
struct Rgb { uint8_t r, g, b; const char* name; };

// ---------- Settings and counts ----------
void loadSettings() {
  prefs.begin("sip", true);
  sips.cfg.intervalMs = prefs.getUInt("int", 20) * 60000UL;
  sips.cfg.awayMs = prefs.getUInt("away", 10) * 60000UL;
  sips.cfg.quietFrom = prefs.getUChar("qf", 22);
  sips.cfg.quietTo = prefs.getUChar("qt", 7);
  sips.cfg.goal = prefs.getUShort("goal", 8);
  useTouch = prefs.getBool("touch", true);
  bright = prefs.getUChar("bright", 60);
  touch.empty = prefs.getFloat("cE", 0);
  touch.glass = prefs.getFloat("cG", 0);
  prefs.getBytes("dk", days.key, sizeof days.key);
  prefs.getBytes("ds", days.sips, sizeof days.sips);
  prefs.end();
}
void saveSettings() {
  prefs.begin("sip", false);
  prefs.putUInt("int", sips.cfg.intervalMs / 60000); prefs.putUInt("away", sips.cfg.awayMs / 60000);
  prefs.putUChar("qf", sips.cfg.quietFrom); prefs.putUChar("qt", sips.cfg.quietTo);
  prefs.putUShort("goal", sips.cfg.goal); prefs.putBool("touch", useTouch); prefs.putUChar("bright", bright);
  prefs.putFloat("cE", touch.empty); prefs.putFloat("cG", touch.glass);
  prefs.end();
}
void saveDays() {                 // a few dozen writes a day at most, fine for the flash
  prefs.begin("sip", false);
  prefs.putBytes("dk", days.key, sizeof days.key);
  prefs.putBytes("ds", days.sips, sizeof days.sips);
  prefs.end();
}

// ---------- Clock ----------
bool clockSet() { return time(nullptr) > 1700000000; }
int localHour() {
  if (!clockSet()) return -1;
  time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm); return tm.tm_hour;
}
uint32_t todayKey() {
  if (!clockSet()) return 0;
  time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

// ---------- Sensor ----------
float readTouch() {               // median of three, then a light running average
  uint32_t a = touchRead(TOUCH_PIN), b = touchRead(TOUCH_PIN), c = touchRead(TOUCH_PIN);
  uint32_t m = max(min(a, b), min(max(a, b), c));
  static float avg = 0;
  avg = avg == 0 ? m : avg * 0.7f + m * 0.3f;
  return avg;
}

bool readSwitch() {               // 200 ms debounce
  static bool stable = false, last = false; static uint32_t since = 0;
  bool now = digitalRead(SWITCH_PIN) == LOW;
  if (now != last) { last = now; since = millis(); }
  if (millis() - since > 200) stable = now;
  return stable;
}

// Calibration: average 40 readings (2 s) and their spread. what = "empty" or "glass".
void calibrate(const String& what) {
  double s = 0, s2 = 0; const int n = 40;
  for (int i = 0; i < n; i++) { float v = readTouch(); s += v; s2 += v * v; delay(50); }
  float mean = s / n, sd = sqrt(fmax(0.0, s2 / n - (s / n) * (s / n)));
  static float eMean = 0, eSd = 0;
  if (what == "empty") {
    eMean = mean; eSd = sd;
    calMsg = "No glass: " + String(mean, 0) + " (spread " + String(sd, 1) + "). Now put the glass on and press With glass.";
  } else {
    if (eMean == 0) { calMsg = "Press No glass first."; return; }
    if (!calibrationOk(eMean, eSd, mean, sd)) {
      calMsg = "Glass " + String(mean, 0) + " is too close to no glass " + String(eMean, 0) +
               ". Use a bigger foil pad, a thinner coaster top, or more water, then try again.";
      return;
    }
    touch.empty = eMean; touch.glass = mean; touch.present = true;
    saveSettings();
    calMsg = "Saved: no glass " + String(eMean, 0) + ", glass " + String(mean, 0) + ".";
  }
  Serial.println(calMsg);
}

// ---------- LED ----------
Rgb ledIntent(uint32_t now) {
  if (useTouch && !touch.calibrated() && simCup < 0)
    return (now % 3000) < 200 ? Rgb{120, 0, 160, "purple blink: calibrate"} : Rgb{0, 0, 0, "purple blink: calibrate"};
  if (now < greenUntil) return Rgb{0, 200, 40, "green: sip counted"};
  switch (sips.nudge(now)) {
    case NUDGE_1: return (now % 30000) < 300 ? Rgb{255, 160, 0, "yellow flash"} : Rgb{0, 0, 0, "yellow flash"};
    case NUDGE_2: return (now % 15000) < 300 ? Rgb{0, 200, 200, "cyan flash"} : Rgb{0, 0, 0, "cyan flash"};
    case NUDGE_DUE: return (now / 500) % 2 ? Rgb{255, 0, 0, "red/blue: drink now"} : Rgb{0, 0, 255, "red/blue: drink now"};
    default: return Rgb{0, 0, 0, "off"};
  }
}
void showLed(uint32_t now) {
  Rgb c = ledIntent(now);
  uint16_t k = min<uint16_t>(bright, LED_MAX);
  rgbLedWrite(LED_PIN, c.r * k / 255, c.g * k / 255, c.b * k / 255);
}

void countSip(uint32_t now, const char* how) {
  days.addSip();
  saveDays();
  greenUntil = now + (days.sips[0] == sips.cfg.goal ? 3000 : 1000);   // longer glow when you hit the goal
  Serial.printf("[%lus] sip (%s), %u today\n", (unsigned long)(now / 1000), how, days.sips[0]);
}

void checkButton(uint32_t now) {
  static bool was = false; static uint32_t downAt = 0;
  bool down = digitalRead(BUTTON_PIN) == LOW;
  if (down && !was) downAt = now;
  if (!down && was && now - downAt > 50 && now - downAt < 1500) { sips.drankElsewhere(now); countSip(now, "button"); }
  was = down;
}

// ---------- Web page ----------
const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1">
<title>Sip coaster</title><style>body{font:16px system-ui;margin:1.2em;max-width:30em}h1{font-size:1.3em}
.big{font-size:2.6em;margin:.1em 0}label{display:block;margin:.6em 0 .2em}input,select{font:inherit;padding:.3em;width:6em}
button{font:inherit;padding:.5em .9em;margin:.3em .3em 0 0}small{color:#666}table{border-collapse:collapse}td{padding:.15em .6em .15em 0}</style></head><body>
<h1>Sip coaster</h1><div class=big id=w>--</div><div id=s></div><p id=n></p>
<p><button onclick="post('drank')">I had a drink elsewhere</button></p><table id=d></table>
<h2 style="font-size:1.1em">Settings</h2><form id=f>
<label>Remind after (minutes) <input name=int type=number min=1 max=180></label>
<label>Taken away after (minutes off the coaster) <input name=away type=number min=1 max=120></label>
<label>Daily goal (sips) <input name=goal type=number min=1 max=60></label>
<label>Quiet from / to (hour) <input name=qf type=number min=0 max=23> <input name=qt type=number min=0 max=23></label>
<label>LED brightness (0-255) <input name=bright type=number min=0 max=255></label>
<label>Sensor <select name=sensor><option value=touch>Foil pad (GPIO4)<option value=switch>Switch / IR module (GPIO5)</select></label>
<button>Save</button></form>
<div id=cal><h2 style="font-size:1.1em">Calibrate the foil pad</h2><small>Take the glass off and press No glass. Then put it back with the least water you'd normally leave in it and press With glass.</small><br>
<button onclick="post('cal?what=empty')">No glass</button><button onclick="post('cal?what=glass')">With glass</button><p id=cm></p><small id=raw></small></div>
<script>let loaded=0;const fmt=m=>m<1?'under a minute':Math.floor(m)+' min';
function post(u){fetch('/'+u,{method:'POST'}).then(()=>setTimeout(load,300))}
async function load(){const j=await(await fetch('/api')).json();
w.textContent=j.cup=='on'?fmt(j.waited/60):(j.cup=='lifted'?'Drinking...':'No glass');
s.textContent=j.cup=='on'?'since your glass was last lifted':'';
n.textContent=j.today+' of '+j.goal+' sips today. LED: '+j.led+(j.quiet?' (quiet hours)':'')+(j.sim>=0?' [test mode]':'');
d.innerHTML=j.days.map(x=>'<tr><td>'+x[0]+'</td><td>'+x[1]+'</td></tr>').join('');
cal.style.display=j.sensor=='touch'?'':'none';cm.textContent=j.calMsg;raw.textContent='Reading now: '+j.raw.toFixed(0)+(j.cal?' (no glass '+j.cE.toFixed(0)+', glass '+j.cG.toFixed(0)+')':' (not calibrated)');
if(!loaded){loaded=1;for(const k of['int','away','goal','qf','qt','bright'])f[k].value=j[k];f.sensor.value=j.sensor}}
f.onsubmit=e=>{e.preventDefault();fetch('/set?'+new URLSearchParams(new FormData(f)),{method:'POST'}).then(load)};
load();setInterval(load,3000)</script></body></html>)HTML";

void handleApi() {
  uint32_t now = millis();
  const char* cs[] = {"none", "on", "lifted", "away"};
  String j = "{\"cup\":\"" + String(cs[sips.state]) + "\",\"present\":" + (present ? "true" : "false");
  j += ",\"waited\":" + String(sips.waited(now) / 1000) + ",\"nudge\":" + String((int)sips.nudge(now));
  j += ",\"led\":\"" + String(ledIntent(now).name) + "\",\"quiet\":" + (inQuiet(sips.cfg, localHour()) ? "true" : "false");
  j += ",\"today\":" + String(days.sips[0]) + ",\"goal\":" + sips.cfg.goal;
  j += ",\"int\":" + String(sips.cfg.intervalMs / 60000) + ",\"away\":" + String(sips.cfg.awayMs / 60000);
  j += ",\"qf\":" + String(sips.cfg.quietFrom) + ",\"qt\":" + String(sips.cfg.quietTo) + ",\"bright\":" + String(bright);
  j += ",\"sensor\":\"" + String(useTouch ? "touch" : "switch") + "\",\"raw\":" + String(raw, 1);
  j += ",\"cal\":" + String(touch.calibrated() ? "true" : "false") + ",\"cE\":" + String(touch.empty, 1) + ",\"cG\":" + String(touch.glass, 1);
  j += ",\"calMsg\":\"" + calMsg + "\",\"sim\":" + String(simCup) + ",\"days\":[";
  for (int i = 0; i < 7; i++) {
    if (i && !days.key[i]) break;
    char k[24]; uint32_t d = days.key[i];
    if (d) snprintf(k, sizeof k, "%04lu-%02lu-%02lu", (unsigned long)(d / 10000), (unsigned long)(d / 100 % 100), (unsigned long)(d % 100));
    else strcpy(k, "today");
    j += String(i ? "," : "") + "[\"" + k + "\"," + days.sips[i] + "]";
  }
  j += "],\"clock\":" + String(clockSet() ? "true" : "false") + ",\"uptime\":" + String(now / 1000) + ",\"heap\":" + ESP.getFreeHeap() + "}";
  server.send(200, "application/json", j);
}

void handleSet() {
  if (server.hasArg("int")) sips.cfg.intervalMs = constrain(server.arg("int").toInt(), 1, 180) * 60000UL;
  if (server.hasArg("away")) sips.cfg.awayMs = constrain(server.arg("away").toInt(), 1, 120) * 60000UL;
  if (server.hasArg("goal")) sips.cfg.goal = constrain(server.arg("goal").toInt(), 1, 60);
  if (server.hasArg("qf")) sips.cfg.quietFrom = constrain(server.arg("qf").toInt(), 0, 23);
  if (server.hasArg("qt")) sips.cfg.quietTo = constrain(server.arg("qt").toInt(), 0, 23);
  if (server.hasArg("bright")) bright = constrain(server.arg("bright").toInt(), 0, 255);
  if (server.hasArg("sensor")) useTouch = server.arg("sensor") != "switch";
  saveSettings();
  server.send(200, "text/plain", "saved\n");
}

// ---------- Main ----------
void setup() {
  Serial.begin(115200);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(SWITCH_PIN, INPUT_PULLUP);
  loadSettings();
  Serial.printf("\nsip_coaster: sensor %s%s, remind after %lu min, goal %u, %u sips stored for today\n",
                useTouch ? "foil pad" : "switch", useTouch && !touch.calibrated() ? " (not calibrated)" : "",
                (unsigned long)(sips.cfg.intervalMs / 60000), sips.cfg.goal, days.sips[0]);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("sip-coaster");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);   // works without Wi-Fi too
  if (WiFi.status() == WL_CONNECTED) Serial.printf("http://sip-coaster.local/  (%s)\n", WiFi.localIP().toString().c_str());
  else Serial.println("No Wi-Fi yet; the reminders work anyway, without quiet hours or daily counts");
  configTzTime(TZ_NZ, "pool.ntp.org", "time.google.com");
  MDNS.begin("sip-coaster");
  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/api", handleApi);
  server.on("/set", HTTP_POST, handleSet);
  server.on("/cal", HTTP_POST, [] { calibrate(server.arg("what")); server.send(200, "text/plain", calMsg + "\n"); });
  server.on("/drank", HTTP_POST, [] { sips.drankElsewhere(millis()); countSip(millis(), "page"); server.send(200, "text/plain", "logged\n"); });
  server.on("/sim", [] {          // testing without a sensor: /sim?cup=1, /sim?cup=0, /sim to go back to the sensor
    simCup = server.hasArg("cup") ? (server.arg("cup") == "1") : -1;
    server.send(200, "text/plain", simCup < 0 ? "using the sensor\n" : "test mode\n");
  });
  server.begin();
}

void loop() {
  server.handleClient();
  uint32_t now = millis();
  static uint32_t lastRead = 0, lastPrint = 0, lastDay = 0;
  if (now - lastRead >= 50) {     // 20 readings a second
    lastRead = now;
    if (useTouch) raw = readTouch();          // touchRead takes a moment; skip it in switch mode
    if (simCup >= 0) present = simCup;
    else if (useTouch) present = touch.update(raw);
    else present = readSwitch();
    if (sips.step(present, now, localHour())) countSip(now, "glass lifted");
  }
  if (now - lastDay >= 10000) { lastDay = now; if (days.setDay(todayKey())) { saveDays(); Serial.println("New day"); } }
  checkButton(now);
  showLed(now);
  if (now - lastPrint >= 10000) {
    lastPrint = now;
    Serial.printf("[%lus] touch %.0f  glass %s  waited %lus  LED %s  today %u\n", (unsigned long)(now / 1000), raw,
                  present ? "on" : "off", (unsigned long)(sips.waited(now) / 1000), ledIntent(now).name, days.sips[0]);
  }
  delay(2);
}
