// Wake-on-LAN button for an ESP32-S3 board: wake your computers from a phone page, or press BOOT
// to wake the first one. Shows whether each computer is awake. Page at http://wake-pc.local/
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include "ping/ping_sock.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// Your computers: name, network card MAC address, and IP address to check it's awake ("" to skip).
struct Pc { const char* name; uint8_t mac[6]; const char* ip; };
const Pc PCS[] = {
  {"Gaming PC",  {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}, "192.168.1.20"},
  {"Media PC",   {0x00, 0x11, 0x22, 0x33, 0x44, 0x66}, ""},
};
const int NPCS = sizeof(PCS) / sizeof(PCS[0]);
const int LED_PIN = 48, BUTTON_PIN = 0;  // BUTTON_PIN is the BOOT button: wakes the first computer

WebServer server(80);
WiFiUDP udp;
unsigned long flashUntil = 0;

// A magic packet is 6 bytes of 0xFF and then the MAC address 16 times.
void wake(int i) {
  uint8_t packet[102];
  memset(packet, 0xFF, 6);
  for (int r = 0; r < 16; r++) memcpy(packet + 6 + r * 6, PCS[i].mac, 6);
  IPAddress local = WiFi.localIP(), mask = WiFi.subnetMask(), subnet;
  for (int b = 0; b < 4; b++) subnet[b] = local[b] | ~mask[b];  // e.g. 192.168.1.255
  for (int n = 0; n < 3; n++) {  // three times on both broadcast addresses, in case one is lost
    for (IPAddress to : {subnet, IPAddress(255, 255, 255, 255)}) {
      udp.beginPacket(to, 9); udp.write(packet, sizeof packet); udp.endPacket();
    }
    delay(50);
  }
  flashUntil = millis() + 1500;
  Serial.printf("Magic packet sent to %s (%02X:%02X:%02X:%02X:%02X:%02X)\n", PCS[i].name,
                PCS[i].mac[0], PCS[i].mac[1], PCS[i].mac[2], PCS[i].mac[3], PCS[i].mac[4], PCS[i].mac[5]);
}

static SemaphoreHandle_t pingDone; static int pingReplies;
bool awake(const char* ip) {  // one quick ping; false if no IP is set
  IPAddress a; if (!*ip || !a.fromString(ip)) return false;
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  ip_addr_t target = {}; IP_ADDR4(&target, a[0], a[1], a[2], a[3]);
  cfg.target_addr = target; cfg.count = 2; cfg.interval_ms = 200; cfg.timeout_ms = 700;
  esp_ping_callbacks_t cb = {};
  cb.on_ping_success = [](esp_ping_handle_t, void*) { pingReplies++; };
  cb.on_ping_end = [](esp_ping_handle_t, void*) { xSemaphoreGive(pingDone); };
  esp_ping_handle_t h; pingReplies = 0;
  if (esp_ping_new_session(&cfg, &cb, &h) != ESP_OK) return false;
  esp_ping_start(h); xSemaphoreTake(pingDone, pdMS_TO_TICKS(3000)); esp_ping_delete_session(h);
  return pingReplies > 0;
}

void handleRoot() {
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><title>Wake PC</title>"
               "<body style='font-family:system-ui;margin:2em;max-width:30em'><h1>Wake a computer</h1>");
  if (server.hasArg("sent")) h += "<p>Sent. Most computers take 10 to 60 seconds to start. <a href=/>Check again</a></p>";
  for (int i = 0; i < NPCS; i++) {
    String status = *PCS[i].ip ? (awake(PCS[i].ip) ? " &#128994; awake" : " &#9898; asleep or off") : "";
    h += "<form method=post action=/wake style='margin:1em 0'><input type=hidden name=pc value=" + String(i) +
         "><button style='font-size:1.2em;padding:.6em 1em'>Wake " + PCS[i].name + "</button>" + status + "</form>";
  }
  server.send(200, "text/html", h);
}

void handleWake() {
  int i = server.arg("pc").toInt();
  if (i < 0 || i >= NPCS) { server.send(400, "text/plain", "no such computer\n"); return; }
  wake(i);
  if (server.method() == HTTP_POST && !server.hasArg("json")) { server.sendHeader("Location", "/?sent=1"); server.send(303); }
  else server.send(200, "application/json", String("{\"sent\":\"") + PCS[i].name + "\"}");
}

void handleStatus() {
  String j = "[";
  for (int i = 0; i < NPCS; i++)
    j += String(i ? "," : "") + "{\"pc\":" + i + ",\"name\":\"" + PCS[i].name + "\",\"awake\":" +
         (*PCS[i].ip ? (awake(PCS[i].ip) ? "true" : "false") : "null") + "}";
  server.send(200, "application/json", j + "]");
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pingDone = xSemaphoreCreateBinary();
  WiFi.setHostname("wake-pc");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.printf("Ready: http://wake-pc.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  MDNS.begin("wake-pc");
  server.on("/", handleRoot);
  server.on("/wake", handleWake);  // POST from the page, or GET /wake?pc=0 from a shortcut or script
  server.on("/status", handleStatus);
  server.begin();
}

void loop() {
  server.handleClient();
  static unsigned long pressedAt = 0;
  if (digitalRead(BUTTON_PIN) == LOW) { if (!pressedAt) pressedAt = millis(); }
  else { if (pressedAt && millis() - pressedAt > 50) wake(0); pressedAt = 0; }
  bool on = millis() < flashUntil && (millis() / 150) % 2;
  rgbLedWrite(LED_PIN, 0, 0, on ? 40 : 0);  // quick blue flashes after sending
  delay(20);
}
