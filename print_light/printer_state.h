// print_light: printer states, what the LED shows, and the two status readers.
// No Arduino calls in here, so host/test_state.cpp can build it on a computer with ArduinoJson.
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <ArduinoJson.h>

enum class Kind : uint8_t { Bambu, Moonraker };

// Unknown: not heard from yet. Offline: can't reach it (often just switched off).
// BadLogin: the printer answered but refused the access code or API key.
enum class State : uint8_t { Unknown, Offline, BadLogin, Idle, Printing, Paused, Done, Failed };

inline const char* stateName(State s) {
  switch (s) {
    case State::Offline:  return "offline";
    case State::BadLogin: return "bad login";
    case State::Idle:     return "idle";
    case State::Printing: return "printing";
    case State::Paused:   return "paused";
    case State::Done:     return "finished";
    case State::Failed:   return "failed";
    default:              return "unknown";
  }
}

// Bambu Lab local MQTT, print.gcode_state (OpenBambuAPI, mqtt.md).
// A print stopped by hand ends as FAILED with print_error 50348044 (0x0300400C, "task was canceled"):
// that is not a failure, so it counts as idle.
static const uint32_t BAMBU_CANCELLED = 50348044UL;

inline State fromBambu(const char* g, uint32_t printError) {
  if (!g || !*g) return State::Unknown;
  if (!strcmp(g, "RUNNING") || !strcmp(g, "PREPARE") || !strcmp(g, "SLICING") || !strcmp(g, "INIT")) return State::Printing;
  if (!strcmp(g, "PAUSE"))  return State::Paused;
  if (!strcmp(g, "FINISH")) return State::Done;
  if (!strcmp(g, "FAILED")) return printError == BAMBU_CANCELLED ? State::Idle : State::Failed;
  return State::Idle;                        // IDLE, and anything a later firmware adds
}

// Klipper print_stats.state: standby, printing, paused, complete, cancelled, error.
inline State fromKlipper(const char* s) {
  if (!s || !*s) return State::Unknown;
  if (!strcmp(s, "printing")) return State::Printing;
  if (!strcmp(s, "paused"))   return State::Paused;
  if (!strcmp(s, "complete")) return State::Done;
  if (!strcmp(s, "error"))    return State::Failed;
  return State::Idle;                        // standby, cancelled
}

struct Printer {
  State state = State::Unknown;
  int percent = -1;                          // 0-100, -1 unknown
  int minutesLeft = -1;
  int layer = -1, layers = -1;
  float nozzle = NAN, bed = NAN;
  char job[64] = "";
  char gcodeState[16] = "";                  // Bambu: the raw state, kept between partial reports
  uint32_t printError = 0;
  bool acked = false;                        // finished / failed, and the BOOT button was pressed since
};

// Sets a new state; a change clears the acknowledgement. Returns true if it changed.
inline bool setState(Printer& p, State s) {
  if (p.state == s) return false;
  p.state = s;
  p.acked = false;
  return true;
}

// ---- Bambu: each report only carries what changed (P1 and A1 series), so merge field by field ----
inline bool applyBambuReport(Printer& p, const uint8_t* payload, size_t len) {
  JsonDocument filter;
  JsonObject f = filter["print"].to<JsonObject>();
  for (const char* k : {"gcode_state", "mc_percent", "mc_remaining_time", "layer_num", "total_layer_num",
                        "nozzle_temper", "bed_temper", "subtask_name", "print_error"})
    f[k] = true;
  JsonDocument doc;
  if (deserializeJson(doc, payload, len, DeserializationOption::Filter(filter))) return false;
  JsonObject r = doc["print"];
  if (r.isNull()) return false;
  if (r["gcode_state"].is<const char*>()) strlcpy(p.gcodeState, r["gcode_state"] | "", sizeof p.gcodeState);
  if (r["print_error"].is<uint32_t>())    p.printError = r["print_error"];
  if (r["mc_percent"].is<int>())          p.percent = r["mc_percent"];
  if (r["mc_remaining_time"].is<int>())   p.minutesLeft = r["mc_remaining_time"];
  if (r["layer_num"].is<int>())           p.layer = r["layer_num"];
  if (r["total_layer_num"].is<int>())     p.layers = r["total_layer_num"];
  if (r["nozzle_temper"].is<float>())     p.nozzle = r["nozzle_temper"];
  if (r["bed_temper"].is<float>())        p.bed = r["bed_temper"];
  if (r["subtask_name"].is<const char*>()) strlcpy(p.job, r["subtask_name"] | "", sizeof p.job);
  if (p.gcodeState[0]) setState(p, fromBambu(p.gcodeState, p.printError));
  return true;
}

