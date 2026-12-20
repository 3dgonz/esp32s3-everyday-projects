// passphrase_box - an offline passphrase and dice box that will not hand out
// a single word until its random numbers come from a source it has checked.
//
// The idea is from Blanco-Romero et al., "Entropy Bootstrapping for Wireless
// Embedded Systems" (arXiv:2607.08865): the ESP32's RNG keeps returning random-
// looking bytes even when no noise source is switched on, so the firmware must
// check the hardware state before it counts those bytes as entropy.
//
//   P  4 KB of uninitialised SRAM at boot            mixed in, never counted
//   T  microsecond timings of joining Wi-Fi          mixed in, never counted
//   W  8 KB from esp_fill_random() taken while the   counted (256 bits) only if
//      radio is on and joined, or while the SAR ADC  the state was confirmed
//      noise source is on (no Wi-Fi)                 before and after
// Everything goes through SHA-256 and HKDF into a 256-bit seed for an
// HMAC-DRBG (NIST SP 800-90A), which then picks words from the EFF Large
// Wordlist (7,776 words, 12.9 bits each).
//
// LED: red = not ready, dim green = ready, blue blink = new passphrase.
// With Wi-Fi: open http://passphrase-box.local/  Without (no secrets.h, or Wi-Fi
// fails): press BOOT and read the passphrase on the serial monitor (115200).
// Serial commands: "new", "dice", "status", "selftest".

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include "esp_random.h"
#include "esp_attr.h"
#include "esp_wifi.h"
#include "mbedtls/sha256.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "sar_entropy.h"
#include "eff_wordlist.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#endif

#define LED_PIN 48
#define BUTTON_PIN 0
#define LED_LEVEL 24  // 0-255; set 0 to keep the LED dark

static const int NEED_BITS = 256;

// ---------------------------------------------------------------- HMAC-DRBG
// SP 800-90A HMAC_DRBG with SHA-256 (no prediction resistance flag; we add
// fresh hardware bytes as additional input on every request while the radio is on).
struct Drbg { uint8_t K[32], V[32]; bool ready = false; } drbg;

static void hmac(const uint8_t *key, const uint8_t *a, size_t alen, uint8_t sep, bool use_sep,
                 const uint8_t *b, size_t blen, uint8_t out[32]) {
  mbedtls_md_context_t c;
  mbedtls_md_init(&c);
  mbedtls_md_setup(&c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&c, key, 32);
  mbedtls_md_hmac_update(&c, a, alen);
  if (use_sep) mbedtls_md_hmac_update(&c, &sep, 1);
  if (b && blen) mbedtls_md_hmac_update(&c, b, blen);
  mbedtls_md_hmac_finish(&c, out);
  mbedtls_md_free(&c);
}

static void drbg_update(const uint8_t *data, size_t len) {
  hmac(drbg.K, drbg.V, 32, 0x00, true, data, len, drbg.K);
  hmac(drbg.K, drbg.V, 32, 0, false, nullptr, 0, drbg.V);
  if (!len) return;
  hmac(drbg.K, drbg.V, 32, 0x01, true, data, len, drbg.K);
  hmac(drbg.K, drbg.V, 32, 0, false, nullptr, 0, drbg.V);
}

static void drbg_instantiate(const uint8_t *seed, size_t len) {
  memset(drbg.K, 0x00, 32);
  memset(drbg.V, 0x01, 32);
  drbg_update(seed, len);
  drbg.ready = true;
}

static void drbg_generate(uint8_t *out, size_t n, const uint8_t *add, size_t addlen) {
  if (add && addlen) drbg_update(add, addlen);
  while (n) {
    hmac(drbg.K, drbg.V, 32, 0, false, nullptr, 0, drbg.V);
    size_t k = n < 32 ? n : 32;
    memcpy(out, drbg.V, k);
    out += k; n -= k;
  }
  drbg_update(add, addlen);
}

// ---------------------------------------------------------------- entropy pool
__NOINIT_ATTR static uint8_t sram_region[4096];
static mbedtls_sha256_context pool;
static int credit_bits = 0;
static String transcript;   // public record of what went in (no secret values)
static String statusLog;
static bool online = false;

static void absorb(char tag, const uint8_t *data, uint32_t len) {
  uint8_t hdr[5] = {(uint8_t)tag, (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16), (uint8_t)(len >> 24)};
  mbedtls_sha256_update(&pool, hdr, 5);  // explicit tag and length for each input
  mbedtls_sha256_update(&pool, data, len);
}

static void note(const String &s) {
  statusLog += s + "\n";
  Serial.println(s);
}

// Is the radio on and joined right now? (the "RF-active" state in the paper)
static bool rfActive() {
  wifi_mode_t m;
  return esp_wifi_get_mode(&m) == ESP_OK && m != WIFI_MODE_NULL && WiFi.status() == WL_CONNECTED;
}

