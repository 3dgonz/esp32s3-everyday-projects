// Desktop checks for stat_logic.h: c++ -std=c++17 -O1 -o /tmp/test_logic test_logic.cpp && /tmp/test_logic
#include <cstdio>
#include <cmath>
#include "../stat_logic.h"

static int fails = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const uint32_t S = 1000;   // one second in ms

// Feed a reading every 2 s from `from` to `to` (seconds) and return the first command and when it came.
struct Hit { Cmd cmd; uint32_t at; };
static Hit run(Thermostat& t, float temp, uint32_t from, uint32_t to, bool readings = true) {
  for (uint32_t s = from; s <= to; s += 2) {
    if (readings) t.reading(temp, s * S);
    Cmd c = t.step(s * S);
    if (c != CMD_NONE) return {c, s};
  }
  return {CMD_NONE, 0};
}

int main() {
  // Setpoints and OFF
  StatConfig c;
  c.mode = MODE_COOL; c.onAt = 25; CHECK(offAt(c) == 24 && setpointFor(c) == 21, "cool 25 -> off 24 set 21");
  c.onAt = 18; CHECK(setpointFor(c) == 16, "cool 18 -> set clamps to 16");
  c.mode = MODE_HEAT; c.onAt = 19; CHECK(offAt(c) == 20 && setpointFor(c) == 23, "heat 19 -> off 20 set 23");
  c.onAt = 28; CHECK(setpointFor(c) == 30, "heat 28 -> set clamps to 30");

  // Cool mode, ON 25 / OFF 24
  {
    Thermostat t; t.cfg.onAt = 25; t.begin(0);
    Hit h = run(t, 24.5f, 0, 300);
    CHECK(h.cmd == CMD_NONE, "24.5 is between OFF and ON at power-up: nothing sent");
    h = run(t, 25.2f, 302, 600);
    CHECK(h.cmd == CMD_ON && h.at == 302, "25.2 after the power-up wait: ON at once (got %d at %u)", h.cmd, h.at);
    h = run(t, 24.6f, 304, 2000);
    CHECK(h.cmd == CMD_NONE, "24.6 while on: stays on (hysteresis)");
    h = run(t, 24.0f, 2002, 3000);
    CHECK(h.cmd == CMD_OFF && h.at == 2002, "24.0: OFF (got %d at %u)", h.cmd, h.at);
    h = run(t, 25.0f, 2004, 3000);
    CHECK(h.cmd == CMD_ON && h.at == 2152, "back to 25.0 right away: ON only after 150 s off (got %u)", h.at);
    h = run(t, 23.0f, 2154, 3000);
    CHECK(h.cmd == CMD_OFF && h.at == 2302, "cold again right away: OFF only after 150 s on (got %u)", h.at);
    CHECK(!t.unitOn, "unit believed off");
  }
  // Power-up hold: first command waits 150 s from boot
  {
    Thermostat t; t.cfg.onAt = 25; t.begin(0);
    Hit h = run(t, 27.0f, 0, 400);
    CHECK(h.cmd == CMD_ON && h.at == 150, "hot at power-up: ON at 150 s (got %u)", h.at);
    CHECK(t.holding(0) == false, "not holding once sent");
  }
  {
    Thermostat t; t.cfg.onAt = 25; t.begin(0);
    t.reading(27.0f, 10 * S); t.step(10 * S);
    CHECK(t.holding(10 * S) && t.holdLeft(10 * S) == 140 * S, "holding shows 140 s left");
  }
  // Heat mode, ON 19 / OFF 20
  {
    Thermostat t; t.cfg.mode = MODE_HEAT; t.cfg.onAt = 19; t.begin(0);
    Hit h = run(t, 19.5f, 0, 300);
    CHECK(h.cmd == CMD_NONE, "heat: 19.5 undecided");
    h = run(t, 18.9f, 302, 600);
    CHECK(h.cmd == CMD_ON, "heat: 18.9 -> ON");
    h = run(t, 19.9f, 304, 1000);
    CHECK(h.cmd == CMD_NONE, "heat: 19.9 stays on");
    h = run(t, 20.0f, 1002, 2000);
    CHECK(h.cmd == CMD_OFF, "heat: 20.0 -> OFF");
  }
  // Sensor fail-safe
  {
    Thermostat t; t.cfg.onAt = 25; t.begin(0);
    Hit h = run(t, 26.0f, 0, 400);
    CHECK(h.cmd == CMD_ON && h.at == 150, "on at 150");
    h = run(t, 26.0f, 152, 1000, false);         // readings stop after 150 s
    CHECK(h.cmd == CMD_OFF && h.at == 300, "no readings for 2 min, then the minimum run time: OFF at 300 s (got %d at %u)", h.cmd, h.at);
    Thermostat n; n.cfg.onAt = 25; n.begin(0);
    h = run(n, 0, 0, 1000, false);
    CHECK(h.cmd == CMD_OFF && h.at == 122, "no sensor at all: OFF once after 2 min (no wait needed for off (got %d at %u)", h.cmd, h.at);
    h = run(n, 0, 152, 2000, false);
    CHECK(h.cmd == CMD_NONE, "and only once");
    h = run(n, 30.0f, 2002, 3000);
    CHECK(h.cmd == CMD_ON && h.at == 2002, "sensor comes back hot: ON (got %d at %u)", h.cmd, h.at);
  }
  // Pause and resume
  {
    Thermostat t; t.cfg.onAt = 25; t.begin(0);
    run(t, 26.0f, 0, 400);                          // ON at 150
    t.pause();
    CHECK(t.step(160 * S) == CMD_OFF, "pause: OFF at once even inside the minimum run time");
    Hit h = run(t, 30.0f, 162, 1000);
    CHECK(h.cmd == CMD_NONE, "paused: hands off");
    t.resume();
    h = run(t, 30.0f, 1002, 2000);
    CHECK(h.cmd == CMD_ON && h.at == 1002, "resume, hot: ON");
    t.resume();                                     // resume again while it believes the unit is on
    h = run(t, 30.0f, 1004, 2000);
    CHECK(h.cmd == CMD_ON && h.at == 1004, "resume re-sends even if it thinks the unit is already on");
  }
  // Settings change while on: re-send at once
  {
    Thermostat t; t.cfg.onAt = 25; t.begin(0);
    run(t, 26.0f, 0, 400);
    t.cfg.onAt = 24; t.again();
    CHECK(t.step(170 * S) == CMD_ON, "new ON temperature: send again without waiting");
    CHECK(t.step(172 * S) == CMD_NONE, "only once");
  }
  // millis() wrap-around
  {
    Thermostat t; t.cfg.onAt = 25; uint32_t base = 0xFFFFFFFFu - 60 * S; t.begin(base);
    uint32_t sent = 0;
    for (uint32_t s = 0; s < 400; s += 2) { t.reading(27, base + s * S); if (t.step(base + s * S) == CMD_ON) { sent = s; break; } }
    CHECK(sent == 150, "wrap-around: ON at 150 s (got %u)", sent);
  }
  // SHT4x helpers
  {
    uint8_t d[2] = {0xBE, 0xEF};
    CHECK(sht4xCrc(d, 2) == 0x92, "CRC 0xBEEF -> 0x92");
    CHECK(fabsf(sht4xTemp(0x6666) - 25.0f) < 0.01f, "raw 0x6666 -> 25.0 C (%.3f)", sht4xTemp(0x6666));
    CHECK(sht4xHumidity(0) == 0 && sht4xHumidity(65535) == 100, "humidity clamps");
  }
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
