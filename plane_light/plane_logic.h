// Where each plane is, where it will be, and whether it will pass high in your sky.
// Plain C++ plus ArduinoJson, so host/ can run the same code on a computer.
#pragma once
#include <ArduinoJson.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

namespace planes {

const double RAD = M_PI / 180.0;
const int MAX_PLANES = 80;

struct Plane {
  char hex[8], call[10], type[6];
  float x, y, alt;      // km east of you, km north of you, km up, when the position was measured
  float vx, vy, climb;  // km per second
  float age;            // how old the position already was when we fetched it, seconds
};
struct Spot { float x, y, alt, elev, bearing, dist; };   // elev and bearing in degrees, dist along the ground in km
struct Pass { int in; float peak; int peakIn; };         // in = seconds until it's high enough; 0 = now, -1 = it won't be

// Flat-earth offset from home. Good to a few tens of metres at the distances that matter here.
inline void offsetKm(double lat0, double lon0, double lat, double lon, float& x, float& y) {
  double dLon = fmod(lon - lon0 + 540.0, 360.0) - 180.0;   // still right across the 180 degree line
  x = dLon * 111.320 * cos((lat + lat0) / 2 * RAD);
  y = (lat - lat0) * 111.133;
}

// Dead reckoning: carry on at the same speed, direction and climb rate for t seconds after the measurement.
inline Spot spotAt(const Plane& p, float t) {
  Spot s;
  s.x = p.x + p.vx * t; s.y = p.y + p.vy * t; s.alt = fmaxf(0, p.alt + p.climb * t);
  s.dist = hypotf(s.x, s.y);
  s.elev = atan2f(s.alt, s.dist) / RAD;
  s.bearing = fmodf(atan2f(s.x, s.y) / RAD + 360, 360);
  return s;
}

// Step through the next `lead` seconds and see when the plane first climbs past minElev degrees above the horizon.
inline Pass predict(const Plane& p, float since, int lead, float minElev) {
  Pass r = {-1, 0, 0};
  for (int i = 0; i <= lead; i++) {
    float e = spotAt(p, since + i).elev;
    if (e >= minElev && r.in < 0) r.in = i;
    if (e > r.peak) { r.peak = e; r.peakIn = i; }
  }
  return r;
}

inline const char* compass(float bearing) {
  static const char* names[] = {"north", "north-east", "east", "south-east", "south", "south-west", "west", "north-west"};
  return names[(int)(bearing / 45 + 0.5f) % 8];
}

inline void copyTrimmed(char* out, size_t size, const char* in) {
  size_t n = in ? strnlen(in, size - 1) : 0;
  while (n && in[n - 1] == ' ') n--;
  memcpy(out, in ? in : "", n); out[n] = 0;
}

// Only these fields are kept; the parser throws the rest away as it reads.
inline void makeFilter(JsonDocument& f) {
  for (const char* k : {"hex", "flight", "t", "lat", "lon", "alt_geom", "alt_baro", "gs", "track", "geom_rate", "baro_rate", "seen_pos"})
    f["ac"][0][k] = true;
}

// Turn one reply into Plane records. Returns how many planes are in the air, or -1 if this isn't an aircraft list.
inline int readPlanes(JsonDocument& doc, double lat0, double lon0, Plane* out) {
  if (!doc["ac"].is<JsonArray>()) return -1;
  int n = 0;
  for (JsonObject a : doc["ac"].as<JsonArray>()) {
    if (!a["lat"].is<float>() || !a["lon"].is<float>()) continue;
    if (!a["alt_baro"].is<float>() && !a["alt_geom"].is<float>()) continue;      // "ground", or no height at all
    if (strcmp(a["alt_baro"] | "", "ground") == 0) continue;
    Plane p = {};
    p.age = a["seen_pos"] | 0.0f;
    if (p.age > 30) continue;
    offsetKm(lat0, lon0, a["lat"], a["lon"], p.x, p.y);
    p.alt = (a["alt_geom"].is<float>() ? a["alt_geom"].as<float>() : a["alt_baro"].as<float>()) * 0.0003048f;
    p.climb = (a["geom_rate"].is<float>() ? a["geom_rate"].as<float>() : (a["baro_rate"] | 0.0f)) * 0.0003048f / 60;
    float v = (a["gs"] | 0.0f) * 1.852f / 3600, dir = (a["track"] | 0.0f) * RAD;
    p.vx = v * sinf(dir); p.vy = v * cosf(dir);
    copyTrimmed(p.hex, sizeof p.hex, a["hex"] | "");
    copyTrimmed(p.call, sizeof p.call, a["flight"] | "");
    copyTrimmed(p.type, sizeof p.type, a["t"] | "");
    if (n < MAX_PLANES) { out[n++] = p; continue; }
    int far = 0;                                                                  // list full: keep the nearest ones
    for (int i = 1; i < n; i++) if (hypotf(out[i].x, out[i].y) > hypotf(out[far].x, out[far].y)) far = i;
    if (hypotf(p.x, p.y) < hypotf(out[far].x, out[far].y)) out[far] = p;
  }
  return n;
}

// The one plane worth telling you about: the highest one that's up there now, or else the next one due.
struct Pick { int index; Pass pass; };
inline Pick pick(const Plane* p, int n, float sinceFetch, int lead, float minElev) {
  Pick best = {-1, {-1, 0, 0}};
  float bestNow = 0;
  for (int i = 0; i < n; i++) {
    Pass r = predict(p[i], sinceFetch + p[i].age, lead, minElev);
    if (r.in < 0) continue;
    float now = r.in == 0 ? spotAt(p[i], sinceFetch + p[i].age).elev : 0;
    bool better = best.index < 0 || (r.in == 0 ? best.pass.in > 0 || now > bestNow : best.pass.in > 0 && r.in < best.pass.in);
    if (better) { best = {i, r}; bestNow = now; }
  }
  return best;
}

}  // namespace planes
