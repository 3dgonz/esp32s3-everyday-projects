// Desktop tests for pad_detect.h with made-up piezo signals.
//   c++ -std=c++17 -O2 -I.. test_detect.cpp -o test_detect && ./test_detect
//
// The signal model is ours, not measured: a damped oscillation from the disc,
// positive half only (series diode), clamped at 16.8 V (16 V Zener + diode),
// through the paper's 1 Mohm / 200 kohm divider, read as a 12-bit count with
// about 3.1 V full scale (ADC_11db). Each analogRead() is assumed to take
// READ_US microseconds; we try several values because we have not timed it
// on the board.
//
// paperScan() below is a port of the paper firmware's loopScanPiezzo(),
// checkHitPiezzo(), checkValidPiezzo() and playPiezzo() (DIY e-HandPan,
// ESP32/src/device.cpp, MIT licence), with the ADC, millis() and micros()
// replaced, so we can check that pad_detect.h with the crosstalk guard off
// gives the same notes as the original.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include "pad_detect.h"

using namespace handpan;

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    checks++;                                    \
    if (!(cond)) {                               \
      failures++;                                \
      printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      printf(__VA_ARGS__);                       \
      printf("\n");                              \
    }                                            \
  } while (0)

struct Strike {
  int pad;
  double t0;    // seconds
  double volts; // open-circuit peak of the disc
  double freq = 350, tau = 0.004;
};

struct Scene {
  std::vector<Strike> strikes;
  double noise = 0.01;  // volts at the ADC pin, rms
  unsigned seed = 1;
};

static double adcVolts(const Scene& sc, int pad, double t, std::mt19937& rng) {
  double v = 0;
  for (auto& s : sc.strikes) {
    if (s.pad != pad || t < s.t0) continue;
    double dt = t - s.t0;
    if (dt > 10 * s.tau) continue;
    v += s.volts * std::exp(-dt / s.tau) * std::sin(2 * M_PI * s.freq * dt);
  }
  if (v < 0) v = 0;            // series diode
  if (v > 16.8) v = 16.8;      // Zener clamp
  double out = v * 200.0 / 1200.0;
  std::normal_distribution<double> n(0, sc.noise);
  out += n(rng);
  return out;
}

static uint16_t toCount(double v) {
  double c = v / 3.1 * 4095.0;
  if (c < 0) c = 0;
  if (c > 4095) c = 4095;
  return (uint16_t)c;
}

struct Out {
  int pad;
  int velocity;
  uint16_t peak;
  double t;
  double latencyUs;
};

// ---- pad_detect.h driven like the sketch's loop() ------------------------------
static std::vector<Out> runOurs(const Scene& sc, int pads, double seconds, double readUs, bool guard,
                                uint32_t* dropped = nullptr, bool paperExact = false) {
  PadDetector d;
  d.begin(pads);
  d.cfg.crosstalkGuard = guard;
  d.cfg.paperExact = paperExact;
  std::mt19937 rng(sc.seed);
  std::vector<Out> out;
  uint32_t now = 0, rUs = (uint32_t)readUs, end = (uint32_t)(seconds * 1e6);
  while (now < end) {
    int p = d.nextPad(now);
    uint16_t v = toCount(adcVolts(sc, p, (now + rUs * 0.5) * 1e-6, rng));
    d.feed(p, v, now);
    Hit h;
    while (d.pop(&h)) out.push_back({h.pad, h.velocity, h.peak, h.sentUs / 1e6, (double)(h.sentUs - h.startUs)});
    now += rUs + 2;  // read time plus a little loop overhead
  }
  if (dropped) *dropped = d.dropped;
  return out;
}

