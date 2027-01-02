// Retro desk clock for an ESP32-S3 and a 0.96" 128x64 I2C OLED (SSD1306, or SH1106 with OLED_SH1106).
// Pages: a VFD-style clock (unlit segments shown faintly, like an old vacuum-fluorescent display),
// today's weather from Open-Meteo, a little pixel scene that follows the real weather and the
// time of day, and a focus timer.
//   BOOT short press: next page.   BOOT held 1 s: start / stop the focus timer.
// The pages take turns on their own; after a press the page you picked stays for 2 minutes.
// Quiet hours: clock only, lowest brightness, RGB LED off.
// Idea from melihkoray's Phosphor (Waveshare ESP32-S3-Touch-LCD-3.49); this is our own, much smaller code.
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <time.h>
#include <sys/time.h>
#include "root_ca.h"
#include "clock_types.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif
#ifndef LATITUDE                       // Auckland CBD; set yours in secrets.h
#define LATITUDE -36.85
#define LONGITUDE 174.76
#define PLACE_NAME "Auckland"
#endif
#ifndef TIMEZONE
#define TIMEZONE "NZST-12NZDT,M9.5.0,M4.1.0/3"   // New Zealand, daylight saving included
#endif
#ifndef CLOCK_24H
#define CLOCK_24H 0
#endif
#ifndef QUIET_FROM
#define QUIET_FROM 22                  // quiet hours 10 pm ...
#endif
#ifndef QUIET_TO
#define QUIET_TO 7                     // ... to 7 am (set both the same to turn off)
#endif
#ifndef FOCUS_MIN
#define FOCUS_MIN 25
#endif
#ifndef OLED_SDA                       // the 3DGo retro TV case wiring; GPIO8/9 are fine too
#define OLED_SDA 20
#define OLED_SCL 21
#endif
#ifndef LED_BRIGHTNESS
#define LED_BRIGHTNESS 40              // 0-255, daytime only
#endif

const int LED_PIN = 48, BUTTON_PIN = 0;
#ifndef WEATHER_EVERY_S
#define WEATHER_EVERY_S (15 * 60)      // new forecast every 15 minutes
#endif
#ifndef WEATHER_RETRY_S
#define WEATHER_RETRY_S (2 * 60)       // try again after 2 minutes if it failed
#endif
#ifndef WEATHER_STALE_S
#define WEATHER_STALE_S (2 * 3600)     // older than this shows "old"
#endif

#ifdef OLED_SH1106
U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, OLED_SCL, OLED_SDA);
#else
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, OLED_SCL, OLED_SDA);
#endif

// ---------- weather (filled in by a background task) ----------
Weather wx;
SemaphoreHandle_t wxLock, logLock;

// Serial lines from two tasks: take a lock so one line never lands inside another.
#define LOG(...) do { xSemaphoreTake(logLock, portMAX_DELAY); Serial.printf(__VA_ARGS__); xSemaphoreGive(logLock); } while (0)

Weather getWeather() {
  xSemaphoreTake(wxLock, portMAX_DELAY);
  Weather w = wx;
  xSemaphoreGive(wxLock);
  return w;
}


// WMO weather codes as used by Open-Meteo
const char *describe(int c) {
  switch (c) {
    case 0: return "Clear";
    case 1: return "Mostly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Icy drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: case 73: case 75: case 77: return "Snow";
    case 80: case 81: return "Showers";
    case 82: return "Heavy showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunder, hail";
    default: return "--";
  }
}

Icon iconFor(int c) {
  if (c <= 1) return I_SUN;
  if (c == 2) return I_PARTLY;
  if (c == 3) return I_CLOUD;
  if (c == 45 || c == 48) return I_FOG;
  if (c >= 51 && c <= 57) return I_DRIZZLE;
  if ((c >= 61 && c <= 67) || (c >= 80 && c <= 82)) return I_RAIN;
  if ((c >= 71 && c <= 77) || c == 85 || c == 86) return I_SNOW;
  if (c >= 95) return I_THUNDER;
  return I_CLOUD;
}

