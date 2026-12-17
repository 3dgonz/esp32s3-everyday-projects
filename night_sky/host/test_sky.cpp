// Desktop driver for ../sky_logic.h, used by check.py.
//   c++ -std=c++17 -O2 -o test_sky test_sky.cpp
//   test_sky sun LAT LON UNIXTIME                -> sun altitude
//   test_sky moon LAT LON UNIXTIME               -> moon altitude, percent lit
//   test_sky judge LAT LON NOW MINH MAXCLOUD ALT -> verdict; hours on stdin as "t low mid high"
//   test_sky ovation LAT LON CHUNK FILE          -> overhead, towards pole, points
#include "../sky_logic.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
  if (argc < 5) return 2;
  double lat = atof(argv[2]), lon = atof(argv[3]);
  if (!strcmp(argv[1], "sun")) {
    printf("%.4f\n", sky::sunAltitude(atof(argv[4]), lat, lon));
  } else if (!strcmp(argv[1], "moon")) {
    sky::Moon m = sky::moon(atof(argv[4]), lat, lon);
    printf("%.4f %d\n", m.alt, m.litPct);
  } else if (!strcmp(argv[1], "judge") && argc == 8) {
    std::vector<sky::Hour> h;
    unsigned t, a, b, c;
    while (scanf("%u %u %u %u", &t, &a, &b, &c) == 4) h.push_back({t, (uint8_t)a, (uint8_t)b, (uint8_t)c});
    sky::Rule r = {atoi(argv[5]), atoi(argv[6]), atof(argv[7])};
    sky::Verdict v = sky::judge(h.data(), (int)h.size(), (uint32_t)atol(argv[4]), lat, lon, r);
    printf("%d %d %d %d %u %u %u %u %d %d\n", v.go, v.moonlit, v.darkHours, v.clearHours, v.darkFrom, v.darkTo,
           v.clearFrom, v.clearTo, v.moonPct, v.moonUpHours);
  } else if (!strcmp(argv[1], "ovation") && argc == 6) {
    size_t chunk = (size_t)atol(argv[4]);
    FILE* f = fopen(argv[5], "rb");
    if (!f) return 1;
    std::vector<char> buf(chunk);
    sky::OvationScanner s(lat, lon);
    size_t n;
    while ((n = fread(buf.data(), 1, chunk, f)) > 0) s.feed(buf.data(), n);
    fclose(f);
    printf("%d %d %ld\n", s.overhead(), s.towardsPole(), s.points());
  } else return 2;
  return 0;
}