// ---- Moonraker (Klipper, Creality K1/K2 and others): one full answer per poll ----
// Reply to GET /printer/objects/query?print_stats=state,filename,print_duration,info
//   &display_status=progress&virtual_sdcard=progress,layer,layer_count&extruder=temperature&heater_bed=temperature
inline bool applyMoonrakerReply(Printer& p, const char* body, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, body, len)) return false;
  JsonObject st = doc["result"]["status"];
  if (st.isNull() || !st["print_stats"]["state"].is<const char*>()) return false;
  JsonObject ps = st["print_stats"];
  State s = fromKlipper(ps["state"]);
  strlcpy(p.job, ps["filename"] | "", sizeof p.job);
  // display_status.progress follows the slicer's M73 time estimate when there is one;
  // virtual_sdcard.progress is how far through the file the printer is.
  float prog = st["display_status"]["progress"].is<float>() ? st["display_status"]["progress"].as<float>()
                                                             : st["virtual_sdcard"]["progress"] | -1.0f;
  p.percent = prog < 0 ? -1 : (int)lroundf(prog * 100);
  float printed = ps["print_duration"] | 0.0f;           // seconds of actual printing so far
  p.minutesLeft = (s == State::Printing || s == State::Paused) && prog >= 0.05f
                    ? (int)lroundf(printed * (1.0f / prog - 1.0f) / 60.0f) : -1;
  // Layers: print_stats.info if the slicer sets it, else Creality's virtual_sdcard.layer fields.
  p.layer  = ps["info"]["current_layer"].is<int>() ? ps["info"]["current_layer"].as<int>() : st["virtual_sdcard"]["layer"] | -1;
  p.layers = ps["info"]["total_layer"].is<int>() ? ps["info"]["total_layer"].as<int>() : st["virtual_sdcard"]["layer_count"] | -1;
  if (p.layers <= 0) p.layer = p.layers = -1;
  p.nozzle = st["extruder"]["temperature"] | NAN;
  p.bed    = st["heater_bed"]["temperature"] | NAN;
  setState(p, s);
  return true;
}

// ---- What the single LED shows when several printers want it ----
enum class Show : uint8_t { Off, Printing, NearlyDone, Done, BadLogin, Paused, Failed };   // low to high

inline const char* showName(Show s) {
  switch (s) {
    case Show::Printing:   return "green breathing (printing)";
    case Show::NearlyDone: return "green, fast breathing (nearly done)";
    case Show::Done:       return "blue (finished)";
    case Show::BadLogin:   return "purple double blink (check access code)";
    case Show::Paused:     return "amber blink (paused)";
    case Show::Failed:     return "red fast blink (failed)";
    default:               return "off";
  }
}

inline Show showFor(const Printer& p, int nearlyMinutes) {
  switch (p.state) {
    case State::Printing: return p.minutesLeft >= 0 && p.minutesLeft <= nearlyMinutes ? Show::NearlyDone : Show::Printing;
    case State::Paused:   return Show::Paused;
    case State::Done:     return p.acked ? Show::Off : Show::Done;
    case State::Failed:   return p.acked ? Show::Off : Show::Failed;
    case State::BadLogin: return Show::BadLogin;
    default:              return Show::Off;      // idle, offline (printer switched off), unknown
  }
}

inline Show pickShow(const Printer* ps, int n, int nearlyMinutes) {
  Show best = Show::Off;
  for (int i = 0; i < n; i++) {
    Show s = showFor(ps[i], nearlyMinutes);
    if ((uint8_t)s > (uint8_t)best) best = s;
  }
  return best;
}

struct Rgb { uint8_t r, g, b; };

// Colour at time ms. bright is the top level (0-255). quiet: overnight, everything but
// "failed" is turned right down.
inline Rgb colourAt(Show s, uint32_t ms, uint8_t bright, bool quiet) {
  if (quiet && s != Show::Failed) bright = bright / 8;
  auto scale = [&](uint8_t r, uint8_t g, uint8_t b, float k) {
    return Rgb{(uint8_t)lroundf(r * k * bright / 255), (uint8_t)lroundf(g * k * bright / 255), (uint8_t)lroundf(b * k * bright / 255)};
  };
  auto breathe = [&](uint32_t period) {              // 10 % to 100 %, smooth
    float x = (ms % period) / (float)period;
    return 0.1f + 0.9f * 0.5f * (1 - cosf(2 * (float)M_PI * x));
  };
  switch (s) {
    case Show::Printing:   return scale(0, 255, 0, breathe(4000));
    case Show::NearlyDone: return scale(0, 255, 0, breathe(1000));
    case Show::Done:       return scale(0, 0, 255, 1);
    case Show::Paused:     return scale(255, 120, 0, (ms % 2000) < 1000 ? 1 : 0);
    case Show::Failed:     return scale(255, 0, 0, (ms % 500) < 250 ? 1 : 0);
    case Show::BadLogin: {                            // two short blinks every 3 s
      uint32_t t = ms % 3000;
      return scale(160, 0, 255, (t < 150 || (t >= 300 && t < 450)) ? 1 : 0);
    }
    default:               return Rgb{0, 0, 0};
  }
}
