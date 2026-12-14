// Fridge shopping list for an ESP32-S3 board with an RGB LED on GPIO48.
// Everyone in the house adds items from their phone at http://shopping-list.local/
// The list is saved in flash, shown on an optional 0.96" SSD1306 OLED, and the LED
// glows amber while there's something on it. Short press BOOT: next page on the OLED.
// Hold BOOT for 2 s: clear ticked items.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Wire.h>
#include <U8g2lib.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

const int LED_PIN = 48, BUTTON_PIN = 0;      // onboard RGB LED and BOOT button
const int OLED_SDA = 8, OLED_SCL = 9;         // change to match your wiring
const int MAX_ITEMS = 40, MAX_NAME = 32, MAX_SEEN = 60;
const int ROWS = 5;                           // item rows per OLED page

struct Item { String name; bool ticked; };
Item items[MAX_ITEMS]; int nItems = 0;
String seen[MAX_SEEN]; int nSeen = 0;         // names added before, for suggestions
uint32_t version = 0;                         // bumps on every change, phones poll it

WebServer server(80);
Preferences prefs;
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
bool haveOled = false;
int page = 0;
uint32_t flashUntil = 0, lastPage = 0;

// ---------- storage: one string per list, items separated by '\n' ----------
void save() {
  String s;
  for (int i = 0; i < nItems; i++) s += (items[i].ticked ? "1" : "0") + items[i].name + "\n";
  prefs.putString("items", s);
  String h;
  for (int i = 0; i < nSeen; i++) h += seen[i] + "\n";
  prefs.putString("seen", h);
  version++;
}

void load() {
  String s = prefs.getString("items", ""), h = prefs.getString("seen", "");
  int a = 0, b;
  while ((b = s.indexOf('\n', a)) >= 0 && nItems < MAX_ITEMS) {
    String line = s.substring(a, b); a = b + 1;
    if (line.length() > 1) items[nItems++] = {line.substring(1), line[0] == '1'};
  }
  a = 0;
  while ((b = h.indexOf('\n', a)) >= 0 && nSeen < MAX_SEEN) { seen[nSeen++] = h.substring(a, b); a = b + 1; }
}

int openCount() { int n = 0; for (int i = 0; i < nItems; i++) n += !items[i].ticked; return n; }

String clean(String s) {  // trim, cap the length, drop characters that would break storage
  s.trim(); s.replace("\n", " "); s.replace("\r", " ");
  if (s.length() > MAX_NAME) s = s.substring(0, MAX_NAME);
  return s;
}

void remember(const String& name) {  // most recent first, no duplicates
  int at = nSeen;
  for (int i = 0; i < nSeen; i++) if (seen[i].equalsIgnoreCase(name)) { at = i; break; }
  if (at == nSeen && nSeen < MAX_SEEN) nSeen++;
  if (at == MAX_SEEN) at = MAX_SEEN - 1;
  for (int i = at; i > 0; i--) seen[i] = seen[i - 1];
  seen[0] = name;
}

bool addItem(String name) {
  name = clean(name);
  if (name.isEmpty()) return false;
  for (int i = 0; i < nItems; i++)
    if (items[i].name.equalsIgnoreCase(name)) { items[i].ticked = false; remember(name); save(); return true; }
  if (nItems >= MAX_ITEMS) return false;
  items[nItems++] = {name, false};
  remember(name); save();
  flashUntil = millis() + 3000;  // blue blink so the fridge notices a new item
  return true;
}

void clearTicked() {
  int j = 0;
  for (int i = 0; i < nItems; i++) if (!items[i].ticked) items[j++] = items[i];
  nItems = j; save();
}

// ---------- LED and OLED ----------
void showLed() {
  if (millis() < flashUntil) { bool on = (millis() / 250) % 2; rgbLedWrite(LED_PIN, 0, 0, on ? 40 : 0); return; }
  int n = openCount();
  if (n == 0) rgbLedWrite(LED_PIN, 0, 6, 0);   // dim green: nothing to buy
  else rgbLedWrite(LED_PIN, 40, 14, 0);        // amber: something on the list
}

void showOled() {
  if (!haveOled) return;
  int open[MAX_ITEMS], n = 0;
  for (int i = 0; i < nItems; i++) if (!items[i].ticked) open[n++] = i;
  int pages = max(1, (n + ROWS - 1) / ROWS);
  if (page >= pages) page = 0;
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x12_tr);
  char head[32];
  if (pages > 1) snprintf(head, sizeof head, "SHOPPING %d   %d/%d", n, page + 1, pages);
  else snprintf(head, sizeof head, "SHOPPING LIST  %d", n);
  oled.drawStr(0, 10, head);
  oled.drawHLine(0, 13, 128);
  if (n == 0) oled.drawStr(0, 38, "All sorted. Nice!");
  for (int r = 0; r < ROWS && page * ROWS + r < n; r++) {
    String s = "- " + items[open[page * ROWS + r]].name;
    if (s.length() > 21) s = s.substring(0, 20) + "~";  // 21 characters fit across
    oled.drawStr(0, 24 + r * 10, s.c_str());
  }
  oled.sendBuffer();
}

