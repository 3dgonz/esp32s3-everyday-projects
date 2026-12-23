// tracker_logic.h: the parts of tracker_watch that don't touch hardware, so they can be tested on a desktop.
//  1. parseAdv(): recognises item-tracker advertisements and whether the tracker is away from its owner.
//  2. PlaceBook: turns a Wi-Fi scan into a "place" number, our stand-in for the GPS fix a phone app uses.
//  3. Tracker table with the follow rule of AirGuard (Heinrich, Bittner and Hollick, arXiv:2202.11813),
//     with Wi-Fi places in place of GPS locations.
// Plain C++17, no Arduino calls. Times are seconds on a clock that keeps counting across power cycles.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace tw {

// ---------------------------------------------------------------- 1. advertisements
enum Kind : uint8_t {
  K_NONE = 0,
  K_AIRTAG,        // Apple AirTag (Find My status byte type 1)
  K_FINDMY_ACC,    // third-party Find My accessory, e.g. Chipolo ONE Spot (type 2)
  K_AIRPODS,       // AirPods and Beats in Find My (type 3)
  K_APPLE_DEVICE,  // iPhone / iPad / Mac with no internet, or a home-made OpenHaystack tag (type 0)
  K_GOOGLE,        // Google Find Hub (Find My Device network) tag, e.g. Chipolo POINT, Pebblebee, Moto Tag
  K_SAMSUNG,       // Samsung Galaxy SmartTag
  K_TILE,          // Tile
  K_DULT,          // any tracker using the joint Apple-Google DULT format (service 0xFCB2)
  K_COUNT
};
enum State : uint8_t {
  S_NEAR_OWNER = 0,  // owner's phone is close by: not a tracking risk, only counted
  S_SEPARATED,       // away from its owner for a while: the state a planted tracker is in
  S_NO_FLAG          // the format carries no owner flag (Tile): treated as separated, needs more places
};

inline const char* kindName(uint8_t k) {
  static const char* n[] = {"none", "AirTag", "Find My accessory", "AirPods", "Apple device (offline)",
                            "Google Find Hub tag", "Samsung SmartTag", "Tile", "DULT tracker"};
  return k < K_COUNT ? n[k] : "?";
}
inline const char* kindKey(uint8_t k) {
  static const char* n[] = {"none", "airtag", "findmy_acc", "airpods", "apple_dev", "google", "samsung", "tile", "dult"};
  return k < K_COUNT ? n[k] : "?";
}

// One advertisement as received: address (in display order), signal, raw advertising data.
struct Adv { uint8_t mac[6]; int8_t rssi; uint8_t len; uint8_t data[31]; };

struct Parsed { uint8_t kind = K_NONE, state = S_NEAR_OWNER, status = 0; };

// p/n is the raw advertising data (a list of [length][type][data...] structures, up to 31 bytes for legacy
// advertising). Malformed lengths stop the walk; nothing is read past n.
inline Parsed parseAdv(const uint8_t* p, size_t n) {
  Parsed r;
  size_t i = 0;
  while (i < n) {
    uint8_t len = p[i];
    if (len == 0 || i + 1 + len > n) break;
    uint8_t type = p[i + 1];
    const uint8_t* d = p + i + 2;  // data after the type byte
    size_t dn = len - 1;
    if (type == 0xFF && dn >= 4 && d[0] == 0x4C && d[1] == 0x00) {
      // Apple manufacturer data: a list of [type][length][payload] continuity messages. Find My is type 0x12.
      size_t j = 2;
      while (j + 2 <= dn) {
        uint8_t ct = d[j], cl = d[j + 1];
        if (j + 2 + cl > dn) break;
        if (ct == 0x12 && cl >= 1) {
          uint8_t status = d[j + 2];
          uint8_t t = (status >> 4) & 0x03;  // device type bits, as in the AirGuard paper and app
          r.kind = t == 1 ? K_AIRTAG : t == 2 ? K_FINDMY_ACC : t == 3 ? K_AIRPODS : K_APPLE_DEVICE;
          r.status = status;
          // 25 bytes of payload = the full public key: "separated" (offline finding). 2 bytes = "nearby".
          r.state = (cl == 0x19) ? S_SEPARATED : S_NEAR_OWNER;
          return r;
        }
        j += 2 + cl;
      }
    } else if (type == 0x16 && dn >= 3) {
      uint16_t uuid = d[0] | (d[1] << 8);
      const uint8_t* s = d + 2;
      size_t sn = dn - 2;
      if (uuid == 0xFEAA && (s[0] == 0x40 || s[0] == 0x41)) {
        // Google Find Hub frame. 0x41 = unwanted-tracking-protection mode, Google's "separated" state.
        r.kind = K_GOOGLE; r.status = s[0];
        r.state = s[0] == 0x41 ? S_SEPARATED : S_NEAR_OWNER;
        return r;
      }
      if (uuid == 0xFD5A && (s[0] & 0xF8) == 0x10) {
        // Samsung SmartTag. Low three bits of the first byte: 3 = "overmature offline" (separated for hours).
        r.kind = K_SAMSUNG; r.status = s[0];
        r.state = (s[0] & 0x07) == 0x03 ? S_SEPARATED : S_NEAR_OWNER;
        return r;
      }
      if (uuid == 0xFEED && sn >= 2 && s[0] == 0x02 && s[1] == 0x00) {
        r.kind = K_TILE; r.state = S_NO_FLAG;  // Tile shows no owner state
        return r;
      }
      if (uuid == 0xFCB2 && sn >= 2) {
        // IETF DULT accessory protocol: [network id][flags], bit 0 of flags = near owner.
        r.kind = K_DULT; r.status = s[1];
        r.state = (s[1] & 0x01) ? S_NEAR_OWNER : S_SEPARATED;
        return r;
      }
    }
    i += 1 + len;
  }
  return r;
}

