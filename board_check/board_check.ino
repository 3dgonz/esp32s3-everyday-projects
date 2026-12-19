// board_check - a first sketch for an ESP32-S3 N16R8 board, and for the esp32sim emulator.
//
// Checks the memory sizes, joins Wi-Fi, fetches the time, serves a small page, and counts
// presses of the BOOT button. The count is kept in flash, so it survives a restart.
// LED: blue = starting, green = ready, amber = button held down, red = something is wrong.
//
// Board: ESP32S3 Dev Module, Flash Size 16MB, PSRAM "OPI PSRAM".
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID     "simnet"          // the emulator's made-up access point
#define WIFI_PASSWORD "simpassword"
#endif

const int LED_PIN = 48, BUTTON_PIN = 0;
WebServer server(80);
Preferences store;
uint32_t presses = 0;

void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

void stopWith(const char *why) {
  Serial.printf("FAIL: %s\n", why);
  led(40, 0, 0);
  while (true) delay(1000);
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  led(0, 0, 40);

  uint32_t flashMB = ESP.getFlashChipSize() >> 20, psramMB = ESP.getPsramSize() >> 20;
  Serial.printf("\nboard_check: flash %lu MB, PSRAM %lu MB\n", (unsigned long)flashMB, (unsigned long)psramMB);
  if (flashMB < 16) stopWith("expected 16 MB of flash");
  if (psramMB < 8) stopWith("expected 8 MB of PSRAM. Is PSRAM set to OPI in the Tools menu?");

  store.begin("board_check");
  presses = store.getUInt("presses", 0);
  Serial.printf("button presses so far: %lu\n", (unsigned long)presses);

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  if (WiFi.waitForConnectResult(20000) != WL_CONNECTED) stopWith("no Wi-Fi");
  Serial.printf("Wi-Fi: http://%s/\n", WiFi.localIP().toString().c_str());

  configTzTime("NZST-12NZDT,M9.5.0,M4.1.0/3", "pool.ntp.org");
  struct tm now;
  if (!getLocalTime(&now, 15000)) stopWith("no time from the internet");
  Serial.println(&now, "time: %A %d %B %Y, %H:%M");

  server.on("/", [] {
    server.send(200, "text/plain", "Button presses: " + String(presses) + "\n");
  });
  server.begin();
  led(0, 40, 0);
  Serial.println("READY");
}

void loop() {
  static bool wasDown = false;
  bool down = digitalRead(BUTTON_PIN) == LOW;
  if (down != wasDown) {
    delay(25);                                   // ignore contact bounce
    if ((digitalRead(BUTTON_PIN) == LOW) == down) {
      wasDown = down;
      if (down) {
        store.putUInt("presses", ++presses);
        Serial.printf("button: %lu\n", (unsigned long)presses);
        led(40, 16, 0);
      } else led(0, 40, 0);
    }
  }
  server.handleClient();
  delay(5);
}
