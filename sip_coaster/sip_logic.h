// Drinking-reminder rules for sip_coaster, kept free of Arduino code so host/test_logic.cpp can test them on a
// computer. The idea (a coaster that notices when you lift your drink and nudges you with colours if you haven't
// for a while) comes from Alain's T.A.S.C. "Take A Sip Coaster" (https://github.com/awall9999/T.A.S.C.); that
// repository has no licence, so this is our own code written from the project description, not a port.
// Our changes: the wait is configurable, short lifts (knocks, sensor flicker) don't count, a long absence means
// the glass was taken away rather than drunk from, no reminders in quiet hours, a sip count per day with a goal,
// and a capacitive sensor made from kitchen foil as well as a plain switch / IR module input.
#pragma once
#include <stdint.h>
#include <math.h>

enum Nudge : uint8_t { NUDGE_NONE = 0, NUDGE_1, NUDGE_2, NUDGE_DUE };
enum CupState : uint8_t { CUP_NONE = 0, CUP_ON, CUP_LIFTED, CUP_AWAY };

struct SipConfig {
  uint32_t intervalMs = 20UL * 60000;  // time on the coaster before the red/blue "drink now" reminder
  uint32_t minLiftMs = 2000;           // lifts shorter than this are knocks or sensor flicker, not sips
  uint32_t awayMs = 10UL * 60000;      // off the coaster longer than this: taken away, not a sip
  uint8_t quietFrom = 22, quietTo = 7; // local hours with no reminders; equal values = no quiet time
  uint16_t goal = 8;                   // sips a day
};

inline bool inQuiet(const SipConfig& c, int hour) {
  if (hour < 0 || c.quietFrom == c.quietTo) return false;     // clock not set yet: never quiet
  if (c.quietFrom < c.quietTo) return hour >= c.quietFrom && hour < c.quietTo;
  return hour >= c.quietFrom || hour < c.quietTo;             // across midnight, e.g. 22 to 7
}

struct SipTimer {
  SipConfig cfg;
  CupState state = CUP_NONE;
  uint32_t timerFrom = 0;    // start of the current wait: glass put down, last sip, or end of quiet hours
  uint32_t liftedAt = 0;
  uint32_t lastSipAt = 0;
  bool anySip = false;

  // present: "something is on the coaster" (already smoothed by the sensor code). hour: local hour or -1.
  // Returns true on the step a sip is counted.
  bool step(bool present, uint32_t now, int hour) {
    bool sip = false;
    switch (state) {
      case CUP_NONE:
      case CUP_AWAY:
        if (present) { state = CUP_ON; timerFrom = now; }
        break;
      case CUP_ON:
        if (!present) { state = CUP_LIFTED; liftedAt = now; }
        break;
      case CUP_LIFTED:
        if (present) {
          state = CUP_ON;
          if (now - liftedAt >= cfg.minLiftMs) { sip = true; timerFrom = now; lastSipAt = now; anySip = true; }
          // shorter: a knock. Keep timing from before, so a reminder that was showing carries on.
        } else if (now - liftedAt > cfg.awayMs) state = CUP_AWAY;
        break;
    }
    if (state == CUP_ON && inQuiet(cfg, hour)) timerFrom = now;   // nothing overnight; fresh start in the morning
    return sip;
  }

  // BOOT button or the page: "I had a drink somewhere else".
  void drankElsewhere(uint32_t now) { lastSipAt = now; anySip = true; if (state == CUP_ON) timerFrom = now; }

  uint32_t waited(uint32_t now) const { return state == CUP_ON ? now - timerFrom : 0; }

  Nudge nudge(uint32_t now) const {
    if (state != CUP_ON) return NUDGE_NONE;         // lifted or away: you're drinking, or it isn't here
    uint32_t w = now - timerFrom;
    if (w >= cfg.intervalMs) return NUDGE_DUE;
    if (w >= cfg.intervalMs / 4 * 3) return NUDGE_2;
    if (w >= cfg.intervalMs / 2) return NUDGE_1;
    return NUDGE_NONE;
  }
};

// Sips per day for the last 7 days. key = yyyymmdd local date, [0] is today.
struct DayLog {
  uint32_t key[7] = {0};
  uint16_t sips[7] = {0};
  // Call with today's date whenever the clock is known. Returns true if a new day started.
  bool setDay(uint32_t k) {
    if (k == 0 || k == key[0]) return false;
    if (key[0] == 0) { key[0] = k; return false; }  // sips counted before the clock was set belong to today
    if (k < key[0]) return false;                  // clock went backwards: ignore
    for (int i = 6; i > 0; i--) { key[i] = key[i - 1]; sips[i] = sips[i - 1]; }
    key[0] = k; sips[0] = 0;
    return true;
  }
  void addSip() { if (sips[0] < 65535) sips[0]++; }
};

// Capacitive sensing with a foil pad. The two calibration readings (no glass / full glass) set the thresholds:
// "on" past 65 % of the way from empty to glass, "off" below 35 %, so noise near one threshold can't flicker.
// Works whichever way the reading moves (it rises with capacitance on the ESP32-S3).
struct TouchSense {
  float empty = 0, glass = 0;
  bool present = false;

  bool calibrated() const { return glass != empty; }
  float position(float v) const { return calibrated() ? (v - empty) / (glass - empty) : 0; }

  bool update(float v) {
    if (!calibrated()) return present = false;
    float x = position(v);
    if (present) { if (x < 0.35f) present = false; }
    else if (x > 0.65f) present = true;
    // With nothing on the pad and the reading close to "empty", follow slow drift (temperature, humidity)
    // by moving both calibration points together. About a 3 minute time constant at 20 readings a second.
    if (!present && fabsf(x) < 0.2f) { float d = (v - empty) * 0.0008f; empty += d; glass += d; }
    return present;
  }
};

// Is a calibration usable? The gap between the two readings must be well clear of the noise in each.
inline bool calibrationOk(float emptyMean, float emptySd, float glassMean, float glassSd) {
  float gap = fabsf(glassMean - emptyMean);
  return gap > 6.0f * (emptySd + glassSd) && gap > 0.003f * fabsf(emptyMean) && gap >= 20.0f;
}
