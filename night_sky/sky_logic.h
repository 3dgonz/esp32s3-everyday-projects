// Sky maths for night_sky.ino. Plain C++ with no Arduino calls, so the same file
// also builds on a desktop (see host/) where we check it against PyEphem.
//
// - Sun and Moon positions: the low-precision series from the Astronomical Almanac
//   (Sun good to about 0.01 deg, Moon to about 0.3 deg), plenty for "is it dark yet".
// - Go rule: the one the Nightwatch app uses by default (github.com/rsutcliffe/nightwatch):
//   an unbroken run of clear hours inside astronomical darkness, high cloud counted at half.
// - Aurora: a scanner for NOAA's 900 KB OVATION forecast that never holds more than
//   one number in memory.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stddef.h>

namespace sky {

const double DEG = 3.14159265358979323846 / 180.0;
inline double sind(double d) { return sin(d * DEG); }
inline double cosd(double d) { return cos(d * DEG); }
inline double daysJ2000(double unixTime) { return unixTime / 86400.0 - 10957.5; }

// Altitude in degrees of a body at right ascension ra / declination dec (degrees).
inline double altitude(double d, double lat, double lon, double ra, double dec) {
  double lst = 280.46061837 + 360.98564736629 * d + lon;  // local sidereal time
  return asin(sind(lat) * sind(dec) + cosd(lat) * cosd(dec) * cosd(lst - ra)) / DEG;
}

inline double sunLongitude(double d) {
  double g = 357.528 + 0.9856003 * d;
  return 280.460 + 0.9856474 * d + 1.915 * sind(g) + 0.020 * sind(2 * g);
}

// Sun altitude in degrees (no refraction: we only care about twilight angles).
inline double sunAltitude(double unixTime, double lat, double lon) {
  double d = daysJ2000(unixTime), l = sunLongitude(d), e = 23.439 - 0.0000004 * d;
  double ra = atan2(cosd(e) * sind(l), cosd(l)) / DEG, dec = asin(sind(e) * sind(l)) / DEG;
  return altitude(d, lat, lon, ra, dec);
}

struct Moon { double alt; int litPct; };

// Moon altitude as seen from the ground (parallax included) and how much of the disc is lit.
inline Moon moon(double unixTime, double lat, double lon) {
  double d = daysJ2000(unixTime), T = d / 36525.0;
  double l = 218.32 + 481267.881 * T + 6.29 * sind(135.0 + 477198.87 * T) - 1.27 * sind(259.3 - 413335.36 * T)
           + 0.66 * sind(235.7 + 890534.22 * T) + 0.21 * sind(269.9 + 954397.74 * T)
           - 0.19 * sind(357.5 + 35999.05 * T) - 0.11 * sind(186.5 + 966404.03 * T);
  double b = 5.13 * sind(93.3 + 483202.02 * T) + 0.28 * sind(228.2 + 960400.89 * T)
           - 0.28 * sind(318.3 + 6003.15 * T) - 0.17 * sind(217.6 - 407332.21 * T);
  double par = 0.9508 + 0.0518 * cosd(135.0 + 477198.87 * T) + 0.0095 * cosd(259.3 - 413335.36 * T)
             + 0.0078 * cosd(235.7 + 890534.22 * T) + 0.0028 * cosd(269.9 + 954397.74 * T);
  double x = cosd(b) * cosd(l), y = 0.9175 * cosd(b) * sind(l) - 0.3978 * sind(b),
         z = 0.3978 * cosd(b) * sind(l) + 0.9175 * sind(b);
  double alt = altitude(d, lat, lon, atan2(y, x) / DEG, asin(z) / DEG);
  Moon m;
  m.alt = alt - par * cosd(alt);
  m.litPct = (int)lround(50.0 * (1.0 - cosd(b) * cosd(l - sunLongitude(d))));
  return m;
}

// One forecast hour: start time (Unix, UTC) and low / middle / high cloud cover in percent.
struct Hour { uint32_t t; uint8_t low, mid, high; };

// Cloud that counts against the go rule: low and middle in full, thin high cloud at half.
inline int effectiveCloud(const Hour& h) {
  int c = h.low > h.mid ? h.low : h.mid, hi = h.high / 2;
  return c > hi ? c : hi;
}

struct Rule { int minClearHours; int maxCloudPct; double darkSunAlt; };

struct Verdict {
  bool go;              // a long enough clear run inside darkness
  bool moonlit;         // ...but a bright Moon is up for most of it
  int darkHours;        // whole dark hours left tonight (0 = no proper darkness)
  int clearHours;       // longest clear run inside them
  uint32_t darkFrom, darkTo, clearFrom, clearTo;  // Unix times; 0 if none
  int moonPct, moonUpHours;                       // over the clear run
};

// "Tonight" is the first run of dark hours that hasn't finished yet: the night we are in,
// or the coming one. An hour is dark when the Sun is below darkSunAlt at both ends of it.
inline Verdict judge(const Hour* h, int n, uint32_t now, double lat, double lon, const Rule& r) {
  Verdict v = {};
  int a = -1, b = -1;
  for (int i = 0; i < n; i++) {
    bool dark = h[i].t + 3600 > now && sunAltitude(h[i].t, lat, lon) < r.darkSunAlt &&
                sunAltitude(h[i].t + 3600.0, lat, lon) < r.darkSunAlt;
    if (dark && a < 0) a = i;
    if (!dark && a >= 0) { b = i; break; }
  }
  if (a < 0) return v;
  if (b < 0) b = n;
  v.darkHours = b - a; v.darkFrom = h[a].t; v.darkTo = h[b - 1].t + 3600;
  int bestStart = -1, bestLen = 0, runStart = a;
  for (int i = a; i <= b; i++) {
    if (i < b && effectiveCloud(h[i]) <= r.maxCloudPct) continue;
    if (i - runStart > bestLen) { bestLen = i - runStart; bestStart = runStart; }
    runStart = i + 1;
  }
  v.clearHours = bestLen;
  if (bestLen == 0) return v;
  v.clearFrom = h[bestStart].t; v.clearTo = h[bestStart + bestLen - 1].t + 3600;
  v.go = bestLen >= r.minClearHours;
  v.moonPct = moon((v.clearFrom + v.clearTo) / 2.0, lat, lon).litPct;
  for (int i = bestStart; i < bestStart + bestLen; i++)
    if (moon(h[i].t + 1800.0, lat, lon).alt > 0) v.moonUpHours++;
  v.moonlit = v.go && v.moonPct >= 50 && v.moonUpHours * 2 > bestLen;
  return v;
}

// Reads NOAA's ovation_aurora_latest.json a few bytes at a time. The file is a list of
// 65,160 [longitude, latitude, aurora] triples on a 1-degree grid. We keep two numbers:
// the value over the site, and the highest value between the site and `reachDeg` degrees
// towards the pole (a bright aurora can be seen low on the horizon from about 1000 km).
class OvationScanner {
 public:
  OvationScanner(double lat, double lon, int reachDeg = 9, int lonHalfWidth = 3)
      : lat_((int)lround(lat)), lon_((((int)lround(lon)) % 360 + 360) % 360), reach_(reachDeg), half_(lonHalfWidth) {}

