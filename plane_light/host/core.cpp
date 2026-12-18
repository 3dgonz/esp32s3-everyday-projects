// Runs plane_logic.h, the board's own code, on a computer. Used by check.py and backtest.py.
// Each input line: <file> <lat> <lon> <seconds since download, from> <to> <step> <lead> <minElev>
// Each output line: hex x y alt elev bearing dist in peak peakIn chosen since
#include <fstream>
#include <iostream>
#include <string>
#include "../plane_logic.h"

int main() {
  static planes::Plane p[planes::MAX_PLANES];
  JsonDocument filter; planes::makeFilter(filter);
  std::string file, loaded; double lat, lon; int from, to, step, lead; float minElev;
  JsonDocument doc;
  while (std::cin >> file >> lat >> lon >> from >> to >> step >> lead >> minElev) {
    if (file != loaded) {
      std::ifstream in(file);
      if (deserializeJson(doc, in, DeserializationOption::Filter(filter))) { printf("bad %s\n", file.c_str()); loaded = ""; continue; }
      loaded = file;
    }
    int n = planes::readPlanes(doc, lat, lon, p);
    printf("planes %d\n", n);
    for (int s = from; s <= to; s += step) {
      planes::Pick k = planes::pick(p, n, s, lead, minElev);
      for (int i = 0; i < n; i++) {
        planes::Spot q = planes::spotAt(p[i], s + p[i].age);
        planes::Pass r = planes::predict(p[i], s + p[i].age, lead, minElev);
        if (to > from && r.in < 0) continue;   // when stepping through time, only report planes that set the light off
        printf("%s %.4f %.4f %.4f %.3f %.2f %.4f %d %.3f %d %d %d\n", p[i].hex, q.x, q.y, q.alt, q.elev, q.bearing, q.dist,
               r.in, r.peak, r.peakIn, k.index == i, s);
      }
    }
  }
}
