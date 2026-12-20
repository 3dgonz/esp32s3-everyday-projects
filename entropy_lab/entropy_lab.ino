// entropy_lab - measure where the ESP32-S3's random numbers come from.
//
// Reproduces the ESP32-S3 parts of Blanco-Romero, Almenares Mendoza,
// Diaz-Sanchez and Marin-Lopez, "Entropy Bootstrapping for Wireless Embedded
// Systems" (arXiv:2607.08865), with the Arduino core instead of Zephyr:
//   1. capture esp_fill_random() output in five states: radio never started,
//      SAR ADC noise switched on, Wi-Fi joined and idle, Wi-Fi scanning, and
//      Wi-Fi receiving a steady 1 kHz UDP stream;
//   2. the "radio burst" window: a public 64-packet burst opens a window, the
//      board keeps 8192 RNG bytes and its own packet arrival times, and hashes
//      them into a 256-bit seed with HKDF-SHA256;
//   3. what is left in 4 KB of uninitialised (.noinit) SRAM after a reset.
// host/lab.py drives everything over the serial port and Wi-Fi.
//
// Serial commands (115200 baud, one per line):
//   info                 reset reason, MAC, first RNG words of this boot, SRAM hash
//   dumpsram             the 4096 .noinit bytes as hex, as found at boot
//   fill <hex byte>      fill the .noinit region with a pattern and check it
//   restart              software restart (esp_restart)
//   cap <rfoff|sar> <n>  capture n RNG bytes before Wi-Fi has ever started
//   wifi                 join Wi-Fi, start the web server and the UDP listener
// Web (after "wifi"):
//   /run?cond=idle|scan|stream&n=<bytes>   capture with Wi-Fi up (blocking)
//   /cap?slot=rfoff|sar|wifi               download a capture
//   /win?i=<k>                             download burst window k
//   /status                                JSON summary
// UDP port 4444: burst START packets from host/lab.py.

#include <WiFi.h>
#include <WebServer.h>
#include <WiFiUdp.h>
#include "esp_random.h"
#include "esp_attr.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "mbedtls/sha256.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "sar_entropy.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

#define LED_PIN 48
static const uint32_t SLOT_BYTES = 3u * 1024u * 1024u;  // 3 MiB per capture
static const int MAX_WINDOWS = 140;
static const int WIN_W = 8192;     // RNG bytes per burst window
static const int WIN_MAXPKT = 64;  // packets per burst

// ---- boot-time evidence -------------------------------------------------
__NOINIT_ATTR static uint8_t sram_region[4096];  // not cleared at start-up
static uint8_t sram_at_boot[4096];
static uint32_t first_words[8];
static uint32_t first_words_us;
static bool wifi_ever_started = false;

// ---- captures -------------------------------------------------------------
static uint8_t *slot_rfoff, *slot_sar, *slot_wifi;
static uint32_t len_rfoff, len_sar, len_wifi;
static uint32_t us_rfoff, us_sar, us_wifi;
static char cond_wifi[8] = "";

// ---- burst windows ----------------------------------------------------------
struct Window {
  uint8_t W[WIN_W];
  uint32_t J[WIN_MAXPKT];  // arrival deltas in microseconds
  uint16_t received, expected;
  uint32_t trial;
  uint32_t window_us;      // START to last packet (or timeout)
  uint8_t start_pkt[40];   // the public burst descriptor B
  uint8_t rho[32], tau[32], seed[32];
};
static Window *windows;
static int n_windows = 0;

WebServer server(80);
WiFiUDP udp;

static void sha256(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, uint8_t out[32]) {
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  mbedtls_sha256_starts(&c, 0);
  mbedtls_sha256_update(&c, a, alen);
  if (b && blen) mbedtls_sha256_update(&c, b, blen);
  mbedtls_sha256_finish(&c, out);
  mbedtls_sha256_free(&c);
}

static String hex(const uint8_t *p, size_t n) {
  static const char *d = "0123456789abcdef";
  String s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
  return s;
}

// Fill buf with esp_fill_random() in 4 KB pieces. Returns microseconds spent.
// If scanning, a new async Wi-Fi scan is started whenever the last one ends.
static uint32_t capture(uint8_t *buf, uint32_t n, bool scanning) {
  uint32_t t0 = micros();
  for (uint32_t off = 0; off < n; off += 4096) {
    uint32_t k = min<uint32_t>(4096, n - off);
    esp_fill_random(buf + off, k);
    if ((off & 0xFFFF) == 0) {
      if (scanning && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
        WiFi.scanDelete();
        WiFi.scanNetworks(true, true);
      }
      vTaskDelay(1);  // let the idle task run
    }
  }
  return micros() - t0;
}

