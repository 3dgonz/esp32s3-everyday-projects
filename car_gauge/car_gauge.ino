// Car gauge for an ESP32-S3 board (YD-ESP32-23 style: RGB LED on GPIO48, BOOT on GPIO0).
// Reads engine data from a Bluetooth LE OBD-II adapter that speaks ELM327 (Vgate iCar Pro,
// Veepeak BLE, many "OBDII" BLE dongles) and shows it on a 0.96" SSD1306 OLED.
// The RGB LED is a warm-up and shift light: blue while the engine is cold, purple above
// the shift point, flashing red when the coolant is too hot.
//
// Idea from zhengnanli's Round Gauge (github.com/zhengnanli/round-gauge, MIT). Our own code.
// Needs the U8g2 library. No Wi-Fi, no secrets.h.
// Read only: the sketch sends Mode 01 requests and AT commands, nothing that writes to the car.

#include <BLEDevice.h>
#include <U8g2lib.h>
#include <Wire.h>

// ---- settings -------------------------------------------------------------
const int OLED_SDA = 8, OLED_SCL = 9;   // OLED wiring
const int LED_PIN = 48, BUTTON_PIN = 0;
#ifndef LED_MAX
#define LED_MAX 40                      // LED brightness 0-255 (0 = LED never lights)
#endif
const int SHIFT_RPM = 5500;             // purple shift light from here
const int WARM_C = 70;                  // blue "go easy" light below this coolant temp
const int HOT_C = 105;                  // flashing red at or above this
const float LOW_VOLTS = 12.0;           // amber below this (engine off: battery getting flat)
const char *ADAPTER = "";               // "" = first adapter that looks like OBD, or its exact name
// ---------------------------------------------------------------------------

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
bool haveOled = false;

// Serial service / notify / write UUIDs used by common BLE OBD adapters.
struct Profile { uint16_t svc, notify, write; };
const Profile PROFILES[] = {{0xFFF0, 0xFFF1, 0xFFF2}, {0x18F0, 0x2AF0, 0x2AF1}, {0xFFE0, 0xFFE1, 0xFFE1}};

enum State { SCANNING, CONNECTING, STARTING, NO_CAR, LIVE };
const char *STATE_NAME[] = {"scanning", "connecting", "starting", "no-car", "live"};
State state = SCANNING;

BLEClient *client = nullptr;
BLERemoteCharacteristic *txChar = nullptr;
bool txNeedsResponse = false;
volatile bool linkLost = false;
String adapterName;

// Bytes from the adapter arrive in BLE notifications (20 bytes at a time) on the BLE task.
char rxBuf[512];
volatile size_t rxLen = 0;
portMUX_TYPE rxMux = portMUX_INITIALIZER_UNLOCKED;

// Latest readings; -1 / NAN = not known.
int rpm = -1, speedKmh = -1, coolant = -1000;
float volts = NAN;
uint32_t lastData = 0;
int page = 0;
const int PAGES = 3;

// ---- BLE ------------------------------------------------------------------
void onNotify(BLERemoteCharacteristic *, uint8_t *data, size_t len, bool) {
  portENTER_CRITICAL(&rxMux);
  for (size_t i = 0; i < len && rxLen < sizeof rxBuf - 1; i++) rxBuf[rxLen++] = (char)data[i];
  rxBuf[rxLen] = 0;
  portEXIT_CRITICAL(&rxMux);
}

class ClientCb : public BLEClientCallbacks {
  void onConnect(BLEClient *) override {}
  void onDisconnect(BLEClient *) override { linkLost = true; }
};

bool looksLikeObd(BLEAdvertisedDevice &d) {
  String n = d.haveName() ? d.getName() : String("");
  if (ADAPTER[0]) return n == ADAPTER;
  for (auto &p : PROFILES)
    if (d.haveServiceUUID() && d.isAdvertisingService(BLEUUID(p.svc))) return true;
  n.toLowerCase();
  return n.indexOf("obd") >= 0 || n.indexOf("vlink") >= 0 || n.indexOf("v-link") >= 0 ||
         n.indexOf("vgate") >= 0 || n.indexOf("elm") >= 0 || n.indexOf("veepeak") >= 0;
}