// ---------- web page and JSON API ----------
String jsonEscape(const String& s) {
  String o;
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

void sendList() {
  String j = "{\"v\":" + String(version) + ",\"items\":[";
  for (int i = 0; i < nItems; i++)
    j += String(i ? "," : "") + "{\"n\":\"" + jsonEscape(items[i].name) + "\",\"t\":" + (items[i].ticked ? "1" : "0") + "}";
  j += "],\"seen\":[";
  for (int i = 0; i < nSeen; i++) j += String(i ? "," : "") + "\"" + jsonEscape(seen[i]) + "\"";
  server.send(200, "application/json", j + "]}");
}

const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang=en><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Shopping list</title>
<style>body{font:17px system-ui;margin:0 auto;max-width:480px;padding:12px}h1{font-size:22px}
form{display:flex;gap:6px}input{flex:1;font-size:18px;padding:8px}button{font-size:16px;padding:8px 12px}
li{list-style:none;padding:10px 4px;border-bottom:1px solid #ddd;cursor:pointer}ul{padding:0}
.t{text-decoration:line-through;color:#999}#chips button{margin:3px;font-size:14px;padding:4px 8px}</style>
<h1>Shopping list</h1>
<form id=f><input id=n list=s placeholder="Add milk, bread, sausages..." maxlength=32 autocomplete=off>
<button>Add</button></form><datalist id=s></datalist>
<ul id=l></ul><p><button id=c>Clear ticked</button></p><div id=chips></div>
<script>
let v=-1;const $=id=>document.getElementById(id);
const post=(u,b)=>fetch(u,{method:'POST',body:b}).then(load);
function esc(s){const d=document.createElement('i');d.textContent=s;return d.innerHTML}
async function load(){const d=await(await fetch('/api/list')).json();if(d.v==v)return;v=d.v;
$('l').innerHTML=d.items.map((x,i)=>`<li data-i=${i} class=${x.t?'t':''}>${esc(x.n)}</li>`).join('')||'<li>Nothing to buy</li>';
const on=new Set(d.items.filter(x=>!x.t).map(x=>x.n.toLowerCase()));
const again=d.seen.filter(x=>!on.has(x.toLowerCase())).slice(0,12);
$('s').innerHTML=d.seen.map(x=>`<option value="${esc(x)}">`).join('');
$('chips').innerHTML=again.length?'Add again: '+again.map(x=>`<button data-n="${esc(x)}">${esc(x)}</button>`).join(''):''}
$('l').onclick=e=>{const i=e.target.dataset.i;if(i!==undefined)post('/api/tick?i='+i)};
$('chips').onclick=e=>{const n=e.target.dataset.n;if(n)post('/api/add',new URLSearchParams({name:n}))};
$('f').onsubmit=e=>{e.preventDefault();const n=$('n').value.trim();if(n){$('n').value='';post('/api/add',new URLSearchParams({name:n}))}};
$('c').onclick=()=>post('/api/clear');load();setInterval(load,4000);
</script></html>)HTML";

void setupWeb() {
  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/api/list", HTTP_GET, sendList);
  server.on("/api/add", HTTP_POST, [] {
    if (addItem(server.arg("name"))) sendList(); else server.send(400, "text/plain", "empty name or list full");
  });
  server.on("/api/tick", HTTP_POST, [] {
    int i = server.arg("i").toInt();
    if (server.hasArg("i") && i >= 0 && i < nItems) { items[i].ticked = !items[i].ticked; save(); }
    sendList();
  });
  server.on("/api/clear", HTTP_POST, [] { clearTicked(); sendList(); });
  server.begin();
}

// ---------- setup and loop ----------
void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  rgbLedWrite(LED_PIN, 0, 0, 10);
  prefs.begin("shoplist", false);
  load();

  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.beginTransmission(0x3C);
  haveOled = Wire.endTransmission() == 0;  // carry on without a screen if none answers
  if (haveOled) { oled.begin(); oled.setContrast(60); }
  Serial.printf("OLED %s, %d items loaded\n", haveOled ? "found" : "not found", nItems);

  WiFi.mode(WIFI_STA);
  WiFi.setHostname("shopping-list");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { delay(300); Serial.print('.'); }
  Serial.printf("\nOpen http://shopping-list.local/ or http://%s/\n", WiFi.localIP().toString().c_str());
  MDNS.begin("shopping-list");
  MDNS.addService("http", "tcp", 80);
  setupWeb();
}

void loop() {
  server.handleClient();
  static uint32_t pressedAt = 0, lastDraw = 0, drawnVersion = UINT32_MAX;
  bool down = digitalRead(BUTTON_PIN) == LOW;
  if (down && !pressedAt) pressedAt = millis();
  if (!down && pressedAt) {
    if (millis() - pressedAt > 2000) clearTicked();
    else if (millis() - pressedAt > 40) { page++; lastPage = millis(); drawnVersion = UINT32_MAX; }
    pressedAt = 0;
  }
  if (millis() - lastPage > 6000) { page++; lastPage = millis(); drawnVersion = UINT32_MAX; }  // auto-page
  if (drawnVersion != version || millis() - lastDraw > 30000) { showOled(); drawnVersion = version; lastDraw = millis(); }
  showLed();
  if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  delay(5);
}