static void printInfo() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  uint8_t h[32];
  sha256(sram_at_boot, sizeof(sram_at_boot), nullptr, 0, h);
  Serial.printf("INFO reset=%d mac=%02x:%02x:%02x:%02x:%02x:%02x first=%s first_us=%u sram=%s psram=%u\n",
                (int)esp_reset_reason(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                hex((uint8_t *)first_words, sizeof(first_words)).c_str(), first_words_us,
                hex(h, 32).c_str(), (unsigned)ESP.getPsramSize());
}

// ---- the radio burst window (paper, section 5) ----------------------------
// START packet: "AEB1" | trial u32 | nonce[16] | count u16 | interval_us u32 | sample_bytes u32
static void runWindow(const uint8_t *start, int len, IPAddress from, uint16_t port) {
  if (n_windows >= MAX_WINDOWS || len < 34) return;
  Window &w = windows[n_windows];
  memset(&w, 0, sizeof(w));
  memcpy(w.start_pkt, start, min(len, 40));
  memcpy(&w.trial, start + 4, 4);
  uint16_t count; uint32_t interval_us, sample_bytes;
  memcpy(&count, start + 24, 2);
  memcpy(&interval_us, start + 26, 4);
  memcpy(&sample_bytes, start + 30, 4);
  if (count > WIN_MAXPKT) count = WIN_MAXPKT;
  // sample_bytes == 0 is our diagnostic mode: take no RNG bytes while packets are
  // arriving (all 8192 are taken after the burst), to see whether sampling makes
  // the board drop packets. Not part of the paper's method.
  const bool defer = sample_bytes == 0;
  w.expected = count;
  const uint32_t per = WIN_W / WIN_MAXPKT;  // 128 bytes after each packet
  uint32_t t0 = micros(), tprev = t0;
  uint32_t deadline = t0 + 20000 + count * interval_us + 250000;
  uint8_t pkt[128];
  uint32_t filled = 0;
  while (w.received < count && (int32_t)(micros() - deadline) < 0) {
    int sz = udp.parsePacket();
    if (sz <= 0) continue;
    udp.read(pkt, sizeof(pkt));
    if (sz < 8 || memcmp(pkt, "AEBP", 4) != 0) continue;
    uint32_t now = micros();
    w.J[w.received++] = now - tprev;
    tprev = now;
    if (!defer) { esp_fill_random(w.W + filled, per); filled += per; }
  }
  w.window_us = tprev - t0;
  if (filled < WIN_W) esp_fill_random(w.W + filled, WIN_W - filled);  // lost packets
  // rho = H(W || J), tau = H(B), seed = HKDF-SHA256(ikm=rho, salt=tau, info)
  sha256(w.W, WIN_W, (uint8_t *)w.J, w.received * 4, w.rho);
  sha256(w.start_pkt, min(len, 40), nullptr, 0, w.tau);
  static const char info[] = "radio-burst-entropy-v1";
  mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), w.tau, 32, w.rho, 32,
               (const uint8_t *)info, sizeof(info) - 1, w.seed, 32);
  n_windows++;
  String reply = "DONE " + String(w.trial) + " " + String(w.received) + "/" + String(count) + " " + hex(w.seed, 32);
  udp.beginPacket(from, port);
  udp.write((const uint8_t *)reply.c_str(), reply.length());
  udp.endPacket();
}

// ---- web handlers ---------------------------------------------------------
static void sendBytes(const uint8_t *p, size_t n) {
  server.setContentLength(n);
  server.send(200, "application/octet-stream", "");
  WiFiClient c = server.client();
  size_t off = 0;
  while (off < n && c.connected()) {
    size_t k = c.write(p + off, min<size_t>(8192, n - off));
    if (k == 0) { delay(1); continue; }
    off += k;
  }
}

static void handleCap() {
  String s = server.arg("slot");
  if (s == "rfoff" && len_rfoff) return sendBytes(slot_rfoff, len_rfoff);
  if (s == "sar" && len_sar) return sendBytes(slot_sar, len_sar);
  if (s == "wifi" && len_wifi) return sendBytes(slot_wifi, len_wifi);
  server.send(404, "text/plain", "no such capture");
}

