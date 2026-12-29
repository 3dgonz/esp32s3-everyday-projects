// pad_detect.h - strike detection for piezo pads, no Arduino code in here
// so the same file runs on the board and in host/test_detect.cpp.
//
// The method follows the ESP32 firmware of DIY e-HandPan (Collin, Fourer and
// Genotelle, HardwareX 29, 2027, e00871; firmware MIT, Zenodo 21903068):
//   1. read the pads in turn; a reading at or above the pad's threshold starts
//      a hit, unless that pad fired less than bounceMs ago;
//   2. follow that pad every followUs, keeping the largest reading, until a
//      reading comes in lower than the last one (the peak has passed) or
//      maxFollow readings have been taken (the triggering reading counts as
//      the first of those, but not towards the peak, as in the paper's code);
//   3. velocity = map(clamp(peak, levelMin, levelMax), levelMin, levelMax,
//      velMin, 127), Arduino-style integer map;
//   4. at most two pads are followed at once; a third hit sends the older one
//      straight away (see paperExact below for one small change of ours).
// Defaults are the paper firmware's (config.h): threshold 400, levels 400..2000,
// velocity 20..127, 250 us follow step, 50 follow readings, 100 ms bounce guard.
//
// The crosstalk guard is ours, not the paper's: a hit whose peak is under
// 1/crosstalkRatio of another pad whose hit started within crosstalkUs of it
// is treated as a knock-on from that pad and dropped.
#pragma once
#include <stdint.h>

namespace handpan {

static const int MAX_PADS = 8;
static const int MAX_TRACK = 2;

struct DetectConfig {
  uint16_t levelMin = 400;
  uint16_t levelMax = 2000;
  uint8_t velMin = 20;
  uint32_t followUs = 250;
  uint8_t maxFollow = 50;
  uint32_t bounceUs = 100000;
  bool crosstalkGuard = true;
  uint8_t crosstalkRatio = 3;
  uint32_t crosstalkUs = 20000;
  // false (default): a hit sent early because a third pad came in keeps its
  // triggering reading as the peak. The paper's code sends it with peak 0,
  // i.e. the softest velocity; true copies that, for comparing with it.
  bool paperExact = false;
};

struct Hit {
  uint8_t pad;
  uint16_t peak;
  uint8_t velocity;
  uint32_t startUs;  // first reading over the threshold
  uint32_t sentUs;   // when the peak was confirmed
};

inline uint8_t velocityFor(uint16_t peak, const DetectConfig& c) {
  long v = peak;
  if (v < c.levelMin) v = c.levelMin;
  if (v > c.levelMax) v = c.levelMax;
  if (c.levelMax <= c.levelMin) return 127;
  long out = (v - c.levelMin) * (127L - c.velMin) / (c.levelMax - c.levelMin) + c.velMin;
  return (uint8_t)out;
}

class PadDetector {
 public:
  DetectConfig cfg;
  uint16_t threshold[MAX_PADS];
  uint32_t dropped = 0;  // hits the crosstalk guard threw away

  void begin(int padCount) {
    n_ = padCount > MAX_PADS ? MAX_PADS : padCount;
    for (int i = 0; i < MAX_PADS; i++) {
      threshold[i] = 400;
      lastFired_[i] = 0;
      everFired_[i] = false;
      lastPeak_[i] = 0;
      lastStart_[i] = 0;
    }
    for (int s = 0; s < MAX_TRACK; s++) slot_[s].active = false;
    rr_ = n_ - 1;
    pendingCount_ = 0;
    heldCount_ = 0;
  }

  // Which pad to read now: a followed pad whose next reading is due,
  // otherwise the next pad in turn.
  int nextPad(uint32_t nowUs) {
    for (int s = 0; s < MAX_TRACK; s++) {
      if (slot_[s].active && (uint32_t)(nowUs - slot_[s].lastUs) >= cfg.followUs) {
        due_ = s;
        return slot_[s].pad;
      }
    }
    due_ = -1;
    rr_ = (rr_ + 1) % n_;
    return rr_;
  }

