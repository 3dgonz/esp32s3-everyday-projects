// Heat pump thermostat for an ESP32-S3 board with an RGB LED on GPIO48.
// Switches the heat pump FULLY off (compressor and fan) once the room reaches your temperature, and back on
// when it drifts the other way, by sending the same infrared codes as its own remote. Cool or heat.
// Rules after setownley's midea-esp32-thermostat (MIT); this version uses infrared, so it suits most brands.
// Parts: IR LED + NPN transistor on GPIO4, SHT40 temperature sensor on GPIO8 (SDA) / GPIO9 (SCL).
// Phone page at http://heatpump-stat.local/  LED: blue cooling, orange heating, dark off,
// purple blink waiting out the 2.5 min minimum, red blink sensor problem, dim white paused.
// Hold BOOT for 1.5 s to pause (sends "off" once, then leaves the heat pump alone) or resume.
// Needs the IRremoteESP8266 library (2.9.0).
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Wire.h>
#include <IRremoteESP8266.h>
#include <IRac.h>
#include <IRrecv.h>
#include <IRutils.h>
#include "stat_logic.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const int IR_PIN = 4, SDA_PIN = 8, SCL_PIN = 9, LED_PIN = 48, BUTTON_PIN = 0;
const int SELFTEST_PIN = 7;      // leave unconnected: the self-test sends and receives on it inside the chip
#ifndef BRIGHT
#define BRIGHT 40                // LED brightness 0-255
#endif

IRac ir(IR_PIN);
WebServer server(80);
Preferences prefs;
Thermostat thermo;
decode_type_t proto = MITSUBISHI_AC;
int16_t model = -1;              // -1: the library's default model for that protocol
float offsetC = 0;               // added to the sensor reading, to match a thermometer you trust
float roomT = NAN, roomH = NAN, fakeT = NAN;
bool sensorFound = false;
stdAc::state_t lastSent;
bool haveLast = false;
uint32_t lastSentAt = 0;
String lastSentText = "nothing yet";

// ---------- SHT40 sensor, no library needed ----------
bool readSht40(float& t, float& h) {
  Wire.beginTransmission(0x44);
  Wire.write(0xFD);                               // measure, high precision
  if (Wire.endTransmission() != 0) return false;
  delay(10);
  if (Wire.requestFrom(0x44, 6) != 6) return false;
  uint8_t b[6];
  for (int i = 0; i < 6; i++) b[i] = Wire.read();
  if (sht4xCrc(b, 2) != b[2] || sht4xCrc(b + 3, 2) != b[5]) return false;
  t = sht4xTemp((b[0] << 8) | b[1]);
  h = sht4xHumidity((b[3] << 8) | b[4]);
  return true;
}

// ---------- Infrared ----------
stdAc::state_t makeState(decode_type_t p, int16_t m, bool power, StatMode mode, float degrees) {
  stdAc::state_t s;
  IRac::initState(&s);
  // IRremoteESP8266 2.9.0 keeps model -1 for Fujitsu as an invalid model and sends a broken frame, so use its
  // documented default (AR-RAH2E). Other protocols handle -1 themselves.
  if (m < 0 && p == FUJITSU_AC) m = fujitsu_ac_remote_model_t::ARRAH2E;
  s.protocol = p; s.model = m; s.power = power;
  s.mode = mode == MODE_COOL ? stdAc::opmode_t::kCool : stdAc::opmode_t::kHeat;
  s.degrees = degrees; s.celsius = true;
  s.fanspeed = stdAc::fanspeed_t::kAuto;
  s.swingv = stdAc::swingv_t::kAuto;
  s.beep = false;
  return s;
}

void sendNow(bool power) {
  int sp = setpointFor(thermo.cfg);
  stdAc::state_t s = makeState(proto, model, power, thermo.cfg.mode, sp);
  bool ok = ir.sendAc(s, haveLast ? &lastSent : nullptr);
  lastSent = s; haveLast = true; lastSentAt = millis();
  lastSentText = power ? String(thermo.cfg.mode == MODE_COOL ? "Cool " : "Heat ") + sp + " C" : String("Off");
  Serial.printf("IR -> %s %s%s\n", typeToString(proto).c_str(), lastSentText.c_str(), ok ? "" : " (protocol not supported!)");
}