int minutesOf(const char *iso) {          // "2027-01-03T06:06" -> 366
  const char *t = strchr(iso, 'T');
  return t ? atoi(t + 1) * 60 + atoi(t + 4) : -1;
}

bool fetchWeather() {
  char url[400];
  snprintf(url, sizeof url,
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,weather_code,wind_speed_10m,is_day"
           "&daily=temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset"
           "&timezone=auto&forecast_days=1",
           (double)LATITUDE, (double)LONGITUDE);
#ifdef WEATHER_TEST_IP                    // test builds read a mock server instead
  snprintf(url, sizeof url, "http://%s:%d/wx", IPAddress(WEATHER_TEST_IP).toString().c_str(), WEATHER_TEST_PORT);
#endif
  NetworkClientSecure tls;
  tls.setCACert(ROOT_CA);
  NetworkClient plain;
  HTTPClient http;
  http.setTimeout(10000);
  http.useHTTP10(true);                   // no chunked replies, so the JSON can be read as a stream
  bool ok = strncmp(url, "https:", 6) == 0 ? http.begin(tls, url) : http.begin(plain, url);
  if (!ok) return false;
  int status = http.GET();
  if (status != 200) {
    LOG("weather: HTTP %d\n", status);
    http.end();
    return false;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  JsonVariant cur = doc["current"], day = doc["daily"];
  if (err || !cur["temperature_2m"].is<float>() || !cur["weather_code"].is<int>() ||
      !day["temperature_2m_max"][0].is<float>()) {
    LOG("weather: bad reply (%s)\n", err ? err.c_str() : "fields missing");
    return false;
  }
  Weather w;
  w.valid = true;
  w.temp = cur["temperature_2m"];
  w.code = cur["weather_code"];
  w.wind = cur["wind_speed_10m"] | 0.0f;
  w.day = (cur["is_day"] | 1) == 1;
  w.hi = day["temperature_2m_max"][0];
  w.lo = day["temperature_2m_min"][0] | w.temp;
  w.rain = day["precipitation_probability_max"][0] | 0;
  int rise = minutesOf(day["sunrise"][0] | ""), set = minutesOf(day["sunset"][0] | "");
  if (rise >= 0 && set > rise) w.sunrise = rise, w.sunset = set;
  w.fetched = time(nullptr);
  xSemaphoreTake(wxLock, portMAX_DELAY);
  wx = w;
  xSemaphoreGive(wxLock);
  LOG("weather: %.1fC code %d %s, high %.1f low %.1f, rain %d%%, wind %.0f km/h, %s, sun %02d:%02d-%02d:%02d\n",
                w.temp, w.code, describe(w.code), w.hi, w.lo, w.rain, w.wind, w.day ? "day" : "night",
                w.sunrise / 60, w.sunrise % 60, w.sunset / 60, w.sunset % 60);
  return true;
}

bool clockSet() { return time(nullptr) > 1700000000; }

void weatherTask(void *) {
  for (;;) {
    if (WiFi.status() != WL_CONNECTED || !clockSet()) {   // TLS needs the right date
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    bool ok = fetchWeather();
    vTaskDelay(pdMS_TO_TICKS((ok ? WEATHER_EVERY_S : WEATHER_RETRY_S) * 1000UL));
  }
}

// ---------- drawing helpers ----------
int ox = 0, oy = 0;                       // burn-in shift, moves everything by a pixel each minute

void px(int x, int y) { oled.drawPixel(x + ox, y + oy); }
void hline(int x, int y, int w) { oled.drawHLine(x + ox, y + oy, w); }
void vline(int x, int y, int h) { oled.drawVLine(x + ox, y + oy, h); }
void box(int x, int y, int w, int h) { oled.drawBox(x + ox, y + oy, w, h); }
void frame(int x, int y, int w, int h) { oled.drawFrame(x + ox, y + oy, w, h); }
void disc(int x, int y, int r) { oled.drawDisc(x + ox, y + oy, r); }
void circle(int x, int y, int r) { oled.drawCircle(x + ox, y + oy, r); }
void text(int x, int y, const char *s) { oled.drawStr(x + ox, y + oy, s); }
void textRight(int x, int y, const char *s) { text(x - oled.getStrWidth(s), y, s); }
void degree(int x, int y, int r) { circle(x + r, y + r, r); }

// One segment of a seven-segment digit, with bevelled ends. Lit segments are solid;
// unlit ones are a sparse dot pattern, like the ghost of an unlit VFD segment.
void segment(int x, int y, int len, int t, bool horizontal, bool lit) {
  for (int i = 0; i < t; i++) {
    int inset = abs(2 * i - (t - 1)) / 2;
    for (int j = inset; j < len - inset; j++) {
      int sx = horizontal ? x + j : x + i, sy = horizontal ? y + i : y + j;
      if (lit || ((sx + ox + 2 * (sy + oy)) % 5 == 0)) px(sx, sy);
    }
  }
}

const uint8_t DIGITS[] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};  // bits: a b c d e f g

// d: 0-9, or -1 for all segments unlit
void digit(int x, int y, int w, int h, int t, int d) {
  uint8_t s = d >= 0 && d <= 9 ? DIGITS[d] : 0;
  int half = h / 2;
  segment(x + 1, y, w - 2, t, true, s & 0x01);                    // a
  segment(x + w - t, y + 1, half - 1, t, false, s & 0x02);        // b
  segment(x + w - t, y + half + 1, half - 1, t, false, s & 0x04); // c
  segment(x + 1, y + h - t + 1, w - 2, t, true, s & 0x08);        // d
  segment(x, y + half + 1, half - 1, t, false, s & 0x10);         // e
  segment(x, y + 1, half - 1, t, false, s & 0x20);                // f
  segment(x + 1, y + half - t / 2 + 1, w - 2, t, true, s & 0x40); // g
}

void colon(int x, int y, int h, bool lit) {
  for (int k = 0; k < 2; k++) {
    int cy = y + (k ? h * 2 / 3 : h / 3) - 2;
    for (int i = 0; i < 4; i++)
      for (int j = 0; j < 4; j++)
        if (lit || ((x + i + ox + 2 * (cy + j + oy)) % 5 == 0)) px(x + i, cy + j);
  }
}

// Four big digits with a colon: HH:MM or MM:SS. Leading digit -1 = unlit.
void bigTime(int a, int b, int c, int d, bool colonLit, const char *tag) {
  const int y = 13, w = 22, h = 38, t = 4;
  digit(5, y, w, h, t, a);
  digit(31, y, w, h, t, b);
  colon(61, y, h, colonLit);
  digit(71, y, w, h, t, c);
  digit(97, y, w, h, t, d);
  if (tag) {
    oled.setFont(u8g2_font_4x6_tr);
    text(59, y + h, tag);
  }
}

// ---------- weather icons (about 36 x 36) ----------
void sun(int cx, int cy, int r) {
  disc(cx, cy, r);
  for (int k = 0; k < 8; k++) {
    float a = k * PI / 4;
    for (int s = r + 3; s <= r + 6; s++) px(cx + lroundf(cosf(a) * s), cy + lroundf(sinf(a) * s));
  }
}
void moon(int cx, int cy, int r) {
  disc(cx, cy, r);
  oled.setDrawColor(0);
  disc(cx + r / 2 + 1, cy - r / 3, r - 1);
  oled.setDrawColor(1);
}
void cloud(int x, int y, int w) {          // x,y = bottom-left corner
  int h = w / 3;
  box(x + h / 2, y - h, w - h, h);
  disc(x + h / 2, y - h / 2, h / 2);
  disc(x + w - h / 2, y - h / 2, h / 2);
  disc(x + w / 3, y - h, h * 2 / 3);
  disc(x + w * 2 / 3 - 1, y - h, h / 2 + 1);
}
void cloudHollow(int x, int y, int w) {    // a cloud with a dark inside, to sit over a sun
  cloud(x, y, w);
  oled.setDrawColor(0);
  cloud(x + 2, y - 2, w - 4);
  oled.setDrawColor(1);
}

void drawIcon(Icon ic, bool day, int x, int y, int frameNo) {
  switch (ic) {
    case I_SUN: day ? sun(x + 18, y + 18, 8) : moon(x + 18, y + 18, 11); break;
    case I_PARTLY:
      day ? sun(x + 23, y + 12, 6) : moon(x + 24, y + 11, 8);
      oled.setDrawColor(0); cloud(x + 1, y + 32, 30); oled.setDrawColor(1);
      cloudHollow(x + 2, y + 31, 28);
      break;
    case I_CLOUD: cloud(x + 2, y + 26, 32); break;
    case I_FOG:
      for (int r = 0; r < 5; r++) hline(x + 3 + (r % 2) * 4, y + 10 + r * 5, 28);
      break;
    case I_DRIZZLE: case I_RAIN: case I_SNOW: case I_THUNDER:
      cloud(x + 2, y + 20, 32);
      for (int k = 0; k < 5; k++) {
        int dx = x + 6 + k * 6, dy = y + 23 + ((k * 7 + frameNo) % 4) * 2;
        if (ic == I_SNOW) { px(dx, dy); px(dx - 1, dy + 1); px(dx + 1, dy + 1); px(dx, dy + 2); }
        else if (ic == I_DRIZZLE) { px(dx, dy); px(dx - 1, dy + 3); }
        else if (ic == I_RAIN) vline(dx - (k % 2), dy, 5);
      }
      if (ic == I_THUNDER) {
        for (int k = 0; k < 6; k++) px(x + 18 - k / 2, y + 22 + k);
        hline(x + 15, y + 28, 5);
        for (int k = 0; k < 6; k++) px(x + 19 - k / 2, y + 28 + k);
      }
      break;
  }
}

// ---------- pages ----------
const char *PAGE_NAMES[] = {"clock", "weather", "scene", "focus"};
Page page = P_CLOCK;
uint32_t pageSince = 0, userUntil = 0;
bool quiet = false;

uint32_t focusStart = 0, focusDoneAt = 0;
bool focusRunning = false;
const uint32_t FOCUS_MS = FOCUS_MIN * 60000UL;

void shortTime(const struct tm &t, char *buf, size_t n) {   // "9:05pm" or "21:05"
  if (CLOCK_24H) strftime(buf, n, "%H:%M", &t);
  else snprintf(buf, n, "%d:%02d%s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? "am" : "pm");
}

void topLine(const struct tm &t, const Weather &w, bool timeOnRight) {
  char buf[24];
  oled.setFont(u8g2_font_6x10_tr);
  strftime(buf, sizeof buf, "%a %e %b", &t);
  text(1, 8, buf);
  if (timeOnRight) return;
  if (w.valid) {
    snprintf(buf, sizeof buf, "%d", (int)lroundf(w.temp));
    textRight(120, 8, buf);
    degree(121, 1, 1);
  }
}

void drawClock(const struct tm &t, const Weather &w) {
  topLine(t, w, false);
  int hour = t.tm_hour;
  const char *tag = nullptr;
  if (!CLOCK_24H) {
    tag = hour < 12 ? "AM" : "PM";
    hour = hour % 12 ? hour % 12 : 12;
  }
  int tens = hour / 10;
  bigTime(tens || CLOCK_24H ? tens : -1, hour % 10, t.tm_min / 10, t.tm_min % 10, t.tm_sec % 2 == 0, tag);
  for (int s = 0; s < 60; s++) {            // seconds: 60 dots, lit as the minute goes
    if (s <= t.tm_sec) box(4 + s * 2, 57, 1, 3);
    else if (s % 5 == 0) px(4 + s * 2, 58);
  }
}

void drawWaiting(const char *why) {
  bigTime(-1, -1, -1, -1, false, nullptr);
  oled.setFont(u8g2_font_6x10_tr);
  text(1, 8, why);
}

void drawWeather(const struct tm &t, const Weather &w, int frameNo, time_t now) {
  char buf[40];
  oled.setFont(u8g2_font_6x10_tr);
  text(1, 8, PLACE_NAME);
  if (!w.valid) {
    text(1, 36, "Waiting for weather");
    return;
  }
  bool stale = now - w.fetched > (time_t)WEATHER_STALE_S;
  if (stale) textRight(127, 8, "old");
  else { shortTime(t, buf, sizeof buf); textRight(127, 8, buf); }
  drawIcon(iconFor(w.code), w.day, 3, 14, frameNo);
  oled.setFont(u8g2_font_logisoso22_tn);
  snprintf(buf, sizeof buf, "%d", (int)lroundf(w.temp));
  text(46, 38, buf);
  int tx = 46 + oled.getStrWidth(buf) + 1;
  degree(tx, 16, 2);
  oled.setFont(u8g2_font_6x10_tr);
  text(tx + 7, 24, "C");
  text(46, 50, describe(w.code));
  oled.setFont(u8g2_font_5x7_tr);
  snprintf(buf, sizeof buf, "H%d L%d Rain%d%% %dkm/h", (int)lroundf(w.hi), (int)lroundf(w.lo), w.rain,
           (int)lroundf(w.wind));
  text(1, 63, buf);
}

// Hills, a bach, and the sky as it is outside: sun or moon where it is now, clouds,
// rain, drizzle, snow, fog or lightning from the current weather code.
void drawScene(const struct tm &t, const Weather &w, uint32_t frameNo) {
  Icon ic = w.valid ? iconFor(w.code) : I_SUN;
  int nowMin = t.tm_hour * 60 + t.tm_min;
  bool day = w.valid ? w.day : (t.tm_hour >= 7 && t.tm_hour < 20);
  bool clouds = ic != I_SUN && ic != I_FOG;
  bool thunderFlash = ic == I_THUNDER && frameNo % 90 < 2;

  // sun or moon on an arc across the sky
  if (!clouds || ic == I_PARTLY) {
    float f;
    if (day) f = float(nowMin - w.sunrise) / max(1, w.sunset - w.sunrise);
    else {
      int len = 1440 - w.sunset + w.sunrise;
      f = float((nowMin - w.sunset + 1440) % 1440) / max(1, len);
    }
    f = constrain(f, 0.0f, 1.0f);
    int sx = 10 + f * 108, sy = 30 - sinf(f * PI) * 22;
    day ? sun(sx, sy, 4) : moon(sx, sy, 5);
  }
  if (!day && !clouds) {                     // stars, twinkling
    for (int k = 0; k < 18; k++) {
      int sx = (k * 53 + 7) % 124 + 2, sy = (k * 29 + 3) % 30 + 1;
      if ((frameNo / 6 + k * 5) % 11) px(sx, sy);
    }
  }
  if (clouds) {                              // clouds drifting east to west
    int n = ic == I_PARTLY ? 2 : 4;
    for (int k = 0; k < n; k++) {
      int cw = 22 + (k % 2) * 8;
      int cx = (int)((frameNo / 3 + k * 41) % 170) - 30;
      cloud(cx, 12 + (k % 2) * 8, cw);
    }
  }
  // far hills dotted, near hills solid
  for (int x = 0; x < 128; x++) {
    int far = 40 + lroundf(5 * sinf(x * 0.05f + 1.0f) + 3 * sinf(x * 0.13f));
    int near = 50 + lroundf(4 * sinf(x * 0.04f + 2.5f) + 2 * sinf(x * 0.11f + 0.7f));
    for (int y = far; y < near; y++) if ((x + 2 * y) % 5 == 0) px(x, y);
    vline(x, near, 64 - near);
  }
  // the bach: dark shape cut out of the near hill, window lit at night
  int bx = 86, by = 43;
  oled.setDrawColor(0);
  box(bx - 1, by - 1, 18, 14);
  oled.setDrawColor(1);
  frame(bx, by + 4, 16, 9);
  for (int k = 0; k <= 8; k++) hline(bx + 8 - k, by - 4 + k, 2 * k + 1);
  if (day) frame(bx + 3, by + 6, 4, 4);
  else box(bx + 3, by + 6, 4, 4);
  frame(bx + 10, by + 7, 4, 6);
  // precipitation and fog
  if (ic == I_RAIN || ic == I_THUNDER || ic == I_DRIZZLE || ic == I_SNOW) {
    int n = ic == I_DRIZZLE ? 14 : 26;
    for (int k = 0; k < n; k++) {
      int speed = ic == I_SNOW ? 1 : 3;
      int dx = (k * 37 + 11) % 128 - (ic == I_SNOW ? 0 : (int)(frameNo % 64) / 8);
      int dy = (int)((frameNo * speed + k * 23) % 64);
      if (ic == I_SNOW) px((dx + (int)((frameNo / 8 + k) % 3)) & 127, dy);
      else if (ic == I_DRIZZLE) px(dx & 127, dy);
      else { px(dx & 127, dy); px((dx - 1) & 127, dy + 1); px((dx - 1) & 127, dy + 2); }
    }
  }
  if (ic == I_FOG) {
    oled.setDrawColor(0);
    for (int r = 0; r < 4; r++) {
      int shift = (frameNo / 4 + r * 9) % 10;
      for (int x = -10; x < 128; x += 2) px(x + shift, 30 + r * 7);
    }
    oled.setDrawColor(1);
    for (int r = 0; r < 3; r++) for (int x = (r * 3) % 8; x < 128; x += 8) hline(x, 20 + r * 6, 4);
  }
  if (thunderFlash) { oled.setDrawColor(2); box(0, 0, 128, 64); oled.setDrawColor(1); }
  // small time top-right
  char buf[12];
  shortTime(t, buf, sizeof buf);
  oled.setFont(u8g2_font_4x6_tr);
  oled.setDrawColor(0);
  box(126 - oled.getStrWidth(buf), 0, oled.getStrWidth(buf) + 2, 7);
  oled.setDrawColor(1);
  textRight(127, 6, buf);
}

void drawFocus(uint32_t nowMs) {
  oled.setFont(u8g2_font_6x10_tr);
  char buf[24];
  if (focusRunning) {
    uint32_t left = FOCUS_MS - min(FOCUS_MS, nowMs - focusStart);
    uint32_t secs = (left + 999) / 1000;
    int m = secs / 60, s = secs % 60;
    text(1, 8, "FOCUS");
    snprintf(buf, sizeof buf, "%d min", FOCUS_MIN);
    textRight(127, 8, buf);
    bigTime(m >= 10 ? m / 10 : -1, m % 10, s / 10, s % 10, true, nullptr);
    int done = (int)((uint64_t)(nowMs - focusStart) * 120 / FOCUS_MS);
    frame(4, 56, 120, 5);
    box(4, 56, min(done, 120), 5);
  } else if (focusDoneAt && nowMs - focusDoneAt < 60000) {
    text(1, 8, "DONE - take a break");
    bool on = (nowMs / 500) % 2;
    bigTime(on ? 0 : -1, on ? 0 : -1, on ? 0 : -1, on ? 0 : -1, on, nullptr);
  } else {
    text(1, 8, "FOCUS TIMER");
    int m = FOCUS_MIN;
    bigTime(m >= 10 ? m / 10 : -1, m % 10, 0, 0, true, nullptr);
    oled.setFont(u8g2_font_5x7_tr);
    text(4, 62, "Hold BOOT to start");
  }
}

// ---------- LED ----------
void setLed(uint8_t r, uint8_t g, uint8_t b) {
  static uint32_t last = 0xFFFFFFFF;
  uint32_t v = (uint32_t)r << 16 | g << 8 | b;
  if (v == last) return;
  last = v;
  rgbLedWrite(LED_PIN, r, g, b);
}

void updateLed(uint32_t nowMs) {
  if (quiet || LED_BRIGHTNESS == 0) return setLed(0, 0, 0);
  uint8_t b = LED_BRIGHTNESS;
  if (focusDoneAt && nowMs - focusDoneAt < 10000)        // green blinks for 10 s when time's up
    return (nowMs / 250) % 2 ? setLed(0, b, 0) : setLed(0, 0, 0);
  if (focusRunning) return setLed(b / 4, b / 8, 0);       // faint amber while you focus
  setLed(0, 0, 0);
}

// ---------- button ----------
void showPage(Page p, uint32_t nowMs, const char *why) {
  page = p;
  pageSince = nowMs;
  LOG("page: %s (%s)\n", PAGE_NAMES[p], why);
}

void startStopFocus(uint32_t nowMs) {
  if (focusRunning) {
    focusRunning = false;
    LOG("focus: stopped\n");
  } else {
    focusRunning = true;
    focusStart = nowMs;
    focusDoneAt = 0;
    LOG("focus: started, %d min\n", FOCUS_MIN);
  }
  userUntil = nowMs + 120000;
  showPage(P_FOCUS, nowMs, "button hold");
}

void readButton(uint32_t nowMs) {
  static bool down = false, held = false;
  static uint32_t downAt = 0;
  bool pressed = digitalRead(BUTTON_PIN) == LOW;
  if (pressed && !down) { down = true; held = false; downAt = nowMs; }
  if (pressed && down && !held && nowMs - downAt >= 1000) { held = true; startStopFocus(nowMs); }
  if (!pressed && down) {
    down = false;
    if (!held && nowMs - downAt >= 30) {
      if (focusDoneAt && !focusRunning) focusDoneAt = 0;   // any press clears "done"
      userUntil = nowMs + 120000;
      showPage(Page((page + 1) % PAGES), nowMs, "button");
    }
  }
}

// Pages take turns unless someone pressed the button in the last 2 minutes.
void autoRotate(uint32_t nowMs) {
  if ((int32_t)(userUntil - nowMs) > 0) return;
  if (focusRunning || (focusDoneAt && nowMs - focusDoneAt < 60000)) {
    if (page != P_FOCUS) showPage(P_FOCUS, nowMs, "focus");
    return;
  }
  if (quiet) {
    if (page != P_CLOCK) showPage(P_CLOCK, nowMs, "quiet");
    return;
  }
  static const uint32_t STAY_MS[] = {30000, 10000, 15000, 0};
  if (page == P_FOCUS) return showPage(P_CLOCK, nowMs, "auto");
  if (nowMs - pageSince >= STAY_MS[page]) showPage(Page((page + 1) % P_FOCUS), nowMs, "auto");
}

bool inQuietHours(const struct tm &t) {
  if (QUIET_FROM == QUIET_TO) return false;
  int h = t.tm_hour;
  return QUIET_FROM < QUIET_TO ? (h >= QUIET_FROM && h < QUIET_TO) : (h >= QUIET_FROM || h < QUIET_TO);
}

// ---------- serial, for testing: "dump" prints the screen as hex, "page weather" shows a page ----------
void serialCommands() {
  static char line[24];
  static int n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line[n] = 0;
      if (!strcmp(line, "dump")) {
        static char out[2100];                // one write, so the weather task can't print into the middle
        uint8_t *fb = oled.getBufferPtr();
        int k = snprintf(out, sizeof out, "FB %s ", PAGE_NAMES[page]);
        for (int i = 0; i < 1024; i++) k += snprintf(out + k, sizeof out - k, "%02x", fb[i]);
        out[k++] = '\n';
        xSemaphoreTake(logLock, portMAX_DELAY);
        Serial.write((const uint8_t *)out, k);
        Serial.flush();
        xSemaphoreGive(logLock);
      }
      bool known = !strcmp(line, "dump") || !n;
      for (int p = 0; p < PAGES; p++)
        if (!strncmp(line, "page ", 5) && !strcmp(line + 5, PAGE_NAMES[p])) {
          known = true;
          userUntil = millis() + 120000;
          showPage(Page(p), millis(), "serial");
        }
      if (!known) LOG("unknown command '%s' (try: dump, page clock|weather|scene|focus)\n", line);
      n = 0;
    } else if (n < (int)sizeof line - 1) line[n++] = c;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  setLed(0, 0, 0);
  wxLock = xSemaphoreCreateMutex();
  logLock = xSemaphoreCreateMutex();

  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.beginTransmission(0x3C);
  bool found = Wire.endTransmission() == 0;
  LOG("retro_clock: OLED %s on SDA %d / SCL %d\n", found ? "found" : "NOT found", OLED_SDA, OLED_SCL);
  oled.setBusClock(400000);
  oled.begin();
  oled.setContrast(160);

  setenv("TZ", TIMEZONE, 1);
  tzset();
#ifdef TEST_START_EPOCH                     // tests start the clock at a chosen moment
  struct timeval tv = {(time_t)TEST_START_EPOCH, 0};
  settimeofday(&tv, nullptr);
#else
  configTzTime(TIMEZONE, "nz.pool.ntp.org", "pool.ntp.org", "time.google.com");
#endif
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("retro-clock");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  xTaskCreatePinnedToCore(weatherTask, "weather", 12288, nullptr, 1, nullptr, 0);
}

void loop() {
  static uint32_t frameNo = 0, lastFrame = 0, lastMinute = 99;
  static bool wasConnected = false, wasSet = false;
  uint32_t nowMs = millis();
  readButton(nowMs);
  serialCommands();

  if (WiFi.status() == WL_CONNECTED && !wasConnected) LOG("wifi: connected\n");
  wasConnected = WiFi.status() == WL_CONNECTED;
  if (focusRunning && nowMs - focusStart >= FOCUS_MS) {
    focusRunning = false;
    focusDoneAt = nowMs;
    LOG("focus: done\n");
  }

  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  if (clockSet() && !wasSet) {
    char buf[40];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S %Z", &t);
    LOG("clock: %s\n", buf);
  }
  wasSet = clockSet();
  if (wasSet) {
    bool q = inQuietHours(t);
    if (q != quiet) {
      quiet = q;
      oled.setContrast(quiet ? 1 : 160);
      LOG("quiet hours: %s\n", quiet ? "on" : "off");
    }
    if ((uint32_t)t.tm_min != lastMinute) {   // shift the picture one pixel every minute
      lastMinute = t.tm_min;
      static const int8_t SX[] = {0, 1, 1, 0}, SY[] = {0, 0, 1, 1};
      ox = SX[t.tm_min % 4];
      oy = SY[t.tm_min % 4];
    }
  }
  autoRotate(nowMs);
  updateLed(nowMs);

  uint32_t frameMs = page == P_SCENE ? 80 : 200;
  if (nowMs - lastFrame < frameMs) { delay(5); return; }
  lastFrame = nowMs;
  frameNo++;
  Weather w = getWeather();
  oled.clearBuffer();
  if (page == P_FOCUS) drawFocus(nowMs);
  else if (!wasSet) drawWaiting(WiFi.status() == WL_CONNECTED ? "Setting clock..." : "Joining Wi-Fi...");
  else if (page == P_CLOCK) drawClock(t, w);
  else if (page == P_WEATHER) drawWeather(t, w, frameNo, now);
  else drawScene(t, w, frameNo);
  oled.sendBuffer();
}