bool findAdapter(BLEAdvertisedDevice &found) {
  BLEScan *scan = BLEDevice::getScan();
  scan->setActiveScan(true);   // the name is often in the scan response only
  BLEScanResults *res = scan->start(5, false);
  bool ok = false;
  for (int i = 0; i < res->getCount() && !ok; i++) {
    BLEAdvertisedDevice d = res->getDevice(i);
    if (looksLikeObd(d)) { found = d; ok = true; }
  }
  Serial.printf("[ble] scan: %d devices, adapter %s\n", res->getCount(), ok ? "found" : "not found");
  scan->clearResults();
  return ok;
}

bool connectAdapter(BLEAdvertisedDevice &d) {
  adapterName = d.haveName() ? d.getName() : d.getAddress().toString();
  Serial.printf("[ble] connecting to %s (%s)\n", adapterName.c_str(), d.getAddress().toString().c_str());
  if (!client) { client = BLEDevice::createClient(); client->setClientCallbacks(new ClientCb()); }
  linkLost = false;
  if (!client->connect(&d)) { Serial.println("[ble] connect failed"); return false; }
  for (auto &p : PROFILES) {
    BLERemoteService *svc = client->getService(BLEUUID(p.svc));
    if (!svc) continue;
    BLERemoteCharacteristic *rx = svc->getCharacteristic(BLEUUID(p.notify));
    BLERemoteCharacteristic *tx = svc->getCharacteristic(BLEUUID(p.write));
    if (!rx || !tx || !rx->canNotify()) continue;
    rx->registerForNotify(onNotify);
    txChar = tx;
    txNeedsResponse = !tx->canWriteNoResponse();
    Serial.printf("[ble] serial service %04X ready\n", p.svc);
    return true;
  }
  Serial.println("[ble] no known serial service on this device");
  client->disconnect();
  return false;
}

// Send one command, return the reply text before the '>' prompt (CRs turned into spaces).
// SERIAL_TEST_ADAPTER: talk to host/fake_obd_adapter.py --serial over the USB serial port
// instead of Bluetooth (commands go out as "ELM> <cmd>" lines). For desk tests only.
bool elm(const char *cmd, String &reply, uint32_t timeoutMs = 2000) {
#ifdef SERIAL_TEST_ADAPTER
  while (Serial.available()) Serial.read();
  rxLen = 0; rxBuf[0] = 0;
  Serial.printf("ELM> %s\n", cmd);
#else
  if (!txChar || linkLost) return false;
  portENTER_CRITICAL(&rxMux); rxLen = 0; rxBuf[0] = 0; portEXIT_CRITICAL(&rxMux);
  String out = String(cmd) + "\r";
  if (!txChar->writeValue((uint8_t *)out.c_str(), out.length(), txNeedsResponse)) return false;
#endif
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs && !linkLost) {
#ifdef SERIAL_TEST_ADAPTER
    while (Serial.available() && rxLen < sizeof rxBuf - 1) { rxBuf[rxLen++] = Serial.read(); rxBuf[rxLen] = 0; }
#endif
    portENTER_CRITICAL(&rxMux);
    char *p = (char *)memchr(rxBuf, '>', rxLen);
    if (p) { *p = 0; reply = String(rxBuf); }
    portEXIT_CRITICAL(&rxMux);
    if (p) {
      reply.replace('\r', ' '); reply.replace('\n', ' '); reply.trim();
      return true;
    }
    delay(5);
  }
  Serial.printf("[elm] no prompt after %s\n", cmd);
  return false;
}

// Ask for a Mode 01 PID and return its data bytes, e.g. "010C" -> 2 bytes of engine speed.
// A positive reply starts with 41 and the PID. Several ECUs may answer; we take the first.
int readPid(const char *pid, uint8_t *out, int want) {
  String r;
  if (!elm(pid, r, 3000)) return -1;
  r.replace(" ", ""); r.toUpperCase();
  String key = "4" + String(pid + 1);   // "010C" -> "410C"
  int at = r.indexOf(key);
  if (at < 0) return 0;                 // NO DATA, SEARCHING..., STOPPED, CAN ERROR ...
  at += key.length();
  int n = 0;
  while (n < want && at + 2 <= (int)r.length()) {
    out[n++] = strtol(r.substring(at, at + 2).c_str(), nullptr, 16);
    at += 2;
  }
  return n == want ? n : 0;
}