// ---- port of the paper firmware ----------------------------------------------------
namespace paper {
static const int NB = 6;
static const int PIEZZO_NB_SCAN_MAX = 50, PIEZZO_SCAN_DELAI = 250, PIEZZO_VOID = 100;
struct Sound { uint16_t threshold = 400; unsigned long lastPressed = 0; uint16_t lastPiezzoVal = 0; };
static Sound sounds[NB];
static unsigned long tloopScanPiezzoTS;
static uint8_t nbPiezzoHit;
static uint8_t lastPiezzoHit_0, lastPiezzoHit_1;
static unsigned long lastPiezzoHitTS_0, lastPiezzoHitTS_1;
static uint8_t lastPiezzoHitNb_0, lastPiezzoHitNb_1;
static int PIEZZO_LEVEL_MIN = 400, PIEZZO_LEVEL_MAX = 2000, PIEZZO_VOLUME_MIN = 20, DELAY_PIEZZO_MIN = 100;
static unsigned long simUs;
static const Scene* scene;
static std::mt19937* rng;
static double readUs;
static std::vector<Out>* out;
static unsigned long micros_() { return simUs; }
static bool usClock = false;  // true: the 100 ms guard counts in microseconds
static unsigned long guardNow() { return usClock ? simUs : simUs / 1000; }
static unsigned long guardSpan() { return usClock ? 100000UL : (unsigned long)DELAY_PIEZZO_MIN; }
static uint16_t readAnalog(uint8_t ch) {
  uint16_t v = toCount(adcVolts(*scene, ch, (simUs + (unsigned long)readUs * 0.5) * 1e-6, *rng));
  simUs += (unsigned long)readUs;
  return v;
}
static long map_(long x, long a, long b, long c, long d) { return (x - a) * (d - c) / (b - a) + c; }
static bool checkValidPiezzo(uint8_t i, uint16_t val) {
  if (val < sounds[i].threshold) return false;
  if ((guardNow() - sounds[i].lastPressed) < guardSpan()) return false;
  return true;
}
static void playPiezzo(uint8_t* hit, unsigned long* /*ts*/, uint8_t* nb) {
  uint8_t i = *hit;
  sounds[i].lastPressed = guardNow();
  if (sounds[i].lastPiezzoVal < PIEZZO_LEVEL_MIN) sounds[i].lastPiezzoVal = PIEZZO_LEVEL_MIN;
  if (sounds[i].lastPiezzoVal > PIEZZO_LEVEL_MAX) sounds[i].lastPiezzoVal = PIEZZO_LEVEL_MAX;
  int velocity = map_(sounds[i].lastPiezzoVal, PIEZZO_LEVEL_MIN, PIEZZO_LEVEL_MAX, PIEZZO_VOLUME_MIN, 127);
  out->push_back({i, velocity, sounds[i].lastPiezzoVal, simUs / 1e6, 0});
  sounds[i].lastPiezzoVal = 0;
  *hit = PIEZZO_VOID;
  *nb = 0;
  nbPiezzoHit--;
}
static bool checkHitPiezzo(uint8_t* hit, unsigned long* ts, uint8_t* nb) {
  uint8_t i = *hit;
  bool toBePlayed = false;
  if ((i != PIEZZO_VOID) && ((tloopScanPiezzoTS - *ts) >= (unsigned long)PIEZZO_SCAN_DELAI)) {
    uint16_t val = readAnalog(i);
    *ts = tloopScanPiezzoTS;
    if (val < sounds[i].lastPiezzoVal) {
      toBePlayed = true;
    } else {
      sounds[i].lastPiezzoVal = val;
      *nb = *nb + 1;
      if (*nb >= PIEZZO_NB_SCAN_MAX) toBePlayed = true;
    }
    if (toBePlayed) playPiezzo(hit, ts, nb);
    return true;
  }
  return false;
}
static uint8_t i = NB - 1;  // a static local in the original; here so each run starts the same
static void loopScanPiezzo() {
  tloopScanPiezzoTS = micros_();
  if (nbPiezzoHit > 0) {
    if (checkHitPiezzo(&lastPiezzoHit_0, &lastPiezzoHitTS_0, &lastPiezzoHitNb_0)) return;
    if (checkHitPiezzo(&lastPiezzoHit_1, &lastPiezzoHitTS_1, &lastPiezzoHitNb_1)) return;
  }
  i = (i + 1) % NB;
  uint16_t val = readAnalog(i);
  if (!checkValidPiezzo(i, val)) return;
  sounds[i].lastPressed = guardNow();
  if (nbPiezzoHit >= 2) {
    if (lastPiezzoHitTS_0 < lastPiezzoHitTS_1) playPiezzo(&lastPiezzoHit_0, &lastPiezzoHitTS_0, &lastPiezzoHitNb_0);
    else playPiezzo(&lastPiezzoHit_1, &lastPiezzoHitTS_1, &lastPiezzoHitNb_1);
    nbPiezzoHit = 1;
  }
  if (lastPiezzoHit_0 == PIEZZO_VOID) {
    lastPiezzoHit_0 = i; lastPiezzoHitTS_0 = tloopScanPiezzoTS; lastPiezzoHitNb_0 = 1;
  } else {
    lastPiezzoHit_1 = i; lastPiezzoHitTS_1 = tloopScanPiezzoTS; lastPiezzoHitNb_1 = 1;
  }
  nbPiezzoHit++;
}
static std::vector<Out> run(const Scene& sc, double seconds, double rUs, bool us) {
  usClock = us;
  std::vector<Out> o;
  std::mt19937 r(sc.seed);
  for (auto& s : sounds) s = Sound();
  // the paper's lastPressed starts at 0, so nothing counts in the first 100 ms
  nbPiezzoHit = 0;
  i = NB - 1;
  lastPiezzoHit_0 = lastPiezzoHit_1 = PIEZZO_VOID;
  lastPiezzoHitTS_0 = lastPiezzoHitTS_1 = 0;
  simUs = 0; scene = &sc; rng = &r; readUs = rUs; out = &o;
  while (simUs < (unsigned long)(seconds * 1e6)) {
    loopScanPiezzo();
    simUs += 2;
  }
  return o;
}
}  // namespace paper

