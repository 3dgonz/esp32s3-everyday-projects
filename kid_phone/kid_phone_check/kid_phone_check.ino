// kid_phone_check - test the buttons and lamps of a kid phone before you install its firmware.
//
// For Allan Binder's kid-phone (https://github.com/AllanBinder/kid-phone), a toddler phone with
// one button per family member. This sketch is not part of that project: it only checks your
// soldering against kid-phone's default wiring (buttons GPIO4-7 to GND, lamps GPIO15-18 through
// 330 ohm to GND), so you know the box is right before you set up Wi-Fi and Twilio.
// RGB LED: blue = lamp test, green = waiting for presses, white = a button is down,
// red = a button read "pressed" at power-on. Type t in the serial monitor to repeat the lamp test.
// Board: ESP32S3 Dev Module, Flash Size 16MB, PSRAM "OPI PSRAM". No Wi-Fi, no secrets.h.
// Write-up: https://3dgo.co.nz/blog/esp32-s3-toddler-phone-calls-family/
const int PEOPLE = 4;
const int BUTTON_PINS[PEOPLE] = {4, 5, 6, 7};
const int LIGHT_PINS[PEOPLE] = {15, 16, 17, 18};
const int LED_PIN = 48;            // the board's RGB LED
const uint32_t DEBOUNCE_MS = 30;   // the same debounce kid-phone uses
const uint8_t BRIGHT = 30;         // RGB LED brightness, 0 to 255

bool stableDown[PEOPLE], lastRaw[PEOPLE], seen[PEOPLE], stuck[PEOPLE], allDone = false;
uint32_t changedAt[PEOPLE], pressCount[PEOPLE];

void led(uint8_t r, uint8_t g, uint8_t b) {
  rgbLedWrite(LED_PIN, r * BRIGHT / 255, g * BRIGHT / 255, b * BRIGHT / 255);
}
bool rawDown(int i) { return digitalRead(BUTTON_PINS[i]) == LOW; }

void lampTest() {
  led(0, 0, 255);
  Serial.println("lamp test: each light should come on for one second, in order 1 to 4");
  for (int i = 0; i < PEOPLE; i++) {
    digitalWrite(LIGHT_PINS[i], HIGH);
    Serial.printf("  light %d on (GPIO%d)\n", i + 1, LIGHT_PINS[i]);
    delay(1000);
    digitalWrite(LIGHT_PINS[i], LOW);
  }
}

void waitingColour() {
  for (int i = 0; i < PEOPLE; i++) if (stuck[i]) { led(255, 0, 0); return; }
  led(0, 255, 0);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  for (int i = 0; i < PEOPLE; i++) {
    pinMode(BUTTON_PINS[i], INPUT_PULLUP);
    pinMode(LIGHT_PINS[i], OUTPUT);
    digitalWrite(LIGHT_PINS[i], LOW);
  }
  uint32_t flashMB = ESP.getFlashChipSize() >> 20;
  Serial.printf("\nkid_phone_check: flash %lu MB\n", (unsigned long)flashMB);
  Serial.println(flashMB < 16 ? "PROBLEM: kid-phone 0.8.0 and later need a 16 MB board"
                              : "flash OK for kid-phone 0.9.0");
  delay(50);  // let the pull-ups settle
  for (int i = 0; i < PEOPLE; i++) {
    stuck[i] = lastRaw[i] = stableDown[i] = rawDown(i);
    changedAt[i] = millis();
    if (stuck[i]) Serial.printf("PROBLEM: button %d (GPIO%d) reads pressed with nobody "
                                "touching it. Check for a short to GND or a wrong pin.\n",
                                i + 1, BUTTON_PINS[i]);
  }
  lampTest();
  waitingColour();
  Serial.println("READY: press each button; its light should come on while you hold it");
}

void loop() {
  uint32_t now = millis();
  bool anyDown = false;
  for (int i = 0; i < PEOPLE; i++) {
    bool r = rawDown(i);
    if (r != lastRaw[i]) { lastRaw[i] = r; changedAt[i] = now; }
    if (r != stableDown[i] && now - changedAt[i] >= DEBOUNCE_MS) {
      stableDown[i] = r;
      digitalWrite(LIGHT_PINS[i], r ? HIGH : LOW);
      if (r) {
        seen[i] = true;
        stuck[i] = false;
        Serial.printf("button %d (GPIO%d) down, light %d on, press %lu\n", i + 1,
                      BUTTON_PINS[i], i + 1, (unsigned long)++pressCount[i]);
      } else {
        Serial.printf("button %d up\n", i + 1);
      }
    }
    anyDown |= stableDown[i];
  }
  if (anyDown) led(255, 255, 255); else waitingColour();
  if (!allDone) {
    bool all = true;
    for (int i = 0; i < PEOPLE; i++) all &= seen[i];
    if (all) { allDone = true; Serial.println("ALL BUTTONS OK: every button lit its own light"); }
  }
  if (Serial.available() && tolower(Serial.read()) == 't') { lampTest(); waitingColour(); }
  delay(2);
}