bool startElm() {
  String r;
  if (!elm("ATZ", r, 4000)) return false;   // reset; replies with its version
  Serial.printf("[elm] ATZ -> %s\n", r.c_str());
  const char *init[] = {"ATE0", "ATL0", "ATS0", "ATH0", "ATSP0"};   // echo/linefeeds/spaces/headers off, auto protocol
  for (auto c : init) if (!elm(c, r)) return false;
  return true;
}

// The first OBD request makes the adapter search for the car's protocol: up to ~10 s.
bool carAnswers() {
  uint8_t b[4];
  return readPid("0100", b, 4) == 4;
}

// ---- LED, display, button -------------------------------------------------
const char *ledState = "off";
void setLed(const char *name, uint8_t r, uint8_t g, uint8_t b) {
  ledState = name;
  rgbLedWrite(LED_PIN, r * LED_MAX / 255, g * LED_MAX / 255, b * LED_MAX / 255);
}

void updateLed() {
  bool blink = (millis() / 250) % 2;
  if (state != LIVE) {
    if (state == NO_CAR) setLed("no-car", 0, 0, 0);
    else setLed("searching", 0, 0, (millis() / 1000) % 2 ? 60 : 0);
  } else if (coolant >= HOT_C) setLed("hot", blink ? 255 : 0, 0, 0);
  else if (rpm >= SHIFT_RPM) setLed("shift", 180, 0, 255);
  else if (coolant > -1000 && coolant < WARM_C) setLed("cold", 0, 40, 255);
  else if (!isnan(volts) && volts < LOW_VOLTS) setLed("low-volts", 255, 110, 0);
  else setLed("ok", 0, 120, 0);
}

void drawBig(const char *label, const char *value, const char *unit) {
  oled.setFont(u8g2_font_6x12_tr); oled.drawStr(0, 10, label);
  oled.setFont(u8g2_font_logisoso32_tn); oled.drawStr(0, 50, value);
  oled.setFont(u8g2_font_6x12_tr); oled.drawStr(128 - oled.getStrWidth(unit), 50, unit);
}

void draw() {
  if (!haveOled) return;
  char a[16], b[24];
  oled.clearBuffer();
  if (state != LIVE) {
    oled.setFont(u8g2_font_6x12_tr);
    const char *msg[] = {"Looking for", "Connecting to", "Waking adapter", "No reply from car", ""};
    oled.drawStr(0, 12, "OBD car gauge");
    oled.drawStr(0, 32, msg[state]);
    oled.drawStr(0, 46, state == NO_CAR ? "Ignition on?" : (state == SCANNING ? "OBD adapter..." : adapterName.c_str()));
  } else {
    if (page == 0) { snprintf(a, sizeof a, "%d", speedKmh < 0 ? 0 : speedKmh); drawBig("SPEED", a, "km/h"); }
    if (page == 1) { snprintf(a, sizeof a, "%d", coolant <= -1000 ? 0 : coolant); drawBig(coolant < WARM_C ? "COOLANT  warming up" : "COOLANT", a, "C"); }
    if (page == 2) { snprintf(a, sizeof a, "%d", rpm < 0 ? 0 : rpm); drawBig("RPM", a, "rpm"); }
    // bottom line: rpm bar + the other numbers
    int w = rpm <= 0 ? 0 : min(128, rpm * 128 / 7000);
    oled.drawFrame(0, 54, 128, 3); oled.drawBox(0, 54, w, 3);
    int x = SHIFT_RPM * 128 / 7000; oled.drawVLine(x, 52, 7);
    oled.setFont(u8g2_font_5x7_tr);
    if (isnan(volts)) snprintf(b, sizeof b, "%dC  --V", coolant <= -1000 ? 0 : coolant);
    else snprintf(b, sizeof b, "%dC  %.1fV", coolant <= -1000 ? 0 : coolant, volts);
    oled.drawStr(0, 64, b);
  }
  oled.sendBuffer();
}

