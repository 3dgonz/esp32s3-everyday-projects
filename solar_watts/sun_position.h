// Sun position from the NOAA solar calculator equations (good to well under 0.1 degree for 1900-2100).
// unixTime is UTC seconds; latitude south is negative, longitude east is positive.
// Gives the apparent zenith (with NOAA's refraction allowance) and the compass azimuth (0 north, 90 east).
#pragma once
#include <math.h>

typedef struct { double zenith, azimuth; } SunPos;

static inline double sp_rad(double d) { return d * M_PI / 180.0; }
static inline double sp_deg(double r) { return r * 180.0 / M_PI; }

static SunPos sunPosition(double unixTime, double lat, double lon) {
  double jc = (unixTime / 86400.0 + 2440587.5 - 2451545.0) / 36525.0;
  double L = fmod(280.46646 + jc * (36000.76983 + jc * 0.0003032), 360.0);
  double M = 357.52911 + jc * (35999.05029 - 0.0001537 * jc);
  double e = 0.016708634 - jc * (0.000042037 + 0.0000001267 * jc);
  double C = sin(sp_rad(M)) * (1.914602 - jc * (0.004817 + 0.000014 * jc)) +
             sin(sp_rad(2 * M)) * (0.019993 - 0.000101 * jc) + sin(sp_rad(3 * M)) * 0.000289;
  double omega = 125.04 - 1934.136 * jc;
  double appLong = L + C - 0.00569 - 0.00478 * sin(sp_rad(omega));
  double obliq = 23.0 + (26.0 + (21.448 - jc * (46.815 + jc * (0.00059 - jc * 0.001813))) / 60.0) / 60.0 +
                 0.00256 * cos(sp_rad(omega));
  double decl = asin(sin(sp_rad(obliq)) * sin(sp_rad(appLong)));
  double y = tan(sp_rad(obliq / 2)); y *= y;
  double eqTime = 4.0 * sp_deg(y * sin(2 * sp_rad(L)) - 2 * e * sin(sp_rad(M)) +
                               4 * e * y * sin(sp_rad(M)) * cos(2 * sp_rad(L)) -
                               0.5 * y * y * sin(4 * sp_rad(L)) - 1.25 * e * e * sin(2 * sp_rad(M)));
  double minutes = fmod(unixTime, 86400.0) / 60.0;
  double tst = fmod(minutes + eqTime + 4.0 * lon, 1440.0);
  if (tst < 0) tst += 1440.0;
  double ha = tst / 4.0 < 0 ? tst / 4.0 + 180.0 : tst / 4.0 - 180.0;
  double phi = sp_rad(lat);
  double cz = sin(phi) * sin(decl) + cos(phi) * cos(decl) * cos(sp_rad(ha));
  cz = cz > 1 ? 1 : cz < -1 ? -1 : cz;
  double zen = sp_deg(acos(cz));
  double elev = 90.0 - zen, r = 0;            // refraction, arc seconds
  if (elev <= 85.0) {
    double te = tan(sp_rad(elev));
    if (elev > 5.0) r = 58.1 / te - 0.07 / (te * te * te) + 0.000086 / pow(te, 5);
    else if (elev > -0.575) r = 1735.0 + elev * (-518.2 + elev * (103.4 + elev * (-12.79 + elev * 0.711)));
    else r = -20.772 / te;
  }
  double ac = (sin(phi) * cos(sp_rad(zen)) - sin(decl)) / (cos(phi) * sin(sp_rad(zen)));
  ac = ac > 1 ? 1 : ac < -1 ? -1 : ac;
  double az = ha > 0 ? fmod(sp_deg(acos(ac)) + 180.0, 360.0) : fmod(540.0 - sp_deg(acos(ac)), 360.0);
  SunPos s;
  s.zenith = zen - r / 3600.0;
  s.azimuth = az;
  return s;
}
