// DNS ad blocker for an ESP32-S3 board with 8 MB PSRAM (a tiny Pi-hole style sinkhole).
// Point a phone, a laptop or your router's DNS setting at the board. Names on the
// blocklist get the answer 0.0.0.0; everything else is passed to a public resolver.
// The board downloads the StevenBlack hosts list itself, keeps it in PSRAM as sorted
// 64-bit hashes, and saves a copy in flash so it starts blocking straight after a reboot.
// Page at http://adblock.local/   LED: blue = loading, green = on, red blink = blocked,
// amber = paused. BOOT button pauses blocking for 5 minutes.
// Idea from M-Abozaid's esp32-c3-adblock (MIT); this is a separate, smaller sketch.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <NetworkClientSecure.h>
#include <HTTPClient.h>
#include <FFat.h>
#include <algorithm>
#include <time.h>
#include <lwip/sockets.h>
#include <lwip/dns.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// ---- settings ----
const int LED_PIN = 48, BUTTON_PIN = 0;
const char* LIST_URL = "https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts";
const char* UPSTREAM[] = {"1.1.1.1", "9.9.9.9"};  // public resolvers; the second is the spare
const char* ALLOW[] = {"example.org"};            // never block these names or their subdomains
const char* ALSO_BLOCK[] = {"ads.example.net"};   // your own extra entries
const bool BLOCK_SUBDOMAINS = true;   // "tracker.com" on the list also blocks "x.tracker.com"
const bool MODEM_SLEEP = false;       // true saves a little power but makes every answer slower
const uint32_t MAX_DOMAINS = 300000;  // 8 bytes each in PSRAM, twice over while a new list loads
const uint32_t REFRESH_HOURS = 24;
const uint32_t PAUSE_MINUTES = 5;
const uint32_t BLOCK_TTL = 10;        // seconds a device may remember a blocked answer
const int RECENT = 40;                // lookups shown on the page; 0 keeps no history at all

// ---- blocklist: a sorted array of 64-bit FNV-1a hashes ----
uint64_t* table = nullptr; uint32_t tableCount = 0, listEpoch = 0;
SemaphoreHandle_t lock;
uint64_t allowHash[16]; int allowCount = 0;
char listState[80] = "starting"; volatile bool wantRefresh = false, loading = false;

uint64_t fnv(const char* s) {
  uint64_t h = 14695981039346656037ULL;
  while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
  return h;
}
// Returns the part of the name that is on the list, or nullptr when it isn't blocked.
// Checks the name itself, then each parent: a.b.tracker.com, b.tracker.com, tracker.com.
const char* blockedBy(const char* name) {
  const char* hit = nullptr;
  xSemaphoreTake(lock, portMAX_DELAY);
  for (const char* s = name; s && strchr(s, '.'); s = strchr(s, '.'), s = s ? s + 1 : s) {
    uint64_t h = fnv(s);
    bool allowed = false;
    for (int i = 0; i < allowCount; i++) allowed |= allowHash[i] == h;
    if (allowed) { hit = nullptr; break; }
    if (!hit && tableCount && (s == name || BLOCK_SUBDOMAINS) && std::binary_search(table, table + tableCount, h)) hit = s;
  }
  xSemaphoreGive(lock);
  return hit;
}

// One line of a hosts file ("0.0.0.0 ads.example.com") or a plain list ("ads.example.com").
bool domainFromLine(char* line, char** out) {
  char* hash = strchr(line, '#'); if (hash) *hash = 0;
  char* save; char* a = strtok_r(line, " \t\r", &save); char* b = a ? strtok_r(nullptr, " \t\r", &save) : nullptr;
  if (!a) return false;
  if (b) { if (strcmp(a, "0.0.0.0")) return false; a = b; }
  if (!strchr(a, '.') || strspn(a, "0123456789.:") == strlen(a)) return false;  // no bare words or IPs
  for (char* p = a; *p; p++) *p = tolower(*p);
  *out = a; return true;
}

void useList(uint64_t* fresh, uint32_t n, uint32_t epoch) {
  xSemaphoreTake(lock, portMAX_DELAY);
  uint64_t* old = table; table = fresh; tableCount = n; listEpoch = epoch;
  xSemaphoreGive(lock);
  free(old);
}