// ---------------------------------------------------------------- 2. Wi-Fi places
// A scan is the set of the strongest few Wi-Fi access points (as 32-bit hashes of their BSSIDs). Each place
// remembers the first 16 access points seen there. A scan is at a known place when at least half of the smaller
// of the two sets is shared (the overlap coefficient); the place then learns the scan's other access points until
// it holds 16. So weak networks drifting in and out while you're parked don't make new places, and because a
// place stops learning once full, it can't follow you far down the road.
const int FP_MAX = 8;          // access points kept per scan
const int PLACE_KEEP = 16;     // access points remembered per place
const int PLACES_MAX = 48;     // places remembered (oldest replaced first)
const float SAME_PLACE = 0.5f;

struct Fingerprint { uint8_t n = 0; uint32_t h[FP_MAX]; };

inline uint32_t hashBssid(const uint8_t* b) {  // FNV-1a
  uint32_t x = 2166136261u;
  for (int i = 0; i < 6; i++) { x ^= b[i]; x *= 16777619u; }
  return x ? x : 1;
}
// Mobile hotspots (and so your own phone in the car) normally use a locally administered BSSID. They move
// with you, so they say nothing about where you are: leave them out.
inline bool usableBssid(const uint8_t* b) { return (b[0] & 0x02) == 0; }

struct Place {
  uint16_t id; uint8_t n; uint32_t h[PLACE_KEEP];
  bool has(uint32_t x) const { for (int i = 0; i < n; i++) if (h[i] == x) return true; return false; }
  void learn(uint32_t x) { if (n < PLACE_KEEP && !has(x)) h[n++] = x; }
};

// Shared access points divided by the size of the smaller set (scan or place).
inline float overlap(const Fingerprint& fp, const Place& p) {
  if (!fp.n || !p.n) return 0;
  int k = 0;
  for (int i = 0; i < fp.n; i++) k += p.has(fp.h[i]);
  return float(k) / float(fp.n < p.n ? fp.n : p.n);
}

struct PlaceBook {
  uint16_t nextId = 1;
  uint8_t count = 0, oldest = 0;
  Place p[PLACES_MAX];
  // Returns the place number for a scan, 0 when the scan had no usable access points.
  uint16_t lookup(const Fingerprint& fp) {
    if (!fp.n) return 0;
    int best = -1; float bestS = 0;
    for (int i = 0; i < count; i++) {
      float s = overlap(fp, p[i]);
      if (s > bestS) { bestS = s; best = i; }
    }
    if (best >= 0 && bestS >= SAME_PLACE) {
      for (int i = 0; i < fp.n; i++) p[best].learn(fp.h[i]);
      return p[best].id;
    }
    int slot = count < PLACES_MAX ? count++ : oldest;
    if (count == PLACES_MAX && slot == oldest) oldest = (oldest + 1) % PLACES_MAX;
    Place& q = p[slot];
    q.id = nextId++;
    if (!nextId) nextId = 1;
    q.n = 0;
    for (int i = 0; i < fp.n; i++) q.learn(fp.h[i]);
    return q.id;
  }
};

// ---------------------------------------------------------------- 3. follow rule
// 3 sightings over 30 minutes: the rule in the AirGuard paper (section 4.1.2). Place counts and the 150 minutes for
// offline Apple devices: the current AirGuard app at its "medium" setting (RiskLevelEvaluator.kt, AppleDevice.kt,
// Tile.kt, Dec 2026). That app setting also waits until a tracker was first seen an hour ago; we don't.
const uint16_t MIN_SIGHTINGS = 3;            // seen at least 3 times (we count at most one sighting a minute)
const uint32_t MIN_SPAN = 30 * 60;           // ...over at least 30 minutes
const uint32_t MIN_SPAN_APPLE_DEV = 150 * 60;// offline iPhones/Macs: 150 minutes (they cause most false alarms)
const uint8_t MIN_PLACES = 3;                // ...at 3 or more different places (AirGuard: GPS locations)
const uint8_t MIN_PLACES_TILE = 4;           // Tile shows no owner state, so AirGuard asks for one more place
// Our own choices (no GPS, and the board may lose power between trips):
const uint32_t SIGHTING_GAP = 60;            // a new sighting needs a minute since the last one counted
const uint32_t CONTINUOUS = 20 * 60;         // gaps up to 20 min still count towards the 30 min
const uint32_t FORGET_AFTER = 26 * 3600;     // trackers change address at least daily; drop after 26 h unseen
const uint8_t PLACES_KEPT = 8;
const int TRACKS_MAX = 64;