static void handleRun() {
  String c = server.arg("cond");
  uint32_t n = server.arg("n").toInt();
  if (n == 0 || n > SLOT_BYTES) n = SLOT_BYTES;
  if (c != "idle" && c != "scan" && c != "stream") return server.send(400, "text/plain", "cond?");
  if (c == "scan") WiFi.scanNetworks(true, true);
  us_wifi = capture(slot_wifi, n, c == "scan");
  if (c == "scan") { while (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(10); WiFi.scanDelete(); }
  len_wifi = n;
  len_rfoff = 0;  // slot_wifi reuses the rfoff buffer
  strncpy(cond_wifi, c.c_str(), sizeof(cond_wifi) - 1);
  uint8_t h[32];
  sha256(slot_wifi, n, nullptr, 0, h);
  server.send(200, "application/json",
              "{\"cond\":\"" + c + "\",\"bytes\":" + String(n) + ",\"us\":" + String(us_wifi) +
                  ",\"sha256\":\"" + hex(h, 32) + "\",\"rssi\":" + String(WiFi.RSSI()) + "}");
}

static void handleWin() {
  int i = server.arg("i").toInt();
  if (i < 0 || i >= n_windows) return server.send(404, "text/plain", "no such window");
  sendBytes((const uint8_t *)&windows[i], sizeof(Window));
}

static void handleStatus() {
  server.send(200, "application/json",
              "{\"windows\":" + String(n_windows) + ",\"rfoff\":" + String(len_rfoff) + ",\"sar\":" + String(len_sar) +
                  ",\"wifi\":" + String(len_wifi) + ",\"window_size\":" + String(sizeof(Window)) +
                  ",\"heap\":" + String(ESP.getFreeHeap()) + ",\"rssi\":" + String(WiFi.RSSI()) + "}");
}

static void startWifi() {
  wifi_ever_started = true;
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  uint32_t t0 = millis();
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(50);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("WIFI fail status=%d heap=%u psram_free=%u\n", (int)WiFi.status(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    return;
  }
  server.on("/cap", handleCap);
  server.on("/run", handleRun);
  server.on("/win", handleWin);
  server.on("/status", handleStatus);
  server.begin();
  udp.begin(4444);
  Serial.printf("WIFI ip=%s ms=%u rssi=%d\n", WiFi.localIP().toString().c_str(), (unsigned)(millis() - t0), WiFi.RSSI());
}

static void handleSerial(String line) {
  line.trim();
  if (line == "info") return printInfo();
  if (line == "dumpsram") { Serial.print("SRAM "); Serial.println(hex(sram_at_boot, sizeof(sram_at_boot))); return; }
  if (line.startsWith("fill ")) {
    uint8_t p = (uint8_t)strtol(line.c_str() + 5, nullptr, 16);
    memset(sram_region, p, sizeof(sram_region));
    bool ok = true;
    for (size_t i = 0; i < sizeof(sram_region); i++) ok &= sram_region[i] == p;
    Serial.printf("FILLED %02x %s\n", p, ok ? "ok" : "bad");
    return;
  }
  if (line == "restart") { Serial.println("RESTARTING"); Serial.flush(); esp_restart(); }
  if (line.startsWith("cap ")) {
    if (wifi_ever_started) { Serial.println("CAP refused: Wi-Fi has already run this boot"); return; }
    char cond[8]; unsigned n = 0;
    if (sscanf(line.c_str() + 4, "%7s %u", cond, &n) != 2 || n == 0 || n > SLOT_BYTES) { Serial.println("CAP bad args"); return; }
    uint8_t h[32];
    if (!strcmp(cond, "rfoff")) {
      us_rfoff = capture(slot_rfoff, n, false); len_rfoff = n; sha256(slot_rfoff, n, nullptr, 0, h);
      Serial.printf("CAP rfoff %u us=%u sha256=%s\n", n, us_rfoff, hex(h, 32).c_str());
    } else if (!strcmp(cond, "sar")) {
      sar_entropy_enable();
      us_sar = capture(slot_sar, n, false); len_sar = n;
      sar_entropy_disable();
      sha256(slot_sar, n, nullptr, 0, h);
      Serial.printf("CAP sar %u us=%u sha256=%s\n", n, us_sar, hex(h, 32).c_str());
    } else Serial.println("CAP unknown condition");
    return;
  }
  if (line == "wifi") return startWifi();
  if (line.length()) Serial.println("ERR unknown command");
}

void setup() {
  // First thing: eight words from the RNG, with no radio and no SAR ADC running.
  first_words_us = micros();
  for (int i = 0; i < 8; i++) first_words[i] = esp_random();
  memcpy(sram_at_boot, sram_region, sizeof(sram_region));

  Serial.begin(115200);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  slot_rfoff = (uint8_t *)ps_malloc(SLOT_BYTES);
  slot_sar = (uint8_t *)ps_malloc(SLOT_BYTES);
  slot_wifi = slot_rfoff;  // reused once Wi-Fi is up and the first two are downloaded
  windows = (Window *)ps_malloc(sizeof(Window) * MAX_WINDOWS);
  if (!slot_rfoff || !slot_sar || !windows) Serial.println("ERR PSRAM allocation failed");
  delay(200);
  Serial.println("READY entropy_lab");
  printInfo();
}

void loop() {
  if (Serial.available()) handleSerial(Serial.readStringUntil('\n'));
  if (WiFi.status() == WL_CONNECTED) {
    server.handleClient();
    int sz = udp.parsePacket();
    if (sz > 0) {
      uint8_t b[64];
      int n = udp.read(b, sizeof(b));
      if (n >= 34 && memcmp(b, "AEB1", 4) == 0) runWindow(b, n, udp.remoteIP(), udp.remotePort());
    }
  }
}