struct ListHeader { uint32_t magic, count, epoch; };
const uint32_t MAGIC = 0x44424c31;  // "DBL1"
bool loadSaved() {
  File f = FFat.open("/list.bin"); ListHeader h;
  if (!f || f.read((uint8_t*)&h, sizeof h) != sizeof h || h.magic != MAGIC || h.count > MAX_DOMAINS) return false;
  uint64_t* fresh = (uint64_t*)ps_malloc((size_t)h.count * 8);
  if (!fresh || f.read((uint8_t*)fresh, h.count * 8) != h.count * 8) { free(fresh); return false; }
  useList(fresh, h.count, h.epoch);
  snprintf(listState, sizeof listState, "%lu names from the saved copy", (unsigned long)h.count);
  return true;
}

bool downloadList() {
  ip_addr_t dns; ipaddr_aton(UPSTREAM[0], &dns); dns_setserver(0, &dns);  // the board must not ask itself
  uint64_t* fresh = (uint64_t*)ps_malloc((size_t)MAX_DOMAINS * 8);
  if (!fresh) { strcpy(listState, "not enough PSRAM (is PSRAM set to OPI?)"); return false; }
  NetworkClientSecure tls; tls.useBuiltinCACertBundle();
  HTTPClient http; http.setTimeout(15000);
  uint32_t n = 0, t0 = millis(); long got = 0;
  bool ok = http.begin(tls, LIST_URL);
  int code = ok ? http.GET() : -1; long size = http.getSize();
  if (code == 200 && size > 0) {
    NetworkClient* in = http.getStreamPtr();
    static char buf[2048]; char line[300]; int ll = 0; bool skip = false;
    uint32_t quiet = millis();
    while (got < size && millis() - quiet < 15000) {
      int r = in->read((uint8_t*)buf, min((long)sizeof buf, size - got));
      if (r <= 0) { if (!in->connected() && !in->available()) break; delay(5); continue; }
      got += r; quiet = millis();
      for (int i = 0; i < r; i++) {
        if (buf[i] != '\n') { if (ll < (int)sizeof line - 1) line[ll++] = buf[i]; else skip = true; continue; }
        line[ll] = 0; char* d;
        if (!skip && n < MAX_DOMAINS && domainFromLine(line, &d)) fresh[n++] = fnv(d);
        ll = 0; skip = false;
      }
    }
  }
  http.end();
  if (code != 200 || got != size || n < 1000) {  // a short or failed download never replaces a good list
    free(fresh);
    snprintf(listState, sizeof listState, "download failed (HTTP %d, %ld of %ld bytes)", code, got, size);
    return false;
  }
  for (const char* d : ALSO_BLOCK) if (n < MAX_DOMAINS) fresh[n++] = fnv(d);
  std::sort(fresh, fresh + n);
  n = std::unique(fresh, fresh + n) - fresh;
  if (uint64_t* fit = (uint64_t*)ps_realloc(fresh, (size_t)n * 8)) fresh = fit;  // hand back the unused part
  uint32_t epoch = time(nullptr) > 1700000000 ? time(nullptr) : 0;
  File f = FFat.open("/list.new", FILE_WRITE); ListHeader h = {MAGIC, n, epoch};
  if (f && f.write((uint8_t*)&h, sizeof h) == sizeof h && f.write((uint8_t*)fresh, n * 8) == n * 8) {
    f.close(); FFat.remove("/list.bin"); FFat.rename("/list.new", "/list.bin");
  } else if (f) f.close();
  useList(fresh, n, epoch);
  snprintf(listState, sizeof listState, "%lu names, downloaded in %lu s", (unsigned long)n, (millis() - t0) / 1000);
  return true;
}

void listTask(void*) {
  uint32_t lastTry = 0; bool tried = false;
  for (;;) {
    bool timeKnown = time(nullptr) > 1700000000;
    bool stale = !tableCount || (timeKnown && listEpoch && time(nullptr) - listEpoch > REFRESH_HOURS * 3600)
                 || (!listEpoch && millis() - lastTry > REFRESH_HOURS * 3600000UL);
    bool retryOk = !tried || millis() - lastTry > 10 * 60000UL;  // after a failure wait 10 minutes
    if (WiFi.status() == WL_CONNECTED && (wantRefresh || (stale && retryOk))) {
      wantRefresh = false; loading = true; tried = true;
      Serial.println("List: downloading...");
      downloadList();
      lastTry = millis(); loading = false;
      Serial.printf("List: %s\n", listState);
    }
    delay(1000);
  }
}

// ---- DNS ----
struct Recent { char name[64]; bool blocked; uint8_t client; };
Recent recent[RECENT > 0 ? RECENT : 1]; int recentAt = 0;
volatile uint32_t nQueries = 0, nBlocked = 0, nForwarded = 0, nAnswered = 0, nTimeouts = 0, nBad = 0;
volatile uint32_t pausedUntil = 0, lastBlockMs = 0, upstreamUsSum = 0, upstreamUsMax = 0;
volatile int upstreamNow = 0;
bool paused() { return pausedUntil && (int32_t)(pausedUntil - millis()) > 0; }