// Self-test: every heat pump protocol in the library is sent on SELFTEST_PIN without the 38 kHz carrier and
// upside down, which is what an IR receiver module would hand over, then read back on the same pin and decoded.
// Checks the codes we build decode to what we meant. It cannot check that your heat pump accepts them.
// only = UNKNOWN: all protocols. Otherwise just that one, with the raw timings printed.
String selfTest(decode_type_t only = decode_type_t::UNKNOWN) {
  String out;
  int tested = 0, passed = 0;
  IRrecv rx(SELFTEST_PIN, 1024, 50, true);        // its destructor stops the receiver
  rx.enableIRIn();
  pinMode(SELFTEST_PIN, OUTPUT);                  // keeps the pin change interrupt; OUTPUT includes input on the S3
  digitalWrite(SELFTEST_PIN, HIGH);               // idle level of an IR receiver
  delay(60); rx.resume();
  IRac tx(SELFTEST_PIN, true, false);             // inverted, no carrier
  decode_results res;
  for (int p = 0; p <= kLastDecodeType; p++) {
    decode_type_t d = (decode_type_t)p;
    if (!IRac::isProtocolSupported(d) || (only != decode_type_t::UNKNOWN && d != only)) continue;
    tested++;
    String line = typeToString(d) + ":";
    bool good = true;
    stdAc::state_t prev;
    for (int pass = 0; pass < 2; pass++) {        // 0: on, cool 21; 1: off
      stdAc::state_t s = makeState(d, -1, pass == 0, MODE_COOL, 21);
      rx.resume();
      tx.sendAc(s, pass ? &prev : nullptr);
      prev = s;
      uint32_t t0 = millis();
      bool got = false;
      while (millis() - t0 < 400) { if (rx.decode(&res)) { got = true; break; } delay(2); }
      if (got && only != decode_type_t::UNKNOWN) Serial.printf("%s\n%s\n", resultToHumanReadableBasic(&res).c_str(), resultToTimingInfo(&res).c_str());
      stdAc::state_t back;
      if (!got) { line += pass ? " off=nothing" : " on=nothing"; good = false; }
      else if (res.decode_type != d) { line += String(pass ? " off=" : " on=") + typeToString(res.decode_type); good = false; }
      else if (!IRAcUtils::decodeToState(&res, &back)) { line += pass ? " off=undecoded" : " on=undecoded"; good = false; }
      else if (pass == 0) {
        float deg = back.celsius ? back.degrees : (back.degrees - 32) * 5 / 9;
        bool ok = back.power && back.mode == stdAc::opmode_t::kCool && fabsf(deg - 21) < 0.6f;
        line += ok ? " on=ok" : String(" on=power") + back.power + "/mode" + (int)back.mode + "/" + deg + "C";
        good &= ok;
      } else {
        bool ok = !back.power;
        line += ok ? " off=ok" : " off=still-on";
        good &= ok;
      }
      delay(120);                                 // let any repeat frames finish
    }
    if (good) passed++;
    out += line + "\n";
  }
  out = String(passed) + " of " + tested + " protocols round-tripped\n" + out;
  Serial.print(out);
  return out;
}

// ---------- Settings ----------
void loadSettings() {
  prefs.begin("hpstat", true);
  proto = (decode_type_t)prefs.getInt("proto", MITSUBISHI_AC);
  model = prefs.getShort("model", -1);
  thermo.cfg.mode = (StatMode)prefs.getUChar("mode", MODE_COOL);
  thermo.cfg.onAt = prefs.getInt("on", 25);
  offsetC = prefs.getFloat("offset", 0);
  thermo.running = prefs.getBool("run", true);
  prefs.end();
  if (!IRac::isProtocolSupported(proto)) proto = MITSUBISHI_AC;
}
void saveSettings() {
  prefs.begin("hpstat", false);
  prefs.putInt("proto", proto); prefs.putShort("model", model); prefs.putUChar("mode", thermo.cfg.mode);
  prefs.putInt("on", thermo.cfg.onAt); prefs.putFloat("offset", offsetC); prefs.putBool("run", thermo.running);
  prefs.end();
}
void setRunning(bool r) {
  if (r == thermo.running) return;
  if (r) thermo.resume(); else thermo.pause();
  saveSettings();
  Serial.println(r ? "Resumed" : "Paused");
}

