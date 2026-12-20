// Tide maths with no Arduino in it, so host/ can test the same code on a computer.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>

struct Turn { int64_t t; float h; };              // one high or low water: UTC seconds, metres
struct Window { int64_t from, to; };
struct Rule { bool above; float level; };         // "good when the tide is above 2.2 m"

inline struct tm localParts(int64_t t) { time_t x = t; struct tm l; localtime_r(&x, &l); return l; }

// LINZ prints New Zealand clock time, daylight saving included. At the end of daylight saving the hour
// from 2 to 3 am happens twice, so there we keep the reading that best follows the previous turn.
inline int64_t clockToUtc(int y, int mo, int d, int hh, int mm, int64_t previous) {
  int64_t best = -1;
  for (int dst = 0; dst < 2; dst++) {
    struct tm l = {};
    l.tm_year = y - 1900; l.tm_mon = mo - 1; l.tm_mday = d; l.tm_hour = hh; l.tm_min = mm; l.tm_isdst = dst;
    int64_t t = mktime(&l);
    struct tm back = localParts(t);
    if (back.tm_hour != hh || back.tm_min != mm || back.tm_mday != d) continue;
    const double USUAL = 6.2 * 3600;
    if (best < 0 || (previous && fabs(t - previous - USUAL) < fabs(best - previous - USUAL))) best = t;
  }
  return best;
}

// One row of a LINZ table: day,weekday,month,year, then up to four time,height pairs.
// Header rows give 0. Returns how many turns were added.
inline int parseRow(const char* row, std::vector<Turn>& out) {
  int d, mo, y, used = 0, added = 0;
  if (sscanf(row, "%d,%*[^,],%d,%d%n", &d, &mo, &y, &used) < 3 || y < 2000 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
  const char* p = row + used;
  int hh, mm; float h;
  while (sscanf(p, ",%d:%d,%f%n", &hh, &mm, &h, &used) == 3) {
    int64_t t = clockToUtc(y, mo, d, hh, mm, out.empty() ? 0 : out.back().t);
    if (t > 0 && (out.empty() || t > out.back().t)) { out.push_back({t, h}); added++; }
    p += used;
  }
  return added;
}

// The last turn at or before t, or -1 if the table doesn't cover t.
inline int segmentAt(const std::vector<Turn>& v, int64_t t) {
  if (v.size() < 2 || t < v.front().t || t >= v.back().t) return -1;
  int lo = 0, hi = v.size() - 1;
  while (hi - lo > 1) { int mid = (lo + hi) / 2; (v[mid].t <= t ? lo : hi) = mid; }
  return lo;
}

// The nautical almanac's method: half a cosine wave between one turn of the tide and the next.
inline float heightAt(const std::vector<Turn>& v, int64_t t) {
  int i = segmentAt(v, t);
  if (i < 0) return NAN;
  float part = float(t - v[i].t) / float(v[i + 1].t - v[i].t);
  return v[i].h + (v[i + 1].h - v[i].h) * (1 - cosf(float(M_PI) * part)) / 2;
}

inline bool isGood(const Rule& r, float h) { return r.above ? h >= r.level : h <= r.level; }

// When the tide passes `level` between turns a and b. Only call it if it does.
inline int64_t crossing(const Turn& a, const Turn& b, float level) {
  float c = 1 - 2 * (level - a.h) / (b.h - a.h);
  return a.t + llroundf(acosf(fmaxf(-1, fminf(1, c))) / float(M_PI) * float(b.t - a.t));
}

// Every spell when the rule holds. Starts four turns early, so a spell already under way gets its true start.
inline std::vector<Window> goodTides(const std::vector<Turn>& v, const Rule& r, int64_t from, int64_t to) {
  std::vector<Window> out;
  int i = segmentAt(v, from);
  if (i < 0) return out;
  i = i > 4 ? i - 4 : 0;
  bool good = isGood(r, v[i].h);
  int64_t since = v[i].t;
  for (; i + 1 < (int)v.size() && v[i].t < to; i++) {
    bool next = isGood(r, v[i + 1].h);
    if (next == good) continue;
    int64_t t = crossing(v[i], v[i + 1], r.level);
    if (good) out.push_back({since, t});
    good = next; since = t;
  }
  if (good) out.push_back({since, v[i].t});
  return out;
}

// The same, cut to the hours you're up, from now on, for `days` days. Scraps under 20 minutes are dropped.
inline std::vector<Window> goodTimes(const std::vector<Turn>& v, const Rule& r, int64_t now, int days, int fromHour, int toHour) {
  std::vector<Window> out, all = goodTides(v, r, now, now + (days + 1) * 86400LL);
  for (int d = 0; d < days; d++) {
    struct tm l = localParts(now);
    l.tm_mday += d; l.tm_min = l.tm_sec = 0; l.tm_isdst = -1;
    struct tm a = l, b = l;
    a.tm_hour = fromHour; b.tm_hour = toHour;
    int64_t open = mktime(&a), shut = mktime(&b);
    for (const Window& w : all) {
      int64_t from = w.from > open ? w.from : open, to = w.to < shut ? w.to : shut;
      if (to - from >= 20 * 60 && to > now) out.push_back({from, to});
    }
  }
  return out;
}

enum State { NO_TABLE, GOOD, ENDING, SOON, WAIT };

inline State stateNow(const std::vector<Window>& w, int64_t now, bool covered) {
  if (!covered) return NO_TABLE;
  if (w.empty()) return WAIT;
  if (w[0].from <= now) return w[0].to - now > 30 * 60 ? GOOD : ENDING;
  return w[0].from - now <= 2 * 3600 ? SOON : WAIT;
}