  void feed(const char* p, size_t n) {
    static const char key[] = "\"coordinates\"";
    for (size_t i = 0; i < n; i++) {
      char c = p[i];
      if (matched_ < sizeof(key) - 1) { matched_ = c == key[matched_] ? matched_ + 1 : (c == key[0] ? 1 : 0); continue; }
      if (c >= '0' && c <= '9') { num_ = num_ * 10 + (c - '0'); inNum_ = true; }
      else if (c == '-') neg_ = true;
      else if (inNum_) { triple_[count_++] = neg_ ? -num_ : num_; num_ = 0; inNum_ = neg_ = false; if (count_ == 3) point(); }
    }
  }
  int overhead() const { return here_; }       // percent, -1 until the grid point has been seen
  int towardsPole() const { return poleward_; }
  long points() const { return points_; }       // 65160 when the whole file arrived
  bool complete() const { return points_ == 360L * 181; }

 private:
  void point() {
    count_ = 0; points_++;
    int dLon = ((triple_[0] - lon_) % 360 + 540) % 360 - 180, la = triple_[1], v = triple_[2];
    if (dLon < -half_ || dLon > half_) return;
    if (dLon == 0 && la == lat_) here_ = v;
    int towards = lat_ < 0 ? lat_ - la : la - lat_;  // degrees from the site towards its pole
    if (towards >= 0 && towards <= reach_ && v > poleward_) poleward_ = v;
  }
  int lat_, lon_, reach_, half_;
  size_t matched_ = 0;
  long num_ = 0, points_ = 0;
  int triple_[3] = {0, 0, 0}, count_ = 0, here_ = -1, poleward_ = -1;
  bool inNum_ = false, neg_ = false;
};

}  // namespace sky
