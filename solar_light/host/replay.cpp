// Runs solar_logic.h over a year of past forecasts and what the satellite then saw.
// usage: replay data.csv shade(none|morning|afternoon) [green_share] [worth_waiting] [days_taught]
//    csv: unix_start,seen,forecast_day1,forecast_day2 (-1 = missing)
#include "../solar_logic.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <vector>
struct Row { long t; float seen, f1, f2; };
static std::vector<Row> rows;
static std::map<long, int> at;
static long localMidnight(long t, int addDays) {
  time_t x = t; tm l = *localtime(&x);
  l.tm_hour = l.tm_min = l.tm_sec = 0; l.tm_mday += addDays; l.tm_isdst = -1;
  return mktime(&l);
}
int main(int argc, char** argv) {
  setenv("TZ", "NZST-12NZDT,M9.5.0,M4.1.0/3", 1); tzset();
  const char* shade = argc > 2 ? argv[2] : "none";
  Rules rules = HOUSE;
  if (argc > 3) rules.nearEnough = atof(argv[3]);
  int teach = argc > 5 ? atoi(argv[5]) : 0;                      // 0: everything seen so far
  if (argc > 4) rules.worthWaiting = atof(argv[4]);
  FILE* f = fopen(argv[1], "r"); Row r;
  while (fscanf(f, "%ld,%f,%f,%f", &r.t, &r.seen, &r.f1, &r.f2) == 4) {
    int h = (r.t / 3600) % 24;                                  // UTC hour: 0 is midday NZST
    bool morning = h >= 12, after2 = h >= 2 && h < 12;
    if (r.seen >= 0 && ((!strcmp(shade, "morning") && morning) || (!strcmp(shade, "afternoon") && after2))) r.seen *= 0.2f;
    at[r.t] = rows.size(); rows.push_back(r);
  }
  // Teach the roof hour by hour, keeping a copy from each local 7 am
  Roof roof; std::map<long, Roof> morningRoof;
  double eRaw = 0, eLearn = 0; int nErr = 0; long first = rows[0].t;
  for (auto& x : rows) {
    time_t tt = x.t; if (localtime(&tt)->tm_hour == 7) morningRoof[localMidnight(x.t, 0)] = roof;
    int h = (x.t / 3600) % 24;
    if (x.seen < 0 || x.f1 < 0) continue;
    if (x.t > first + 14 * 86400L && x.f1 > 0) {
      float sg = 0, ss = 0; for (int i = 0; i < 24; i++) sg += roof.got[i], ss += roof.said[i];
      float g = (roof.got[h] + Roof::TRUST * sg / ss) / (roof.said[h] + Roof::TRUST);
      eRaw += fabs(x.f1 - x.seen); eLearn += fabs(x.f1 * g - x.seen); nErr++;
    }
    roof.learn(h, x.f1 / 1000, x.seen / 1000);
  }
  struct Score { double got = 0; int n = 0, poor = 0; void add(double s) { got += s; n++; poor += s < 0.5; } };
  Score fixed[24], light, taught, planned; long greenQuarters = 0, greenDays = 0; int blue = 0, days = 0;
  for (auto& kv : morningRoof) {
    long m0 = kv.first, m1 = localMidnight(m0 + 43200, 1), m2 = localMidnight(m0 + 43200, 2);
    if (m0 < first + 14 * 86400L) continue;                      // two weeks to learn the roof
    Roof known = kv.second;
    if (teach) {
      known = Roof();
      for (long t = m0 + 7 * 3600 - teach * 86400L; t < m0 + 7 * 3600; t += 3600) {
        auto it = at.find(t); if (it == at.end()) continue;
        const Row& x = rows[it->second]; if (x.seen >= 0 && x.f1 >= 0) known.learn((t / 3600) % 24, x.f1 / 1000, x.seen / 1000);
      }
    }
    long start = m0; int n = (m2 - m0) / 3600; bool bad = false;
    std::vector<float> truth(n), fc(n), fl(n);
    for (int i = 0; i < n; i++) {
      auto it = at.find(start + i * 3600L); if (it == at.end()) { bad = true; break; }
      const Row& x = rows[it->second]; float p = i < (m1 - m0) / 3600 ? x.f1 : x.f2;
      if (x.seen < 0 || p < 0) { bad = true; break; }
      truth[i] = x.seen; fc[i] = p; fl[i] = p * known.factor((x.t / 3600) % 24);
    }
    if (bad) continue;
    double best = 0;
    for (long t = m0; t + 7200 <= m2; t += 900) best = fmax(best, sunDuring(truth.data(), n, start, t, 120));
    if (best < 60) continue;
    days++;
    for (int h = 8; h < 18; h++) fixed[h].add(sunDuring(truth.data(), n, start, m0 + h * 3600, 120) / best);
    Plan seven = makePlan(fl.data(), n, start, m0 + 7 * 3600, m1, m2, rules);   // delay-start set once, at 7 am
    for (long t = m0; t < m1; t += 900) {
      Plan p = makePlan(fl.data(), n, start, t, m1, m2, rules);
      if (p.verdict == GO) greenQuarters++;
    }
    if (seven.verdict != TOMORROW) greenDays++;
    long when = seven.verdict == TOMORROW ? seven.bestTomorrow : seven.bestToday;
    planned.add(when ? sunDuring(truth.data(), n, start, when, 120) / best : 0);
    for (int k = 0; k < 2; k++) {
      const float* sun = k ? fl.data() : fc.data();
      // Someone with a full dishwasher glances at the light every 15 minutes from 7 am.
      bool waited = false; long run = 0;
      for (long t = m0 + 7 * 3600; t < m2 - 5 * 3600 && !run; t += 900) {
        if (t >= m1 && t < m1 + 7 * 3600) continue;
        Plan p;
        if (t < m1) p = makePlan(sun, n, start, t, m1, m2, rules);
        else {                                                     // day two: don't put it off again
          Rules rr = rules; rr.worthWaiting = 1e9; p = makePlan(sun, n, start, t, m2, m2, rr);
        }
        if (t == m0 + 7 * 3600 && p.verdict == TOMORROW) { waited = true; if (k) blue++; }
        if (waited && t < m1) continue;
        if (p.verdict == GO) run = t;
      }
      (k ? taught : light).add(run ? sunDuring(truth.data(), n, start, run, 120) / best : 0);
    }
  }
  int b = 12; for (int h = 8; h < 18; h++) if (fixed[h].got > fixed[b].got) b = h;
  auto pc = [](const Score& s) { return 100 * s.got / s.n; };
  auto po = [](const Score& s) { return 100.0 * s.poor / s.n; };
  printf("%d %.1f noon %.1f %.1f best-timer@%d %.1f %.1f untaught %.1f %.1f first-green %.1f %.1f planned %.1f %.1f mae %.1f %.1f %d green-hours %.1f\n", days, 100.0 * blue / days,
         pc(fixed[12]), po(fixed[12]), b, pc(fixed[b]), po(fixed[b]), pc(light), po(light), pc(taught), po(taught), pc(planned), po(planned), eRaw / nErr, eLearn / nErr, nErr, greenQuarters / 4.0 / greenDays);
}