// ---------- Status, LED, button ----------
String statusText() {
  uint32_t now = millis();
  if (!thermo.running) return "Paused";
  if (thermo.sensorFailed(now)) return "Sensor problem: heat pump off";
  if (thermo.holding(now)) {
    uint32_t s = (thermo.holdLeft(now) + 999) / 1000;
    char b[48]; snprintf(b, sizeof b, "Waiting %u:%02u to switch %s", s / 60, s % 60, thermo.want == 1 ? "on" : "off");
    return b;
  }
  if (!thermo.sentOnce) return "Starting";
  if (thermo.unitOn) return thermo.cfg.mode == MODE_COOL ? "Cooling" : "Heating";
  return "Heat pump off";
}

void showLed() {
  uint32_t now = millis();
  bool blink = (now / 500) % 2;
  if (!thermo.running) rgbLedWrite(LED_PIN, BRIGHT / 8, BRIGHT / 8, BRIGHT / 8);
  else if (thermo.sensorFailed(now)) rgbLedWrite(LED_PIN, blink ? BRIGHT : 0, 0, 0);
  else if (thermo.holding(now)) rgbLedWrite(LED_PIN, blink ? BRIGHT / 2 : 0, 0, blink ? BRIGHT : 0);
  else if (thermo.unitOn && thermo.cfg.mode == MODE_COOL) rgbLedWrite(LED_PIN, 0, 0, BRIGHT);
  else if (thermo.unitOn) rgbLedWrite(LED_PIN, BRIGHT, BRIGHT / 3, 0);
  else rgbLedWrite(LED_PIN, 0, 0, 0);
}

void checkButton() {
  static uint32_t downAt = 0; static bool done = false;
  if (digitalRead(BUTTON_PIN) == LOW) {
    if (!downAt) { downAt = millis(); done = false; }
    else if (!done && millis() - downAt > 1500) { done = true; setRunning(!thermo.running); }
  } else downAt = 0;
}

// ---------- Web page ----------
const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1">
<title>Heat pump thermostat</title><style>body{font:16px system-ui;margin:1.2em;max-width:30em}h1{font-size:1.3em}
.big{font-size:2.4em;margin:.2em 0}.st{font-weight:600}label{display:block;margin:.6em 0 .2em}select,input{font:inherit;padding:.3em}
button{font:inherit;padding:.5em .9em;margin:.3em .3em 0 0}small{color:#666}</style></head><body>
<h1>Heat pump thermostat</h1><div class=big id=t>--</div><div class=st id=s></div><p id=d></p>
<form id=f><label>Mode <select name=mode><option value=cool>Cool<option value=heat>Heat</select></label>
<label>Switch on at (&deg;C) <input name=on type=number min=16 max=30 step=1></label><small id=hint></small>
<label>Heat pump brand protocol <select name=proto id=proto></select></label>
<label>Model number <input name=model type=number min=-1 max=20 step=1> <small>-1 = library default</small></label>
<label>Sensor correction (&deg;C) <input name=offset type=number min=-5 max=5 step=0.1></label>
<button>Save</button></form>
<p><button onclick="post('pause')">Pause</button><button onclick="post('resume')">Resume</button><button onclick="post('send')">Send again</button></p>
<p><small>Testing a brand: </small><button onclick="post('try?power=on')">Test ON</button><button onclick="post('try?power=off')">Test OFF</button></p>
<script>let loaded=0;
function post(u){fetch('/'+u,{method:'POST'}).then(()=>setTimeout(load,300))}
async function load(){const j=await(await fetch('/api')).json();
t.textContent=j.t==null?'--':j.t.toFixed(1)+'\u00b0C'+(j.fake?' (test)':'');
s.textContent=j.state;d.textContent='Off at '+j.off+'\u00b0C, target sent '+j.sp+'\u00b0C. Last sent: '+j.last+(j.ago!=null?' ('+j.ago+' min ago)':'')+(j.h!=null?'. Humidity '+j.h.toFixed(0)+'%':'');
if(!loaded){loaded=1;const p=await(await fetch('/protocols')).json();proto.innerHTML=p.map(x=>'<option>'+x).join('');
f.mode.value=j.mode;f.on.value=j.on;f.proto.value=j.proto;f.model.value=j.model;f.offset.value=j.offset}}
f.onsubmit=e=>{e.preventDefault();fetch('/set?'+new URLSearchParams(new FormData(f)),{method:'POST'}).then(load)};
f.mode.onchange=()=>hint.textContent=f.mode.value=='cool'?'Fully off 1\u00b0 below this.':'Fully off 1\u00b0 above this.';
load();setInterval(load,5000)</script></body></html>)HTML";