struct Pending { bool used; uint16_t upId, clientId; sockaddr_in from; uint32_t atMs; int64_t atUs; };
Pending pending[64];

// Copies the question name out of a DNS packet as lower-case text. Returns where the
// question ends, or 0 when the packet is not a plain one-question query.
int readQuestion(const uint8_t* b, int len, char* out, uint16_t& qtype) {
  if (len < 17 || (b[2] & 0xF8) || b[4] != 0 || b[5] != 1) return 0;  // a reply, not a standard query, or not 1 question
  int p = 12, o = 0;
  for (;;) {
    if (p >= len) return 0;
    uint8_t l = b[p++];
    if (!l) break;
    if (l > 63 || p + l > len || o + l + 1 > 253) return 0;
    if (o) out[o++] = '.';
    while (l--) out[o++] = tolower(b[p++]);
  }
  out[o] = 0;
  if (p + 4 > len) return 0;
  qtype = b[p] << 8 | b[p + 1];
  return p + 4;
}

// Turns the query in b into an answer in place: 0.0.0.0 for A, :: for AAAA, an empty
// answer for anything else, or "no such name" when nx is set. Returns the new length.
int sinkhole(uint8_t* b, int qend, uint16_t qtype, bool nx) {
  bool addr = !nx && (qtype == 1 || qtype == 28);
  b[2] = 0x80 | (b[2] & 0x01);  // reply, keep "recursion desired"
  b[3] = 0x80 | (nx ? 3 : 0);   // recursion available, NOERROR or NXDOMAIN
  b[6] = 0; b[7] = addr; b[8] = b[9] = b[10] = b[11] = 0;
  int p = qend;
  if (addr) {
    int rd = qtype == 1 ? 4 : 16;
    const uint8_t head[] = {0xC0, 0x0C, 0, (uint8_t)qtype, 0, 1, 0, 0, (uint8_t)(BLOCK_TTL >> 8), (uint8_t)BLOCK_TTL, 0, (uint8_t)rd};
    memcpy(b + p, head, sizeof head); p += sizeof head;
    memset(b + p, 0, rd); p += rd;
  }
  return p;
}

void dnsTask(void*) {
  int srv = socket(AF_INET, SOCK_DGRAM, 0), up = socket(AF_INET, SOCK_DGRAM, 0);
  sockaddr_in any = {}; any.sin_family = AF_INET; any.sin_port = htons(53);
  if (bind(srv, (sockaddr*)&any, sizeof any) < 0) { Serial.println("DNS: cannot bind port 53"); vTaskDelete(nullptr); }
  static uint8_t b[1500]; char name[256]; int lost = 0;
  for (;;) {
    fd_set fds; FD_ZERO(&fds); FD_SET(srv, &fds); FD_SET(up, &fds);
    timeval tv = {0, 250000};
    select(max(srv, up) + 1, &fds, nullptr, nullptr, &tv);

    if (FD_ISSET(srv, &fds)) {
      sockaddr_in from; socklen_t fl = sizeof from; uint16_t qtype = 0;
      int len = recvfrom(srv, b, sizeof b - 32, 0, (sockaddr*)&from, &fl);
      int qend = len > 0 ? readQuestion(b, len, name, qtype) : 0;
      if (!qend) { nBad = nBad + 1; continue; }
      nQueries = nQueries + 1;
      bool canary = !strcmp(name, "use-application-dns.net");  // tells Firefox not to bypass us with DNS over HTTPS
      bool block = canary || (!paused() && blockedBy(name));
      if (RECENT > 0) {
        xSemaphoreTake(lock, portMAX_DELAY);
        Recent& r = recent[recentAt++ % RECENT];
        strlcpy(r.name, name, sizeof r.name); r.blocked = block; r.client = ntohl(from.sin_addr.s_addr) & 0xFF;
        xSemaphoreGive(lock);
      }
      if (block) {
        nBlocked = nBlocked + 1; lastBlockMs = millis();
        sendto(srv, b, sinkhole(b, qend, qtype, canary), 0, (sockaddr*)&from, fl);
        continue;
      }
      Pending* slot = &pending[0];  // a free slot, or else the oldest one
      for (Pending& p : pending) { if (!p.used) { slot = &p; break; } if (p.atMs < slot->atMs) slot = &p; }
      slot->used = true; slot->clientId = b[0] << 8 | b[1]; slot->from = from;
      slot->upId = esp_random(); slot->atMs = millis(); slot->atUs = esp_timer_get_time();
      b[0] = slot->upId >> 8; b[1] = slot->upId;
      sockaddr_in to = {}; to.sin_family = AF_INET; to.sin_port = htons(53); to.sin_addr.s_addr = inet_addr(UPSTREAM[upstreamNow]);
      sendto(up, b, len, 0, (sockaddr*)&to, sizeof to);
      nForwarded = nForwarded + 1;
    }

    if (FD_ISSET(up, &fds)) {
      sockaddr_in from; socklen_t fl = sizeof from;
      int len = recvfrom(up, b, sizeof b, 0, (sockaddr*)&from, &fl);
      if (len < 12 || from.sin_port != htons(53)) continue;
      uint16_t id = b[0] << 8 | b[1];
      for (Pending& p : pending) {
        if (!p.used || p.upId != id) continue;
        b[0] = p.clientId >> 8; b[1] = p.clientId;
        sendto(srv, b, len, 0, (sockaddr*)&p.from, sizeof p.from);
        uint32_t us = esp_timer_get_time() - p.atUs;
        upstreamUsSum = upstreamUsSum + us; if (us > upstreamUsMax) upstreamUsMax = us;
        nAnswered = nAnswered + 1; p.used = false; lost = 0;
        break;
      }
    }

    for (Pending& p : pending) {  // no reply in 3 s: forget it; four in a row: try the spare resolver
      if (!p.used || millis() - p.atMs < 3000) continue;
      p.used = false; nTimeouts = nTimeouts + 1;
      if (++lost >= 4) { upstreamNow = !upstreamNow; lost = 0; }
    }
  }
}