  // Give the reading taken for the pad nextPad() returned. Finished hits are
  // queued; take them with pop().
  void feed(int pad, uint16_t value, uint32_t nowUs) {
    if (due_ >= 0 && slot_[due_].active && slot_[due_].pad == pad) {
      Slot& s = slot_[due_];
      s.lastUs = nowUs;
      if (value < s.peak) {
        finish(due_, nowUs);
      } else {
        s.peak = value;
        if (++s.count >= cfg.maxFollow) finish(due_, nowUs);
      }
      due_ = -1;
      return;
    }
    due_ = -1;
    if (pad < 0 || pad >= n_) return;
    if (value < threshold[pad]) return;
    if (isTracked(pad)) return;
    if (everFired_[pad] && (uint32_t)(nowUs - lastFired_[pad]) < cfg.bounceUs) return;

    int free = -1;
    for (int s = 0; s < MAX_TRACK; s++)
      if (!slot_[s].active) { free = s; break; }
    if (free < 0) {  // both busy: send the older one now, as the paper does
      free = (int32_t)(slot_[0].lastUs - slot_[1].lastUs) < 0 ? 0 : 1;
      if (!cfg.paperExact && slot_[free].peak < slot_[free].trigger) slot_[free].peak = slot_[free].trigger;
      finish(free, nowUs);
    }
    Slot& s = slot_[free];
    s.active = true;
    s.pad = (uint8_t)pad;
    s.peak = 0;   // as in the paper: the triggering reading isn't part of the peak
    s.trigger = value;
    s.count = 1;
    s.startUs = nowUs;
    s.lastUs = nowUs;
  }

  bool pop(Hit* out) {
    if (pendingCount_ == 0) return false;
    *out = pending_[0];
    for (int i = 1; i < pendingCount_; i++) pending_[i - 1] = pending_[i];
    pendingCount_--;
    return true;
  }

  bool busy() const { return slot_[0].active || slot_[1].active; }

 private:
  struct Slot {
    bool active;
    uint8_t pad;
    uint16_t peak, trigger;
    uint8_t count;
    uint32_t startUs, lastUs;
  };
  Slot slot_[MAX_TRACK];
  int n_ = 0, rr_ = 0, due_ = -1;
  uint32_t lastFired_[MAX_PADS];
  bool everFired_[MAX_PADS];
  uint16_t lastPeak_[MAX_PADS];
  uint32_t lastStart_[MAX_PADS];
  Hit pending_[8];
  int pendingCount_ = 0;
  Hit held_[MAX_TRACK + 1];
  int heldCount_ = 0;

  bool isTracked(int pad) const {
    for (int s = 0; s < MAX_TRACK; s++)
      if (slot_[s].active && slot_[s].pad == pad) return true;
    return false;
  }

  static uint32_t gapUs(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0 ? a - b : b - a; }

  // A hit that overlaps another pad still being followed waits until that
  // pad's peak is known, so the guard compares whole peaks.
  bool overlapsActive(const Hit& h) const {
    if (!cfg.crosstalkGuard) return false;
    for (int s = 0; s < MAX_TRACK; s++)
      if (slot_[s].active && slot_[s].pad != h.pad && gapUs(h.startUs, slot_[s].startUs) < cfg.crosstalkUs)
        return true;
    return false;
  }

  // Knock-on: another hit that started within crosstalkUs is at least
  // crosstalkRatio times louder. `group` holds the hits being decided now.
  bool isKnockOn(const Hit& h, const Hit* group, int groupCount) const {
    if (!cfg.crosstalkGuard || cfg.crosstalkRatio < 2) return false;
    uint32_t limit = (uint32_t)h.peak * cfg.crosstalkRatio;
    for (int p = 0; p < n_; p++)
      if (p != h.pad && lastPeak_[p] && gapUs(h.startUs, lastStart_[p]) < cfg.crosstalkUs && lastPeak_[p] >= limit)
        return true;
    for (int i = 0; i < groupCount; i++)
      if (group[i].pad != h.pad && gapUs(h.startUs, group[i].startUs) < cfg.crosstalkUs && group[i].peak >= limit)
        return true;
    return false;
  }

  void finish(int si, uint32_t nowUs) {
    Slot& s = slot_[si];
    s.active = false;
    lastFired_[s.pad] = nowUs;
    everFired_[s.pad] = true;
    Hit h;
    h.pad = s.pad;
    h.peak = s.peak;
    h.velocity = velocityFor(s.peak, cfg);
    h.startUs = s.startUs;
    h.sentUs = nowUs;
    held_[heldCount_++] = h;
    // decide once no held hit overlaps a pad that is still being followed
    for (int i = 0; i < heldCount_; i++)
      if (overlapsActive(held_[i]) && heldCount_ <= MAX_TRACK) return;
    Hit group[MAX_TRACK + 1];
    int n = heldCount_;
    for (int i = 0; i < n; i++) group[i] = held_[i];
    heldCount_ = 0;
    bool knock[MAX_TRACK + 1];
    for (int i = 0; i < n; i++) knock[i] = isKnockOn(group[i], group, n);
    for (int i = 0; i < n; i++) {
      if (knock[i]) {
        dropped++;
        lastPeak_[group[i].pad] = 0;
        continue;
      }
      group[i].sentUs = nowUs;
      lastPeak_[group[i].pad] = group[i].peak;
      lastStart_[group[i].pad] = group[i].startUs;
      if (pendingCount_ < 8) pending_[pendingCount_++] = group[i];
    }
  }
};

}  // namespace handpan