void handleApi() {
  uint32_t now = millis();
  String j = "{";
  float shown = !isnan(fakeT) ? fakeT : roomT;
  j += "\"t\":" + (isnan(shown) ? String("null") : String(shown + (isnan(fakeT) ? offsetC : 0), 2));
  j += ",\"h\":" + (isnan(roomH) ? String("null") : String(roomH, 1));
  j += ",\"fake\":" + String(!isnan(fakeT) ? "true" : "false");
  j += ",\"sensor\":" + String(sensorFound ? "true" : "false");
  j += ",\"mode\":\"" + String(thermo.cfg.mode == MODE_COOL ? "cool" : "heat") + "\"";
  j += ",\"on\":" + String(thermo.cfg.onAt) + ",\"off\":" + offAt(thermo.cfg) + ",\"sp\":" + setpointFor(thermo.cfg);
  j += ",\"proto\":\"" + typeToString(proto) + "\",\"model\":" + model + ",\"offset\":" + String(offsetC, 1);
  j += ",\"running\":" + String(thermo.running ? "true" : "false") + ",\"unitOn\":" + (thermo.unitOn ? "true" : "false");
  j += ",\"state\":\"" + statusText() + "\",\"last\":\"" + lastSentText + "\"";
  j += ",\"ago\":" + (haveLast ? String((now - lastSentAt) / 60000) : String("null"));
  j += ",\"uptime\":" + String(now / 1000) + ",\"heap\":" + ESP.getFreeHeap() + "}";
  server.send(200, "application/json", j);
}

void handleProtocols() {
  String j = "[";
  for (int p = 0; p <= kLastDecodeType; p++)
    if (IRac::isProtocolSupported((decode_type_t)p)) j += (j.length() > 1 ? ",\"" : "\"") + typeToString((decode_type_t)p) + "\"";
  server.send(200, "application/json", j + "]");
}

void handleSet() {
  bool changed = false;
  if (server.hasArg("mode")) { StatMode m = server.arg("mode") == "heat" ? MODE_HEAT : MODE_COOL; changed |= m != thermo.cfg.mode; thermo.cfg.mode = m; }
  if (server.hasArg("on")) { int v = constrain(server.arg("on").toInt(), 16, 30); changed |= v != thermo.cfg.onAt; thermo.cfg.onAt = v; }
  if (server.hasArg("proto")) {
    decode_type_t d = strToDecodeType(server.arg("proto").c_str());
    if (!IRac::isProtocolSupported(d)) { server.send(400, "text/plain", "That protocol can't be sent\n"); return; }
    if (d != proto) { proto = d; haveLast = false; changed = true; }
  }
  if (server.hasArg("model")) { int16_t m = constrain(server.arg("model").toInt(), -1, 20); changed |= m != model; model = m; }
  if (server.hasArg("offset")) offsetC = constrain(server.arg("offset").toFloat(), -5.0f, 5.0f);
  saveSettings();
  if (changed) thermo.again();
  server.send(200, "text/plain", "saved\n");
}