static void printHits(const char* label, const std::vector<Out>& v) {
  printf("  %s:", label);
  for (auto& o : v) printf(" [pad %d v%d @%.1fms]", o.pad, o.velocity, o.t * 1e3);
  printf("\n");
}

int main() {
  const double readUs[] = {12, 25, 50};

  // velocity map against the paper's integer map()
  {
    DetectConfig c;
    for (int x = 0; x <= 4095; x++) {
      long cl = x < 400 ? 400 : (x > 2000 ? 2000 : x);
      long want = (cl - 400) * (127 - 20) / (2000 - 400) + 20;
      if (velocityFor(x, c) != want) { CHECK(false, "velocity %d: %d vs %ld", x, velocityFor(x, c), want); break; }
    }
    CHECK(velocityFor(0, c) == 20 && velocityFor(4095, c) == 127, "velocity ends");
  }

  for (double ru : readUs) {
    printf("analogRead taken as %.0f us\n", ru);

    // 1. single strikes, soft to hard, one pad at a time, 300 ms apart
    {
      Scene sc;
      double volts[] = {3.0, 5.0, 8.0, 12.0, 20.0, 40.0};
      for (int i = 0; i < 6; i++) sc.strikes.push_back({i, 0.2 + 0.3 * i, volts[i]});
      auto o = runOurs(sc, 6, 2.2, ru, true);
      CHECK(o.size() == 6, "single strikes: %zu hits", o.size());
      for (size_t i = 0; i < o.size() && i < 6; i++) {
        CHECK(o[i].pad == (int)i, "single strike %zu went to pad %d", i, o[i].pad);
        if (i) CHECK(o[i].velocity >= o[i - 1].velocity, "velocity not rising at %zu", i);
        CHECK(o[i].latencyUs < 3000, "slow peak %.0f us", o[i].latencyUs);
      }
      printHits("soft to hard", o);
    }

    // 2. ringing and a rebound inside 100 ms are one note; a second strike at 160 ms is another
    {
      Scene sc;
      sc.strikes.push_back({2, 0.2, 15.0, 350, 0.012});  // long ring
      sc.strikes.push_back({2, 0.23, 6.0});               // rebound 30 ms later
      sc.strikes.push_back({2, 0.36, 10.0});              // real second strike
      auto o = runOurs(sc, 6, 0.6, ru, true);
      CHECK(o.size() == 2, "rebound: %zu hits", o.size());
      printHits("ring + rebound + strike", o);
    }

    // 3. a fast roll across the pads, 50 ms apart
    {
      Scene sc;
      for (int k = 0; k < 24; k++) sc.strikes.push_back({k % 6, 0.15 + 0.05 * k, 9.0});
      auto o = runOurs(sc, 6, 1.6, ru, true);
      CHECK(o.size() == 24, "roll: %zu of 24 hits", o.size());
    }

    // 4. two hands together, similar strength: both notes
    {
      Scene sc;
      sc.strikes.push_back({0, 0.2, 10.0});
      sc.strikes.push_back({3, 0.2005, 7.0});
      auto o = runOurs(sc, 6, 0.5, ru, true);
      CHECK(o.size() == 2, "two hands: %zu hits", o.size());
    }

    // 5. a hard strike leaking into the next pad at 15 %: guard drops it, without guard it plays
    {
      Scene sc;
      sc.strikes.push_back({1, 0.2, 40.0});
      sc.strikes.push_back({2, 0.2002, 6.0});
      uint32_t dropped = 0;
      auto on = runOurs(sc, 6, 0.5, ru, true, &dropped);
      auto off = runOurs(sc, 6, 0.5, ru, false);
      CHECK(on.size() == 1 && on[0].pad == 1, "crosstalk guard on: %zu hits", on.size());
      CHECK(dropped == 1, "crosstalk dropped %u", dropped);
      CHECK(off.size() == 2, "crosstalk guard off: %zu hits", off.size());
      printHits("hard hit + 15% leak, guard on ", on);
      printHits("hard hit + 15% leak, guard off", off);
    }

    // 6. three pads at once: all three play (the paper sends the oldest early)
    {
      Scene sc;
      for (int i = 0; i < 3; i++) sc.strikes.push_back({i * 2, 0.2 + 0.0003 * i, 10.0});
      auto o = runOurs(sc, 6, 0.5, ru, true);
      CHECK(o.size() == 3, "three at once: %zu hits", o.size());
      // the one sent early only has its first reading, so it can come out softer,
      // but never at the floor the paper's code gives it
      for (auto& h : o) CHECK(h.velocity > 20, "three at once: pad %d came out at velocity %d", h.pad, h.velocity);
      printHits("three pads at once", o);
    }

    // 7. table knocks and noise under the threshold: nothing
    {
      Scene sc;
      sc.noise = 0.03;
      for (int i = 0; i < 6; i++) sc.strikes.push_back({i, 0.1 + 0.1 * i, 1.2});
      auto o = runOurs(sc, 6, 1.0, ru, true);
      CHECK(o.empty(), "quiet knocks: %zu hits", o.size());
    }

    // 8. same notes as the paper's own code, guard off, on random playing.
    //    The original times its 100 ms guard with millis(), so a pad can
    //    re-arm up to 1 ms sooner than ours; we compare with both clocks.
    for (int us = 0; us < 2; us++) {
      int same = 0, total = 0, scenes = 200;
      long notes = 0;
      for (int s = 0; s < scenes; s++) {
        Scene sc;
        sc.seed = 100 + s;
        std::mt19937 r(sc.seed * 7);
        std::uniform_real_distribution<double> gap(0.03, 0.25), vol(2.5, 45), fr(250, 600), ta(0.002, 0.01);
        std::uniform_int_distribution<int> pad(0, 5);
        double t = 0.15;
        for (int k = 0; k < 30; k++) {
          sc.strikes.push_back({pad(r), t, vol(r), fr(r), ta(r)});
          t += gap(r);
        }
        auto a = runOurs(sc, 6, t + 0.2, ru, false, nullptr, true);
        auto b = paper::run(sc, t + 0.2, ru, us);
        total++;
        notes += b.size();
        bool eq = a.size() == b.size();
        for (size_t i = 0; eq && i < a.size(); i++) eq = a[i].pad == b[i].pad && a[i].velocity == b[i].velocity;
        if (eq) same++;
        else if (getenv("DIFF")) {
          size_t k = 0;
          while (k < a.size() && k < b.size() && a[k].pad == b[k].pad && a[k].velocity == b[k].velocity) k++;
          printf("  scene %d first difference at note %zu:", s, k);
          if (k < a.size()) printf(" ours pad %d v%d @%.2fms;", a[k].pad, a[k].velocity, a[k].t * 1e3);
          if (k < b.size()) printf(" paper pad %d v%d @%.2fms", b[k].pad, b[k].velocity, b[k].t * 1e3);
          printf("\n");
        }
      }
      printf("  paper's code with its guard in %s: identical notes and velocities in %d of %d sessions (%ld notes)\n",
             us ? "microseconds" : "milliseconds (as published)", same, total, notes);
      if (us) CHECK(same == total, "paper equivalence %d/%d", same, total);
    }
  }

  printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