// Short press: next page. Hold 1.5 s: drop the adapter and look again.
void checkButton() {
  static uint32_t down = 0;
  static bool wasDown = false, longDone = false;
  bool isDown = digitalRead(BUTTON_PIN) == LOW;
  if (isDown && !wasDown) { down = millis(); longDone = false; }
  if (isDown && !longDone && millis() - down > 1500) {
    longDone = true;
    Serial.println("[btn] long press: reconnect");
    if (client && client->isConnected()) client->disconnect();
    linkLost = true;
  }
  if (!isDown && wasDown && !longDone && millis() - down > 30) {
    page = (page + 1) % PAGES;
    Serial.printf("[btn] page %d\n", page);
  }
  wasDown = isDown;
}

// ---- main -----------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  setLed("off", 0, 0, 0);
  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.beginTransmission(0x3C);
  haveOled = Wire.endTransmission() == 0;
  if (haveOled) { oled.begin(); oled.setContrast(160); }
  Serial.printf("\ncar_gauge: OLED %s, LED_MAX %d\n", haveOled ? "found" : "not found", LED_MAX);
  BLEDevice::init("car-gauge");
}

void pollCar() {
  static uint32_t lastCoolant = 0, lastVolts = 0;
  static int misses = 0;
  uint8_t b[2];
  int n = readPid("010C", b, 2);
  if (n == 2) { rpm = (b[0] * 256 + b[1]) / 4; misses = 0; lastData = millis(); }
  else if (++misses >= 5) { misses = 0; state = NO_CAR; rpm = speedKmh = -1; Serial.println("[car] stopped answering"); return; }
  if (readPid("010D", b, 1) == 1) speedKmh = b[0];
  if (millis() - lastCoolant > 2000) { lastCoolant = millis(); if (readPid("0105", b, 1) == 1) coolant = b[0] - 40; }
  if (millis() - lastVolts > 5000) {   // ATRV: the adapter measures battery voltage on pin 16
    lastVolts = millis();
    String r;
    if (elm("ATRV", r)) volts = r.toFloat() > 0 ? r.toFloat() : NAN;
  }
}

void loop() {
  static uint32_t lastPrint = 0, nextTry = 0;
  checkButton();

  if (linkLost && state != SCANNING) {
    Serial.println("[ble] link lost");
    txChar = nullptr; state = SCANNING; rpm = speedKmh = -1; coolant = -1000; volts = NAN;
  }

#ifdef SERIAL_TEST_ADAPTER
  if (state == SCANNING) { adapterName = "serial test"; linkLost = false; state = STARTING; }
#endif
  if (state == SCANNING) {
    updateLed(); draw();
    BLEAdvertisedDevice d;
    if (findAdapter(d)) {
      state = CONNECTING; draw();
      state = connectAdapter(d) ? STARTING : SCANNING;
    }
  } else if (state == STARTING) {
    draw();
    if (!startElm()) { Serial.println("[elm] init failed"); if (client) client->disconnect(); linkLost = true; }
    else { state = NO_CAR; nextTry = 0; }
  } else if (state == NO_CAR) {
    if (millis() >= nextTry) {
      Serial.println("[car] asking 0100 (protocol search)");
      if (carAnswers()) { state = LIVE; Serial.println("[car] answering"); }
      else nextTry = millis() + 5000;
    }
  } else if (state == LIVE) {
    pollCar();
  }

  updateLed();
  if (millis() - lastPrint >= 1000) {
    lastPrint = millis();
    draw();
    Serial.printf("state=%s rpm=%d speed=%d coolant=%d volts=%.1f led=%s page=%d heap=%u\n", STATE_NAME[state], rpm,
                  speedKmh, coolant <= -1000 ? -1 : coolant, isnan(volts) ? -1.0f : volts, ledState, page,
                  (unsigned)ESP.getFreeHeap());
  }
  delay(10);
}