void handleTry() {                                 // for finding the right protocol: sends now, thermostat follows
  bool on = server.arg("power") == "on";
  if (on != thermo.unitOn) thermo.changedAt = millis();
  thermo.unitOn = on; thermo.sentOnce = true;
  sendNow(on);
  server.send(200, "text/plain", on ? "sent on\n" : "sent off\n");
}

void handleFake() {                                // for testing without a sensor: /fake?t=26.5, /fake to stop
  fakeT = server.hasArg("t") ? server.arg("t").toFloat() : NAN;
  server.send(200, "text/plain", isnan(fakeT) ? "using the sensor\n" : "test temperature set\n");
}

// ---------- Main ----------
void setup() {
  Serial.begin(115200);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  loadSettings();
  thermo.begin(millis());
  Wire.begin(SDA_PIN, SCL_PIN);
  float t, h;
  sensorFound = readSht40(t, h);
  Serial.printf("\nheatpump_stat: %s, %s, on at %d C, SHT40 %s\n", typeToString(proto).c_str(),
                thermo.cfg.mode == MODE_COOL ? "cool" : "heat", thermo.cfg.onAt, sensorFound ? "found" : "NOT found");
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("heatpump-stat");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);   // works without Wi-Fi too
  if (WiFi.status() == WL_CONNECTED) Serial.printf("http://heatpump-stat.local/  (%s)\n", WiFi.localIP().toString().c_str());
  else Serial.println("No Wi-Fi yet; the thermostat runs anyway");
  MDNS.begin("heatpump-stat");
  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/api", handleApi);
  server.on("/protocols", handleProtocols);
  server.on("/set", HTTP_POST, handleSet);
  server.on("/pause", HTTP_POST, [] { setRunning(false); server.send(200, "text/plain", "paused\n"); });
  server.on("/resume", HTTP_POST, [] { setRunning(true); server.send(200, "text/plain", "resumed\n"); });
  server.on("/send", HTTP_POST, [] { thermo.again(); server.send(200, "text/plain", "will send again\n"); });
  server.on("/try", HTTP_POST, handleTry);
  server.on("/fake", handleFake);
  server.on("/selftest", [] {
    server.send(200, "text/plain", selfTest(server.hasArg("p") ? strToDecodeType(server.arg("p").c_str()) : decode_type_t::UNKNOWN));
  });
  server.begin();
}

void loop() {
  server.handleClient();
  checkButton();
  uint32_t now = millis();
  static uint32_t lastRead = 0, lastPrint = 0;
  if (now - lastRead >= 2000) {
    lastRead = now;
    float t, h;
    if (!isnan(fakeT)) thermo.reading(fakeT, now);
    else if (readSht40(t, h)) { sensorFound = true; roomT = t; roomH = h; thermo.reading(t + offsetC, now); }
  }
  switch (thermo.step(now)) {
    case CMD_ON: sendNow(true); break;
    case CMD_OFF: sendNow(false); break;
    default: break;
  }
  showLed();
  if (now - lastPrint >= 10000) {
    lastPrint = now;
    Serial.printf("[%lus] room %.2f C  %s\n", (unsigned long)(now / 1000), thermo.everRead ? thermo.temp : NAN, statusText().c_str());
  }
  if (Serial.available()) {                       // serial commands: "t 26.5", "t", "selftest", "selftest FUJITSU_AC"
    String c = Serial.readStringUntil('\n'); c.trim();
    if (c == "selftest") selfTest();
    else if (c.startsWith("selftest ")) selfTest(strToDecodeType(c.substring(9).c_str()));
    else if (c.startsWith("t ")) { fakeT = c.substring(2).toFloat(); Serial.printf("test temperature %.2f\n", fakeT); }
    else if (c == "t") { fakeT = NAN; Serial.println("using the sensor"); }
  }
  delay(5);
}
