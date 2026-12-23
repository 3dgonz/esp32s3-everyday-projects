// scenarios.h: scripted drives and days used by both host/test_logic.cpp (desktop) and the board's
// "selftest" serial command, so the same cases run on the ESP32-S3 itself.
// Advertisement bytes are built from the published formats; the MAC addresses are made up.
#pragma once
#include "tracker_logic.h"

namespace tw {

// --- advertisement builders (raw advertising data, as the radio hands it over)
// A real separated-mode Find My advertisement is exactly 31 bytes. withFlags adds a 3-byte flags structure
// in front (34 bytes, longer than legacy advertising allows) to check the parser skips it: needs a 34+ byte buffer.
inline size_t advFindMy(uint8_t* b, uint8_t statusType, bool separated, bool withFlags = false) {
  size_t n = 0;
  if (withFlags) { b[n++] = 0x02; b[n++] = 0x01; b[n++] = 0x06; }
  if (separated) {
    b[n++] = 30; b[n++] = 0xFF; b[n++] = 0x4C; b[n++] = 0x00; b[n++] = 0x12; b[n++] = 25;
    b[n++] = uint8_t(statusType << 4);
    for (int i = 0; i < 22; i++) b[n++] = uint8_t(0xA0 + i);  // rest of the public key
    b[n++] = 0x01; b[n++] = 0x00;                              // key bits, hint
  } else {
    b[n++] = 7; b[n++] = 0xFF; b[n++] = 0x4C; b[n++] = 0x00; b[n++] = 0x12; b[n++] = 2;
    b[n++] = uint8_t(statusType << 4); b[n++] = 0x01;
  }
  return n;
}
inline size_t advService(uint8_t* b, uint16_t uuid, const uint8_t* s, size_t sn) {
  size_t n = 0;
  b[n++] = uint8_t(3 + sn); b[n++] = 0x16; b[n++] = uuid & 0xFF; b[n++] = uuid >> 8;
  for (size_t i = 0; i < sn; i++) b[n++] = s[i];
  return n;
}
inline size_t advGoogle(uint8_t* b, bool utp) {
  uint8_t s[22] = {uint8_t(utp ? 0x41 : 0x40)};
  for (int i = 1; i < 21; i++) s[i] = uint8_t(i * 7);
  s[21] = 0x80;
  return advService(b, 0xFEAA, s, 22);
}
inline size_t advSamsung(uint8_t* b, uint8_t stateBits) {
  uint8_t s[13] = {uint8_t(0x10 | stateBits), 0x01, 0x02, 0x03, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0xC0};
  return advService(b, 0xFD5A, s, 13);
}
inline size_t advTile(uint8_t* b) {
  uint8_t s[10] = {0x02, 0x00, 1, 2, 3, 4, 5, 6, 7, 8};
  return advService(b, 0xFEED, s, 10);
}
inline size_t advDult(uint8_t* b, bool nearOwner) {
  uint8_t s[2] = {0x01, uint8_t(nearOwner ? 1 : 0)};
  return advService(b, 0xFCB2, s, 2);
}

// --- a scripted world: who is around each minute, and which Wi-Fi place we are at
struct World {
  PlaceBook book;
  Table table;
  uint32_t clock = 0;
  uint16_t trip = 1;
  uint16_t placeAt(uint32_t seed) {  // a made-up place with 6 access points
    Fingerprint fp; fp.n = 6;
    for (int i = 0; i < 6; i++) { uint8_t b[6] = {0x00, 0x11, uint8_t(seed >> 8), uint8_t(seed), uint8_t(i), 0x42}; fp.h[i] = hashBssid(b); }
    return book.lookup(fp);
  }
};

// Feed `minutes` minutes, `perMin` advertisements a minute. Place changes every `placeEvery` minutes
// (0 = stays at placeSeed; -1 = no Wi-Fi at all). Returns the minute (1-based) the tracker was first
// flagged, or 0 if it wasn't.
inline int drive(World& w, const uint8_t* mac, const uint8_t* adv, size_t an, int minutes, int placeEvery,
                 uint32_t placeSeed, int perMin = 6) {
  Parsed a = parseAdv(adv, an);
  int flaggedAt = 0;
  for (int m = 0; m < minutes; m++) {
    uint16_t place = placeEvery < 0 ? 0 : w.placeAt(placeEvery == 0 ? placeSeed : placeSeed + m / placeEvery);
    for (int k = 0; k < perMin; k++) {
      int i = w.table.sighting(mac, a, -70, w.clock + k * (60 / perMin), w.trip, place);
      if (i >= 0 && !flaggedAt && w.table.t[i].alerted && !w.table.t[i].ignored) flaggedAt = m + 1;
    }
    w.clock += 60;
  }
  return flaggedAt;
}

struct Result { const char* name; bool pass; int got; };

// Runs every scripted case; calls report(name, pass, detail) for each. Returns the number of failures.
template <typename Report>
int runScenarios(Report report) {
  int fails = 0;
  auto check = [&](const char* name, bool ok, long got) { if (!ok) fails++; report(name, ok, got); };
  uint8_t adv[40]; size_t an;
  const uint8_t macA[6] = {0xC1, 0x02, 0x03, 0x04, 0x05, 0x06};

  {  // AirGuard's car test: tracker in the fuel cap, two 30-minute drives 3.5 h apart (board off between)
    World w; an = advFindMy(adv, 1, true);
    int f1 = drive(w, macA, adv, an, 30, 2, 100);
    w.trip++; w.clock += 210 * 60;
    int f2 = drive(w, macA, adv, an, 30, 2, 500);
    check("car: AirTag in the car, 2 drives -> flagged on drive 2", f1 == 0 && f2 > 0, f2);
  }
  {  // Pocket/backpack: one 45-minute walk or drive
    World w; an = advFindMy(adv, 1, true);
    int f = drive(w, macA, adv, an, 45, 3, 100);
    check("bag: AirTag with you for 45 min, moving -> flagged after ~30 min", f >= 30 && f <= 32, f);
  }
  {  // Neighbour's lost AirTag through the wall, all day, same place
    World w; an = advFindMy(adv, 1, true);
    int f = drive(w, macA, adv, an, 600, 0, 7);
    check("home: separated AirTag next door for 10 h, one place -> not flagged", f == 0, f);
  }
  {  // Your own family's AirTag on keys, near its owner's iPhone, on a long drive
    World w; an = advFindMy(adv, 1, false);
    int f = drive(w, macA, adv, an, 120, 2, 100);
    check("nearby-mode AirTag (owner with you) 2 h -> ignored", f == 0 && w.table.n == 0, f);
  }
  {  // Offline iPhone/Mac: needs 150 minutes
    World w; an = advFindMy(adv, 0, true);
    int f = drive(w, macA, adv, an, 140, 2, 100);
    check("offline Apple device 140 min -> not yet", f == 0, f);
    f = drive(w, macA, adv, an, 20, 2, 900);
    check("offline Apple device -> flagged at 150 min", f > 0, f);
  }
  {  // Passing traffic: same tracker for 8 minutes at a few places
    World w; an = advFindMy(adv, 1, true);
    int f = drive(w, macA, adv, an, 8, 2, 100);
    check("passing car's AirTag for 8 min -> not flagged", f == 0, f);
  }
  {  // No Wi-Fi at all (rural road): no places, so no flag even after 2 h
    World w; an = advFindMy(adv, 1, true);
    int f = drive(w, macA, adv, an, 120, -1, 0);
    check("2 h with no Wi-Fi around -> not flagged (known gap)", f == 0, f);
  }
  {  // Google Find Hub
    World w; an = advGoogle(adv, false);
    int f = drive(w, macA, adv, an, 60, 2, 100);
    check("Google tag, normal frame 0x40 -> ignored", f == 0, f);
    World w2; an = advGoogle(adv, true);
    f = drive(w2, macA, adv, an, 45, 2, 100);
    check("Google tag, UTP frame 0x41 -> flagged", f > 0, f);
  }
  {  // Samsung
    World w; an = advSamsung(adv, 0x00);
    int f = drive(w, macA, adv, an, 60, 2, 100);
    check("SmartTag connected -> ignored", f == 0, f);
    World w2; an = advSamsung(adv, 0x03);
    f = drive(w2, macA, adv, an, 45, 2, 100);
    check("SmartTag overmature offline -> flagged", f > 0, f);
  }
  {  // Tile needs 4 places: 3 long stays then a 4th
    World w; an = advTile(adv);
    int f = drive(w, macA, adv, an, 15, 0, 1);
    f |= drive(w, macA, adv, an, 15, 0, 2);
    f |= drive(w, macA, adv, an, 15, 0, 3);
    check("Tile at 3 places, 45 min -> not yet (needs 4)", f == 0, f);
    f = drive(w, macA, adv, an, 2, 0, 4);
    check("Tile at a 4th place -> flagged", f > 0, f);
  }
  {  // DULT
    World w; an = advDult(adv, true);
    int f = drive(w, macA, adv, an, 60, 2, 100);
    check("DULT near-owner -> ignored", f == 0, f);
    World w2; an = advDult(adv, false);
    f = drive(w2, macA, adv, an, 45, 2, 100);
    check("DULT separated -> flagged", f > 0, f);
  }
  {  // Ignore button, then the tracker keeps following: stays quiet until it changes address
    World w; an = advFindMy(adv, 1, true);
    drive(w, macA, adv, an, 40, 2, 100);
    int c = w.table.ignoreFlagged();
    int f = drive(w, macA, adv, an, 60, 2, 300);
    check("ignore button: same address stays quiet", c == 1 && f == 0 && w.table.flagged() == 0, f);
    const uint8_t macB[6] = {0xC9, 0x08, 0x07, 0x06, 0x05, 0x04};
    f = drive(w, macB, adv, an, 40, 2, 700);
    check("...new daily address keeps following -> flagged again", f > 0, f);
  }
  {  // Forget after 26 h unseen
    World w; an = advFindMy(adv, 1, true);
    drive(w, macA, adv, an, 10, 2, 100);
    w.clock += 27 * 3600; w.table.forgetOld(w.clock);
    check("forgotten after 27 h unseen", w.table.n == 0, w.table.n);
  }
  {  // Malformed advertisements must not be read past their end
    uint8_t bad1[] = {0x1E, 0xFF, 0x4C, 0x00, 0x12, 0x19, 0x10};           // length says 30, only 5 bytes
    uint8_t bad2[] = {0x06, 0xFF, 0x4C, 0x00, 0x12, 0x19, 0x10};           // Find My length past AD end
    uint8_t bad3[] = {0x00, 0x16, 0xAA, 0xFE, 0x41};                       // zero-length structure
    uint8_t bad4[] = {0x03, 0x16, 0xAA, 0xFE};                             // service data with no frame byte
    bool ok = parseAdv(bad1, sizeof bad1).kind == K_NONE && parseAdv(bad2, sizeof bad2).kind == K_NONE &&
              parseAdv(bad3, sizeof bad3).kind == K_NONE && parseAdv(bad4, sizeof bad4).kind == K_NONE;
    check("malformed advertisements rejected", ok, 0);
  }
  {  // Real 31-byte layout, and a flags structure in front is skipped
    uint8_t big[40];
    bool ok = advFindMy(big, 1, true) == 31 && parseAdv(big, 31).state == S_SEPARATED;
    size_t bn = advFindMy(big, 2, true, true);
    Parsed p = parseAdv(big, bn);
    check("Find My: 31 bytes, flags in front skipped", ok && p.kind == K_FINDMY_ACC && p.state == S_SEPARATED, p.kind);
  }
  {  // Apple continuity list with another message before Find My
    uint8_t mix[] = {0x0E, 0xFF, 0x4C, 0x00, 0x10, 0x05, 0x01, 0x18, 0x00, 0x00, 0x00, 0x12, 0x02, 0x10, 0x01};
    Parsed p = parseAdv(mix, sizeof mix);
    check("Find My after another Apple message is found (nearby)", p.kind == K_AIRTAG && p.state == S_NEAR_OWNER, p.kind);
  }
  {  // Wi-Fi places: mostly known = same place, nothing known = new place, no networks = unknown (0)
    PlaceBook b; Fingerprint a, c, d;
    a.n = 6; c.n = 6; d.n = 6;
    for (int i = 0; i < 6; i++) { a.h[i] = 100 + i; c.h[i] = 100 + i; d.h[i] = 200 + i; }
    c.h[5] = 999; c.h[4] = 998;   // 4 of 6 known
    uint16_t pa = b.lookup(a), pc = b.lookup(c), pd = b.lookup(d);
    Fingerprint e; e.n = 0;
    check("places: 4/6 known = same, none known = new, empty = 0", pa == pc && pd != pa && b.lookup(e) == 0, pd);
  }
  {  // Parked: 14 networks around, strongest first. Each scan hears network i with a chance falling from 98%
     // (your own router) to 20% (a weak one down the street) and keeps the 8 strongest heard. 600 scans, 10 hours.
    PlaceBook b; uint32_t r = 12345; int maxId = 0, unknown = 0;
    for (int k = 0; k < 600; k++) {
      Fingerprint fp; fp.n = 0;
      for (int i = 0; i < 14 && fp.n < FP_MAX; i++) {
        r = r * 1103515245u + 12345u;
        int chance = 98 - i * 6;   // 98, 92, ... 20
        if (int((r >> 16) % 100) < chance) fp.h[fp.n++] = 500 + i;
      }
      uint16_t p = b.lookup(fp);
      if (!p) unknown++;
      if (p > maxId) maxId = p;
    }
    check("places: parked 10 h with weak networks coming and going -> one place", maxId == 1 && unknown == 0, maxId);
  }
  {  // Driving: every scan 1 km on, all networks new -> a new place each time
    PlaceBook b; int distinct = 0; uint16_t last = 0;
    for (int k = 0; k < 20; k++) {
      Fingerprint fp; fp.n = 6;
      for (int i = 0; i < 6; i++) fp.h[i] = 10000 + k * 10 + i;
      uint16_t p = b.lookup(fp); distinct += p != last; last = p;
    }
    check("places: driving, 20 scans with new networks -> 20 places", distinct == 20, distinct);
  }
  {  // Walking: each scan shares half its networks with the one before; a place must not follow you
    PlaceBook b; uint16_t firstP = 0, lastP = 0;
    for (int k = 0; k < 20; k++) {
      Fingerprint fp; fp.n = 6;
      for (int i = 0; i < 6; i++) fp.h[i] = 20000 + k * 3 + i;   // slides 3 networks per scan
      uint16_t p = b.lookup(fp); if (!firstP) firstP = p; lastP = p;
    }
    check("places: walking 20 scans, half overlap each -> a new place every few scans", lastP >= 3 && lastP <= 8, lastP);
  }
  return fails;
}

}  // namespace tw