// ---- web page ----
WebServer server(80);
const char PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content="width=device-width,initial-scale=1"><title>DNS ad blocker</title>
<style>body{font:16px system-ui;max-width:34em;margin:1em auto;padding:0 1em}b.big{font-size:2em}td{padding:.15em .6em .15em 0}
.x{color:#c2410c}button,input{font:inherit;padding:.4em .8em;margin:.2em 0}</style>
<h1>DNS ad blocker</h1><p><b class=big id=pct>-</b> of lookups blocked</p><p id=s></p>
<p><button onclick="go('/pause')">Pause 5 min</button> <button onclick="go('/resume')">Resume</button> <button onclick="go('/refresh')">Update list now</button></p>
<p><input id=d placeholder="doubleclick.net"> <button onclick="chk()">Is it blocked?</button> <span id=c></span></p>
<h2>Latest lookups</h2><table id=r></table>
<script>
async function go(u){await fetch(u,{method:'POST'});load()}
async function chk(){c.textContent=await(await fetch('/check?d='+encodeURIComponent(d.value.trim()))).text()}
async function load(){let j=await(await fetch('/stats.json')).json();
pct.textContent=j.queries?(100*j.blocked/j.queries).toFixed(1)+'%':'-';
s.textContent=(j.paused?'PAUSED for '+j.paused+' s. ':'')+j.blocked+' blocked of '+j.queries+' lookups. List: '+j.list+
(j.loading?' (updating now)':'')+'. Resolver '+j.upstream+', average reply '+j.avg_ms+' ms, '+j.timeouts+' unanswered. Up '+Math.round(j.uptime/60)+' min.';
r.innerHTML='';for(let q of j.recent){let tr=r.insertRow();tr.insertCell().textContent='.'+q.c;let n=tr.insertCell();n.textContent=q.n;
if(q.b){n.className='x';tr.insertCell().textContent='blocked'}}}
load();setInterval(load,3000)</script>)HTML";