static void takeW(const char *how) {
  static uint8_t W[8192];
  bool before = strcmp(how, "wifi") == 0 ? rfActive() : true;
  esp_fill_random(W, sizeof(W));
  bool after = strcmp(how, "wifi") == 0 ? rfActive() : true;
  absorb('W', W, sizeof(W));
  memset(W, 0, sizeof(W));
  if (before && after) {
    credit_bits = NEED_BITS;  // one admitted root is enough; credits are not added up
    note(String("W: 8192 RNG bytes taken with ") + (strcmp(how, "wifi") == 0 ? "Wi-Fi joined (radio on)" : "the SAR ADC noise source on") + " -> counted, 256 bits");
  } else {
    note("W: radio state changed while sampling -> not counted");
  }
  transcript += String("W:") + how + (before && after ? ":admitted;" : ":rejected;");
}

static void makeSeed() {
  uint8_t ikm[32], salt[32], seed[32];
  mbedtls_sha256_finish(&pool, ikm);
  mbedtls_sha256_free(&pool);
  mbedtls_sha256((const uint8_t *)transcript.c_str(), transcript.length(), salt, 0);
  static const char info[] = "3dgo-passphrase-box-v1";
  mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt, 32, ikm, 32,
               (const uint8_t *)info, sizeof(info) - 1, seed, 32);
  if (credit_bits >= NEED_BITS) {
    drbg_instantiate(seed, 32);
    note("Seed ready: HKDF-SHA256 of everything above, into HMAC-DRBG");
  } else {
    note("NOT READY: no input could be counted, so no passphrases will be made");
  }
  memset(ikm, 0, 32); memset(seed, 0, 32);
}

// ---------------------------------------------------------------- outputs
static uint32_t uniform(uint32_t n) {  // 0..n-1 with no modulo bias (n <= 65536)
  const uint32_t limit = 65536 - (65536 % n);
  while (true) {
    uint8_t b[2], fresh[32];
    size_t fl = 0;
    if (online && rfActive()) { esp_fill_random(fresh, sizeof(fresh)); fl = sizeof(fresh); }
    drbg_generate(b, 2, fl ? fresh : nullptr, fl);
    uint32_t v = b[0] | (b[1] << 8);
    if (v < limit) return v % n;
  }
}

static String effWord(int i) {
  const char *p = EFF_WORDS;
  for (int k = 0; k < i; k++) p = strchr(p, ' ') + 1;
  const char *e = strchr(p, ' ');
  return String(p).substring(0, e - p);
}

static void blink() {
  rgbLedWrite(LED_PIN, 0, 0, LED_LEVEL);
  delay(120);
  rgbLedWrite(LED_PIN, 0, LED_LEVEL / 3, 0);
}

static String passphrase(int n) {
  String s;
  for (int i = 0; i < n; i++) { if (i) s += ' '; s += effWord(uniform(EFF_WORD_COUNT)); }
  blink();
  return s;
}

static String dice(int n) {
  String s;
  for (int i = 0; i < n; i++) { if (i) s += ' '; s += String(1 + uniform(6)); }
  blink();
  return s;
}