struct Track {
  uint8_t mac[6];
  uint8_t kind, state;
  uint32_t first, last, lastCounted;  // clock seconds
  uint32_t span;                       // seconds of (near) continuous presence
  uint16_t sightings, trips, lastTrip;
  uint8_t nplaces;
  uint16_t places[PLACES_KEPT];
  int8_t rssi;
  uint8_t alerted, ignored;
  uint32_t alertedAt;
};

inline uint8_t minPlacesFor(const Track& t) { return t.kind == K_TILE ? MIN_PLACES_TILE : MIN_PLACES; }
inline uint32_t minSpanFor(const Track& t) { return t.kind == K_APPLE_DEVICE ? MIN_SPAN_APPLE_DEV : MIN_SPAN; }

inline bool following(const Track& t) {
  return t.state != S_NEAR_OWNER && t.sightings >= MIN_SIGHTINGS && t.span >= minSpanFor(t) &&
         t.nplaces >= minPlacesFor(t);
}

struct Table {
  uint16_t n = 0;
  Track t[TRACKS_MAX];

  int find(const uint8_t* mac) const {
    for (int i = 0; i < n; i++)
      if (!memcmp(t[i].mac, mac, 6)) return i;
    return -1;
  }
  // One advertisement from a tracker away from its owner. Returns the track index, or -1 if ignored.
  // place 0 = unknown (no Wi-Fi scan recently, or no access points around).
  int sighting(const uint8_t* mac, const Parsed& a, int8_t rssi, uint32_t now, uint16_t trip, uint16_t place) {
    if (a.kind == K_NONE || a.state == S_NEAR_OWNER) return -1;
    int i = find(mac);
    if (i < 0) {
      if (n < TRACKS_MAX) i = n++;
      else {  // full: replace the one seen longest ago that isn't currently flagged
        i = -1;
        for (int k = 0; k < n; k++) {
          if (t[k].alerted && !t[k].ignored) continue;
          if (i < 0 || t[k].last < t[i].last) i = k;
        }
        if (i < 0) {  // every slot is a flagged tracker: drop the one seen longest ago
          i = 0;
          for (int k = 1; k < n; k++)
            if (t[k].last < t[i].last) i = k;
        }
      }
      Track& x = t[i];
      memset(&x, 0, sizeof(x));
      memcpy(x.mac, mac, 6);
      x.first = x.last = x.lastCounted = now;
      x.sightings = 1; x.trips = 1; x.lastTrip = trip;
    } else {
      Track& x = t[i];
      if (x.lastTrip == trip && now >= x.last && now - x.last <= CONTINUOUS) x.span += now - x.last;
      if (x.lastTrip != trip) { x.trips++; x.lastTrip = trip; }
      if (now >= x.lastCounted + SIGHTING_GAP) { x.sightings++; x.lastCounted = now; }
      x.last = now;
    }
    Track& x = t[i];
    x.kind = a.kind; x.state = a.state; x.rssi = rssi;
    if (place) {
      bool known = false;
      for (int k = 0; k < x.nplaces && k < PLACES_KEPT; k++) known |= x.places[k] == place;
      if (!known && x.nplaces < PLACES_KEPT) x.places[x.nplaces++] = place;
    }
    if (!x.alerted && !x.ignored && following(x)) { x.alerted = 1; x.alertedAt = now; }
    return i;
  }
  void forgetOld(uint32_t now) {
    int k = 0;
    for (int i = 0; i < n; i++)
      if (now < t[i].last || now - t[i].last <= FORGET_AFTER) t[k++] = t[i];
    n = k;
  }
  // The "I know about these" button: stop flagging every tracker that is flagged now.
  int ignoreFlagged() {
    int c = 0;
    for (int i = 0; i < n; i++)
      if (t[i].alerted && !t[i].ignored) { t[i].ignored = 1; c++; }
    return c;
  }
  int flagged() const {
    int c = 0;
    for (int i = 0; i < n; i++) c += t[i].alerted && !t[i].ignored;
    return c;
  }
  int nearbyNow(uint32_t now, uint32_t within = 120) const {  // away-from-owner trackers heard recently
    int c = 0;
    for (int i = 0; i < n; i++) c += now >= t[i].last && now - t[i].last <= within;
    return c;
  }
};

}  // namespace tw
