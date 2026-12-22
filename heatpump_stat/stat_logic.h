// Thermostat rules for heatpump_stat, kept free of Arduino code so host/test_logic.cpp can test them on a computer.
// The rules follow setownley's midea-esp32-thermostat (MIT, https://github.com/setownley/midea-esp32-thermostat):
// on at ON, fully off at OFF (1 degree past ON), the heat pump's own target set 3 degrees beyond OFF so its own
// thermostat never stops the compressor first and leaves the fan running, and 2 min 30 s minimum on and off times.
// Our changes: heat mode as well as cool, one-way infrared instead of the Midea LAN protocol, and a sensor
// fail-safe (no good reading for 2 minutes: switch the heat pump off).
#pragma once
#include <stdint.h>

enum StatMode : uint8_t { MODE_COOL = 0, MODE_HEAT = 1 };
enum Cmd : uint8_t { CMD_NONE = 0, CMD_ON, CMD_OFF };

struct StatConfig {
  StatMode mode = MODE_COOL;
  int onAt = 25;                  // whole degrees C
  uint32_t minOnMs = 150000;      // shortest run before we switch it off
  uint32_t minOffMs = 150000;     // shortest rest before we switch it on (also counted from power-up)
  uint32_t sensorTimeoutMs = 120000;
};

inline int offAt(const StatConfig& c) { return c.mode == MODE_COOL ? c.onAt - 1 : c.onAt + 1; }

// The target temperature we send with "on". Beyond OFF, so the room reaches OFF first and we switch it off.
inline int setpointFor(const StatConfig& c) {
  if (c.mode == MODE_COOL) { int s = offAt(c) - 3; return s < 16 ? 16 : s; }
  int s = offAt(c) + 3; return s > 30 ? 30 : s;
}

struct Thermostat {
  StatConfig cfg;
  bool running = true;      // false: paused by the user (BOOT held, or the page)
  bool unitOn = false;      // what we last told the heat pump. Infrared is one-way, so this is our belief.
  bool sentOnce = false;    // sent at least one command since power-up or resume
  bool offPending = false;  // just paused: send "off" once, then leave the heat pump alone
  bool resend = false;      // settings changed, or "send again" pressed
  int8_t want = -1;         // -1 not decided yet, 0 off, 1 on
  float temp = 0;
  bool everRead = false;
  uint32_t bootAt = 0, changedAt = 0, lastGoodRead = 0;

  void begin(uint32_t now) { bootAt = changedAt = now; }
  void reading(float t, uint32_t now) { temp = t; lastGoodRead = now; everRead = true; }
  bool sensorFailed(uint32_t now) const {
    return now - (everRead ? lastGoodRead : bootAt) > cfg.sensorTimeoutMs;
  }
  uint32_t holdLeft(uint32_t now) const {
    uint32_t need = unitOn ? cfg.minOnMs : cfg.minOffMs, age = now - changedAt;
    return age >= need ? 0 : need - age;
  }
  bool needsSend() const { return want >= 0 && (!sentOnce || (want == 1) != unitOn); }
  bool holding(uint32_t now) const { return running && needsSend() && (want == 1) != unitOn && holdLeft(now) > 0; }

  void pause() { running = false; offPending = true; }
  void resume() { running = true; want = -1; sentOnce = false; }   // someone may have used the remote meanwhile
  void again() { resend = true; }

  Cmd step(uint32_t now) {
    if (!running) {
      if (!offPending) return CMD_NONE;
      offPending = false; resend = false; sentOnce = true; want = 0;
      if (unitOn) { unitOn = false; changedAt = now; }
      return CMD_OFF;                   // pausing switches off at once, no waiting
    }
    if (sensorFailed(now)) want = 0;    // fail-safe
    else if (everRead) {
      if (cfg.mode == MODE_COOL) { if (temp >= cfg.onAt) want = 1; else if (temp <= offAt(cfg)) want = 0; }
      else                       { if (temp <= cfg.onAt) want = 1; else if (temp >= offAt(cfg)) want = 0; }
    }
    if (want < 0) return CMD_NONE;      // between OFF and ON at power-up: wait for the room to decide
    bool w = want == 1;
    if (!needsSend()) {
      if (!resend) return CMD_NONE;
      resend = false;
      return w ? CMD_ON : CMD_OFF;      // same power state, new settings: no wait needed
    }
    if (w != unitOn && holdLeft(now) > 0) return CMD_NONE;   // only a real on/off change waits
    if (w != unitOn) changedAt = now;
    unitOn = w; sentOnce = true; resend = false;
    return w ? CMD_ON : CMD_OFF;
  }
};

// CRC-8 used by Sensirion SHT4x sensors (polynomial 0x31, start 0xFF). 0xBE 0xEF gives 0x92.
inline uint8_t sht4xCrc(const uint8_t* d, int n) {
  uint8_t c = 0xFF;
  for (int i = 0; i < n; i++) {
    c ^= d[i];
    for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x31) : (uint8_t)(c << 1);
  }
  return c;
}
inline float sht4xTemp(uint16_t raw) { return -45.0f + 175.0f * raw / 65535.0f; }
inline float sht4xHumidity(uint16_t raw) {
  float h = -6.0f + 125.0f * raw / 65535.0f;
  return h < 0 ? 0 : (h > 100 ? 100 : h);
}