// ---------------------------------------------------------------- web page
WebServer server(80);

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1">
<title>Passphrase box</title><style>body{font-family:system-ui,sans-serif;max-width:34em;margin:1.5em auto;padding:0 1em;color:#1c2a21}
#out{font:1.6em/1.4 ui-monospace,monospace;background:#f2f5f2;padding:.8em;border-radius:8px;min-height:2.8em;word-break:break-word}
button,select{font-size:1.1em;padding:.4em .8em;margin:.3em .3em .3em 0}pre{white-space:pre-wrap;font-size:.85em;color:#555}</style></head>
<body><h1>Passphrase box</h1><div id=out>&nbsp;</div><p id=bits></p>
<select id=n><option>4<option>5<option selected>6<option>7<option>8<option>10</select> words
<button onclick=go('words')>New passphrase</button><button onclick=go('dice')>Roll 5 dice</button>
<h3>Where the randomness came from</h3><pre id=log></pre>
<script>async function go(k){let n=document.getElementById('n').value;let r=await(await fetch('/api/'+k+'?n='+(k=='dice'?5:n),{cache:'no-store'})).json();
document.getElementById('out').textContent=r.ok?r.text:'Not ready: '+r.error;document.getElementById('bits').textContent=r.bits?('About '+r.bits+' bits'):''}
fetch('/api/status').then(r=>r.json()).then(j=>document.getElementById('log').textContent=j.log)</script></body></html>)HTML";

static void sendJson(bool ok, const String &text, float bits) {
  server.sendHeader("Cache-Control", "no-store");
  String esc = text; esc.replace("\"", "");
  server.send(200, "application/json", ok ? "{\"ok\":true,\"text\":\"" + esc + "\",\"bits\":" + String(bits, 1) + "}"
                                          : "{\"ok\":false,\"error\":\"" + esc + "\"}");
}

static void handleWords() {
  if (!drbg.ready) return sendJson(false, "no counted entropy yet", 0);
  int n = constrain(server.arg("n").toInt(), 4, 10);
  sendJson(true, passphrase(n), n * 12.925f);
}

static void handleDice() {
  if (!drbg.ready) return sendJson(false, "no counted entropy yet", 0);
  int n = constrain(server.arg("n").toInt(), 1, 20);
  sendJson(true, dice(n), n * 2.585f);
}

static void handleStatus() {
  String l = statusLog; l.replace("\"", "'"); l.replace("\n", "\\n");
  server.send(200, "application/json", "{\"ready\":" + String(drbg.ready ? "true" : "false") + ",\"credit\":" + String(credit_bits) + ",\"log\":\"" + l + "\"}");
}

// ---------------------------------------------------------------- self-test
// Fixed seed, so host/check_drbg.py can repeat the numbers on a computer.
static void selftest() {
  Drbg saved = drbg;
  uint8_t seed[32];
  for (int i = 0; i < 32; i++) seed[i] = i;
  drbg_instantiate(seed, 32);
  uint8_t out[64];
  drbg_generate(out, 64, nullptr, 0);
  Serial.print("SELFTEST bytes=");
  for (int i = 0; i < 64; i++) Serial.printf("%02x", out[i]);
  Serial.print(" words=");
  bool wasOnline = online; online = false;  // no fresh input, so the result is repeatable
  for (int i = 0; i < 6; i++) { Serial.print(uniform(EFF_WORD_COUNT)); Serial.print(i < 5 ? "," : ""); }
  online = wasOnline;
  Serial.printf(" first=%s last=%s\n", effWord(0).c_str(), effWord(EFF_WORD_COUNT - 1).c_str());
  drbg = saved;
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  rgbLedWrite(LED_PIN, LED_LEVEL, 0, 0);  // red: not ready
  delay(300);
  Serial.println("\npassphrase_box");

  mbedtls_sha256_init(&pool);
  mbedtls_sha256_starts(&pool, 0);
  absorb('P', sram_region, sizeof(sram_region));
  note("P: 4096 bytes of uninitialised SRAM -> mixed in, not counted");
  transcript = "v1;P;";

  if (strlen(WIFI_SSID)) {
    uint32_t t[4];
    t[0] = micros();
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("passphrase-box");
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    t[1] = micros();
    while (WiFi.status() != WL_CONNECTED && millis() < 20000) delay(10);
    t[2] = micros();
    t[3] = (uint32_t)ESP.getCycleCount();
    absorb('T', (uint8_t *)t, sizeof(t));
    note("T: Wi-Fi join timings -> mixed in, not counted");
    transcript += "T;";
    if (WiFi.status() == WL_CONNECTED) {
      online = true;
      takeW("wifi");
    } else {
      note("Wi-Fi did not join; switching the radio off and using the SAR ADC instead");
      WiFi.mode(WIFI_OFF);
    }
  }
  if (!online) {
    sar_entropy_enable();
    takeW("sar");
    sar_entropy_disable();
  }
  makeSeed();
  rgbLedWrite(LED_PIN, drbg.ready ? 0 : LED_LEVEL, drbg.ready ? LED_LEVEL / 3 : 0, 0);

  if (online) {
    server.on("/", [] { server.send_P(200, "text/html", PAGE); });
    server.on("/api/words", handleWords);
    server.on("/api/dice", handleDice);
    server.on("/api/status", handleStatus);
    server.begin();
    MDNS.begin("passphrase-box");
    Serial.printf("Open http://passphrase-box.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("Offline: press BOOT for a 6-word passphrase");
  }
}

void loop() {
  if (online) server.handleClient();
  static uint32_t pressed = 0;
  if (digitalRead(BUTTON_PIN) == LOW && millis() - pressed > 400) {
    pressed = millis();
    if (drbg.ready) Serial.println(passphrase(6));
  }
  if (Serial.available()) {
    String c = Serial.readStringUntil('\n'); c.trim();
    if (c == "new") Serial.println(drbg.ready ? "PASS " + passphrase(6) : String("NOT READY"));
    else if (c == "dice") Serial.println(drbg.ready ? "DICE " + dice(5) : String("NOT READY"));
    else if (c == "status") Serial.print("STATUS ready=" + String(drbg.ready) + " credit=" + String(credit_bits) + " online=" + String(online) + "\n" + statusLog);
    else if (c == "selftest") selftest();
  }
}
