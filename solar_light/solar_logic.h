// The thinking part of solar_light, with no Arduino code in it, so the same file runs on a computer.
// All times are Unix seconds (UTC). sun[i] is the average sunshine in the hour that begins at start + i * 3600.
#pragma once
#include <math.h>
#include <stdint.h>

#ifndef ROOF_KEEP
#define ROOF_KEEP 0.98f     // each day, old lessons fade to 98%: half gone in about five weeks
#define ROOF_TRUST 0.15f    // how much evidence an hour needs before we believe it
#endif

enum Verdict { NO_DATA, GO, LATER, TOMORROW, DULL };

// ---------- What your roof does to the forecast, learned one hour at a time ----------
// For each hour of the day: how much the panel really got, against what the forecast said.
// UTC hours, so daylight saving doesn't shift the lessons.
struct Roof {
  float got[24] = {0}, said[24] = {0};    // running sums of panel x forecast, and forecast x forecast
  static constexpr float KEEP = ROOF_KEEP, TRUST = ROOF_TRUST;

  // forecast in kW/m2, panel 0..1 (any scale, as long as it doesn't change)
  void learn(int utcHour, float forecast, float panel) {
    if (forecast < 0.03f) return;         // night, or near enough
    got[utcHour]  = got[utcHour]  * KEEP + panel * forecast;
    said[utcHour] = said[utcHour] * KEEP + forecast * forecast;
  }
  // 1 = like the best hours of your roof, 0.2 = mostly shaded. Hours it hasn't seen count as 1.
  float factor(int utcHour) const {
    float best = 0;
    for (int h = 0; h < 24; h++) if (said[h] > TRUST) best = fmaxf(best, got[h] / said[h]);
    if (best <= 0) return 1;
    return (got[utcHour] + TRUST * best) / (said[utcHour] + TRUST) / best;
  }
};

// ---------- Today or tomorrow, and which hours ----------
struct Plan {
  Verdict verdict = NO_DATA;
  long bestToday = 0, bestTomorrow = 0;   // when to start; 0 = no useful sun left
  float nowSun = 0, todaySun = 0, tomorrowSun = 0;  // average over the run, in W/m2
};

struct Rules {
  int runMinutes;       // how long the job takes
  float nearEnough;     // green when starting now gets at least this share of today's best
  float worthWaiting;   // blue when tomorrow's best is this many times today's
  float tooDark;        // W/m2. Below this there's nothing worth catching
};
const Rules HOUSE = {120, 0.95f, 1.25f, 60};

// Average sunshine from t for the length of the job. Returns 0 when it runs off the end of the forecast.
inline float sunDuring(const float* sun, int n, long start, long t, int minutes) {
  float sum = 0;
  long end = t + minutes * 60L;
  if (t < start || end > start + n * 3600L) return 0;
  for (long at = t; at < end; ) {
    long hour = (at - start) / 3600, next = start + (hour + 1) * 3600;
    if (next > end) next = end;
    sum += sun[hour] * (next - at);
    at = next;
  }
  return sum / (minutes * 60L);
}

// midnight = the next local midnight, dayAfter = the one after that
inline Plan makePlan(const float* sun, int n, long start, long now, long midnight, long dayAfter, const Rules& r) {
  Plan p;
  if (now < start || dayAfter > start + n * 3600L) return p;
  p.nowSun = sunDuring(sun, n, start, now, r.runMinutes);
  const long STEP = 900;                  // look at every quarter hour
  for (long t = now; t < dayAfter; t = (t / STEP + 1) * STEP) {
    float s = sunDuring(sun, n, start, t, r.runMinutes);
    if (t < midnight) { if (s > p.todaySun) { p.todaySun = s; p.bestToday = t; } }
    else if (s > p.tomorrowSun) { p.tomorrowSun = s; p.bestTomorrow = t; }
  }
  if (p.todaySun < r.tooDark) p.bestToday = 0;
  if (p.tomorrowSun < r.tooDark) p.bestTomorrow = 0;
  if (!p.bestToday && !p.bestTomorrow)                                     p.verdict = DULL;
  else if (p.bestTomorrow && p.tomorrowSun > r.worthWaiting * p.todaySun)  p.verdict = TOMORROW;
  else if (p.nowSun >= r.nearEnough * p.todaySun)                          p.verdict = GO;
  else                                                                     p.verdict = LATER;
  return p;
}