String jsonText(const char* s) { String o; for (; *s; s++) if (*s >= 32 && *s != '"' && *s != '\\' && *s < 127) o += *s; return o; }
void sendStats() {
  String j = "{\"queries\":" + String(nQueries) + ",\"blocked\":" + String(nBlocked) + ",\"forwarded\":" + String(nForwarded)
    + ",\"answered\":" + String(nAnswered) + ",\"timeouts\":" + String(nTimeouts) + ",\"bad\":" + String(nBad)
    + ",\"avg_ms\":" + String(nAnswered ? upstreamUsSum / 1000.0 / nAnswered : 0, 1) + ",\"max_ms\":" + String(upstreamUsMax / 1000.0, 1)
    + ",\"names\":" + String(tableCount) + ",\"list_time\":" + String(listEpoch) + ",\"list\":\"" + jsonText(listState) + "\",\"loading\":" + (loading ? "true" : "false")
    + ",\"upstream\":\"" + UPSTREAM[upstreamNow] + "\",\"paused\":" + String(paused() ? (pausedUntil - millis()) / 1000 : 0)
    + ",\"free_psram\":" + String(ESP.getFreePsram()) + ",\"free_heap\":" + String(ESP.getFreeHeap()) + ",\"rssi\":" + String(WiFi.RSSI())
    + ",\"uptime\":" + String(millis() / 1000) + ",\"recent\":[";
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0, n = min(recentAt, RECENT); i < n; i++) {
    Recent& r = recent[(recentAt - 1 - i) % RECENT];
    j += String(i ? "," : "") + "{\"n\":\"" + jsonText(r.name) + "\",\"b\":" + (r.blocked ? "1" : "0") + ",\"c\":" + String(r.client) + "}";
  }
  xSemaphoreGive(lock);
  server.send(200, "application/json", j + "]}");
}
void pauseFor(uint32_t minutes) { pausedUntil = minutes ? (millis() + minutes * 60000UL) | 1 : 0; }

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  rgbLedWrite(LED_PIN, 0, 0, 20);
  lock = xSemaphoreCreateMutex();
  for (const char* d : ALLOW) if (allowCount < 16) allowHash[allowCount++] = fnv(d);
  if (!FFat.begin(true)) Serial.println("FFat: could not mount, the list will not be saved");
  Serial.printf("\nDNS ad blocker. PSRAM %u bytes free. Saved list: %s\n", ESP.getFreePsram(), loadSaved() ? listState : "none");

  WiFi.mode(WIFI_STA); WiFi.setHostname("adblock"); WiFi.setSleep(MODEM_SLEEP);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; WiFi.status() != WL_CONNECTED; i++) { delay(250); if (i % 240 == 239) WiFi.reconnect(); }
  Serial.printf("Wi-Fi up. Set your DNS server to %s  (page: http://adblock.local/)\n", WiFi.localIP().toString().c_str());
  configTime(0, 0, "162.159.200.1", "216.239.35.0");  // Cloudflare and Google NTP by address: no DNS needed
  MDNS.begin("adblock"); MDNS.addService("http", "tcp", 80);

  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/stats.json", sendStats);
  server.on("/pause", HTTP_POST, [] { pauseFor(PAUSE_MINUTES); server.send(200, "text/plain", "paused"); });
  server.on("/resume", HTTP_POST, [] { pauseFor(0); server.send(200, "text/plain", "on"); });
  server.on("/refresh", HTTP_POST, [] { wantRefresh = true; server.send(200, "text/plain", "ok"); });
  server.on("/check", [] {
    String d = server.arg("d"); d.toLowerCase(); d.trim();
    const char* hit = d.length() < 254 ? blockedBy(d.c_str()) : nullptr;
    server.send(200, "text/plain", hit ? String("blocked (list has ") + hit + ")" : String("not blocked"));
  });
  server.begin();
  xTaskCreatePinnedToCore(dnsTask, "dns", 8192, nullptr, 5, nullptr, 1);
  xTaskCreatePinnedToCore(listTask, "list", 16384, nullptr, 1, nullptr, 0);
}

void loop() {
  server.handleClient();
  static bool wasDown = false; static uint32_t downAt = 0, lastLed = 0, lastLine = 0;
  bool down = !digitalRead(BUTTON_PIN);
  if (down && !wasDown && millis() - downAt > 300) { downAt = millis(); pauseFor(paused() ? 0 : PAUSE_MINUTES); }
  wasDown = down;
  if (WiFi.status() != WL_CONNECTED && millis() % 10000 < 20) WiFi.reconnect();

  if (millis() - lastLed > 40) {
    lastLed = millis();
    if (paused()) rgbLedWrite(LED_PIN, 30, 14, 0);                                  // amber: paused
    else if (!tableCount) rgbLedWrite(LED_PIN, 0, 0, millis() / 400 % 2 ? 30 : 4);  // flashing blue: no list yet
    else if (lastBlockMs && millis() - lastBlockMs < 120) rgbLedWrite(LED_PIN, 40, 0, 0);  // red blink: blocked one
    else rgbLedWrite(LED_PIN, 0, 4, 0);                                             // faint green: working
  }
  if (millis() - lastLine > 30000) {
    lastLine = millis();
    Serial.printf("lookups %lu, blocked %lu, forwarded %lu, answered %lu, unanswered %lu, list %lu names\n", (unsigned long)nQueries,
                  (unsigned long)nBlocked, (unsigned long)nForwarded, (unsigned long)nAnswered, (unsigned long)nTimeouts, (unsigned long)tableCount);
  }
  delay(2);
}
