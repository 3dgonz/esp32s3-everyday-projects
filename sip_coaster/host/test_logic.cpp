// Desktop tests for sip_logic.h:  c++ -std=c++17 -Wall -fsanitize=address,undefined test_logic.cpp -o t && ./t
#include "../sip_logic.h"
#include <cstdio>
#include <cstdlib>

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

const uint32_t S = 1000, M = 60000;

// Run the timer from t0 to t1 in 50 ms steps with the glass present or not. Returns sips counted.
int run(SipTimer& t, uint32_t& now, uint32_t ms, bool present, int hour = 12) {
  int n = 0;
  for (uint32_t i = 0; i < ms / 50; i++, now += 50) n += t.step(present, now, hour);
  return n;
}

int main() {
  { // stages at half, three quarters and the full wait
    SipTimer t; t.cfg.intervalMs = 20 * M; uint32_t now = 1000;
    run(t, now, 9 * M + 59 * S, true); CHECK(t.state == CUP_ON); CHECK(t.nudge(now) == NUDGE_NONE);
    run(t, now, 2 * S, true); CHECK(t.nudge(now) == NUDGE_1);
    run(t, now, 5 * M, true); CHECK(t.nudge(now) == NUDGE_2);
    run(t, now, 5 * M, true); CHECK(t.nudge(now) == NUDGE_DUE);
    run(t, now, 60 * M, true); CHECK(t.nudge(now) == NUDGE_DUE);   // stays until lifted
  }
  { // a proper lift counts and restarts; nudge is off while lifted
    SipTimer t; uint32_t now = 0;
    run(t, now, 25 * M, true); CHECK(t.nudge(now) == NUDGE_DUE);
    CHECK(run(t, now, 5 * S, false) == 0); CHECK(t.state == CUP_LIFTED); CHECK(t.nudge(now) == NUDGE_NONE);
    CHECK(run(t, now, 1 * S, true) == 1); CHECK(t.nudge(now) == NUDGE_NONE); CHECK(t.waited(now) < 2 * S);
  }
  { // a knock (under 2 s) is not a sip and the reminder carries on
    SipTimer t; uint32_t now = 0;
    run(t, now, 21 * M, true);
    CHECK(run(t, now, 1500, false) == 0);
    CHECK(run(t, now, 1 * S, true) == 0); CHECK(t.nudge(now) == NUDGE_DUE);
  }
  { // exactly the minimum lift counts
    SipTimer t; uint32_t now = 0;
    run(t, now, 1 * M, true);
    run(t, now, 2000, false);
    CHECK(run(t, now, 100, true) == 1);
  }
  { // away: off longer than awayMs is not a sip; coming back starts a fresh wait
    SipTimer t; t.cfg.awayMs = 10 * M; uint32_t now = 0;
    run(t, now, 5 * M, true);
    CHECK(run(t, now, 10 * M + 100, false) == 0); CHECK(t.state == CUP_AWAY); CHECK(t.nudge(now) == NUDGE_NONE);
    CHECK(run(t, now, 1 * S, true) == 0); CHECK(t.state == CUP_ON); CHECK(t.waited(now) <= 1 * S);
  }
  { // just under awayMs is a sip (a refill trip)
    SipTimer t; t.cfg.awayMs = 10 * M; uint32_t now = 0;
    run(t, now, 5 * M, true);
    run(t, now, 9 * M, false);
    CHECK(run(t, now, 100, true) == 1);
  }
  { // nothing on the coaster from power-up: no reminders
    SipTimer t; uint32_t now = 0;
    run(t, now, 60 * M, false); CHECK(t.state == CUP_NONE); CHECK(t.nudge(now) == NUDGE_NONE);
  }
  { // quiet hours: no reminder overnight, fresh wait when they end
    SipTimer t; uint32_t now = 0;
    run(t, now, 60 * M, true, 23); CHECK(t.nudge(now) == NUDGE_NONE);
    run(t, now, 60 * M, true, 6); CHECK(t.nudge(now) == NUDGE_NONE);
    run(t, now, 9 * M, true, 7); CHECK(t.nudge(now) == NUDGE_NONE);
    run(t, now, 2 * M, true, 7); CHECK(t.nudge(now) == NUDGE_1);
  }
  { // inQuiet edge cases
    SipConfig c; c.quietFrom = 22; c.quietTo = 7;
    CHECK(inQuiet(c, 22)); CHECK(inQuiet(c, 0)); CHECK(inQuiet(c, 6)); CHECK(!inQuiet(c, 7)); CHECK(!inQuiet(c, 21));
    CHECK(!inQuiet(c, -1));
    c.quietFrom = 13; c.quietTo = 14; CHECK(inQuiet(c, 13)); CHECK(!inQuiet(c, 14)); CHECK(!inQuiet(c, 12));
    c.quietFrom = c.quietTo = 5; for (int h = 0; h < 24; h++) CHECK(!inQuiet(c, h));
  }
  { // drank elsewhere restarts the wait only if the glass is on
    SipTimer t; uint32_t now = 0;
    run(t, now, 15 * M, true); CHECK(t.nudge(now) == NUDGE_2);
    t.drankElsewhere(now); CHECK(t.nudge(now) == NUDGE_NONE); CHECK(t.anySip);
  }
  { // millis() wrap-around after 49.7 days
    SipTimer t; uint32_t now = 0xFFFFFFFFu - 5 * M;
    run(t, now, 12 * M, true); CHECK(now < 10 * M); CHECK(t.nudge(now) == NUDGE_1);
  }
  { // day log
    DayLog d; d.addSip(); d.addSip();
    CHECK(!d.setDay(0)); CHECK(d.sips[0] == 2);
    CHECK(!d.setDay(20261224)); CHECK(d.key[0] == 20261224); CHECK(d.sips[0] == 2);   // pre-clock sips kept
    CHECK(!d.setDay(20261224));
    CHECK(d.setDay(20261225)); CHECK(d.sips[0] == 0); CHECK(d.sips[1] == 2); CHECK(d.key[1] == 20261224);
    CHECK(!d.setDay(20261224)); CHECK(d.key[0] == 20261225);                           // clock backwards ignored
    for (uint32_t k = 20261226; k < 20261236; k++) { d.setDay(k); d.addSip(); }
    CHECK(d.key[0] == 20261235); CHECK(d.key[6] == 20261229); CHECK(d.sips[6] == 1);
  }
  { // touch thresholds and hysteresis, both directions
    for (int dir = 0; dir < 2; dir++) {
      TouchSense s; s.empty = dir ? 30000 : 20000; s.glass = dir ? 29000 : 21000;
      float e = s.empty, g = s.glass, d = g - e;
      CHECK(!s.update(e)); CHECK(!s.update(e + 0.6f * d)); CHECK(s.update(e + 0.7f * d));
      CHECK(s.update(e + 0.4f * d)); CHECK(!s.update(e + 0.3f * d));
    }
    TouchSense u; CHECK(!u.update(99999));                       // not calibrated: never present
    TouchSense s; s.empty = 20000; s.glass = 21000;               // slow drift is followed
    for (int i = 0; i < 20 * 600; i++) s.update(20150);           // 10 minutes at +150
    CHECK(s.empty > 20140); CHECK(s.glass - s.empty > 999 && s.glass - s.empty < 1001);
    CHECK(!s.present);
    CHECK(s.update(s.empty + 800)); float e0 = s.empty;           // no drift while a glass is on
    for (int i = 0; i < 1000; i++) s.update(s.empty + 800);
    CHECK(s.empty == e0);
  }
  { // calibration check
    CHECK(calibrationOk(20000, 15, 21000, 20));
    CHECK(!calibrationOk(20000, 15, 20100, 20));     // gap 100 < 6 x 35
    CHECK(!calibrationOk(20000, 1, 20030, 1));       // gap under 0.3 % of the reading
    CHECK(calibrationOk(20000, 1, 19900, 1));        // falling reading is fine too
  }
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
