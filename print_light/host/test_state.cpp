// Desktop tests for printer_state.h: the two status readers, the LED choice and the colours.
//   ./run_tests.sh      (needs a C++17 compiler and the ArduinoJson library folder)
// samples/ holds real replies: a trimmed P1P report and two Creality K2 / K2 Pro Moonraker answers.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "../printer_state.h"

static int fails = 0, oks = 0;
#define CHECK(cond, what) do { if (cond) oks++; else { fails++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

static std::string slurp(const char* path) {
  std::ifstream f(path);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
static bool bambu(Printer& p, const std::string& json) {
  return applyBambuReport(p, (const uint8_t*)json.data(), json.size());
}
static bool moon(Printer& p, const std::string& json) { return applyMoonrakerReply(p, json.data(), json.size()); }

int main() {
  // ---- Bambu: real P1P report, then partial reports like the printer sends every second
  {
    Printer p;
    CHECK(bambu(p, slurp("samples/p1p_report_trimmed.json")), "P1P report parses");
    CHECK(p.state == State::Printing, "RUNNING is printing");
    CHECK(p.percent == 44 && p.minutesLeft == 295, "percent and minutes from mc_percent / mc_remaining_time");
    CHECK(p.layer == 44 && p.layers == 1074, "layers");
    CHECK(fabsf(p.nozzle - 214.875f) < 0.01f && fabsf(p.bed - 54.96875f) < 0.01f, "temperatures");
    CHECK(!strcmp(p.job, "winderR03_gears-shafts-S_p1p_0101-202340"), "job name");

    CHECK(bambu(p, R"({"print":{"nozzle_temper":215.125,"bed_temper":55,"wifi_signal":"-31dBm","command":"push_status","msg":1,"sequence_id":"15029"}})"),
          "partial report parses");
    CHECK(p.state == State::Printing && p.percent == 44 && p.layer == 44, "partial report keeps the rest");
    CHECK(fabsf(p.nozzle - 215.125f) < 0.01f, "partial report updates what it carries");

    CHECK(showFor(p, 10) == Show::Printing, "295 min left: normal breathing");
    bambu(p, R"({"print":{"mc_remaining_time":9,"mc_percent":97}})");
    CHECK(showFor(p, 10) == Show::NearlyDone, "9 min left: nearly done");

    bambu(p, R"({"print":{"gcode_state":"PAUSE","print_error":0}})");
    CHECK(p.state == State::Paused && showFor(p, 10) == Show::Paused, "PAUSE");
    bambu(p, R"({"print":{"gcode_state":"RUNNING"}})");
    bambu(p, R"({"print":{"gcode_state":"FINISH","mc_percent":100,"mc_remaining_time":0}})");
    CHECK(p.state == State::Done && showFor(p, 10) == Show::Done, "FINISH shows blue");
    p.acked = true;
    CHECK(showFor(p, 10) == Show::Off, "acknowledged finish is off");
    bambu(p, R"({"print":{"mc_percent":100}})");
    CHECK(p.acked, "a partial report without a state keeps the acknowledgement");
    bambu(p, R"({"print":{"gcode_state":"PREPARE","mc_percent":0}})");
    CHECK(p.state == State::Printing && !p.acked, "next job (PREPARE) clears it");

    bambu(p, R"({"print":{"gcode_state":"FAILED","print_error":50348044}})");
    CHECK(p.state == State::Idle, "stopped by hand (print_error 50348044) is not a failure");
    bambu(p, R"({"print":{"gcode_state":"RUNNING","print_error":0}})");
    bambu(p, R"({"print":{"gcode_state":"FAILED","print_error":117473288}})");
    CHECK(p.state == State::Failed && showFor(p, 10) == Show::Failed, "other FAILED is a failure");
    bambu(p, R"({"print":{"gcode_state":"IDLE","print_error":0}})");
    CHECK(p.state == State::Idle && showFor(p, 10) == Show::Off, "IDLE is off");
    bambu(p, R"({"print":{"gcode_state":"SOMETHING_NEW"}})");
    CHECK(p.state == State::Idle, "unknown state counts as idle");

    Printer q;
    CHECK(!bambu(q, "not json"), "garbage is rejected");
    CHECK(!bambu(q, R"({"system":{"command":"get_access_code"}})"), "non-print messages are ignored");
    CHECK(q.state == State::Unknown, "...and change nothing");
  }

  // ---- Moonraker: real Creality K2 and K2 Pro replies
  {
    Printer p;
    CHECK(moon(p, slurp("samples/k2_printing.json")), "K2 reply parses");
    CHECK(p.state == State::Printing, "printing");
    CHECK(p.percent == 67, "display_status.progress (M73) preferred over file position");
    // print_duration 18192.7 s at 0.67: 18192.7 * (1/0.67 - 1) / 60 = 149.3 min
    CHECK(p.minutesLeft == 149, "time left from print time and progress");
    CHECK(p.layer == 211 && p.layers == 497, "Creality layer fields");
    CHECK(fabsf(p.nozzle - 244.97f) < 0.01f && fabsf(p.bed - 80.02f) < 0.01f, "temperatures");

    Printer d;
    CHECK(moon(d, slurp("samples/k2pro_complete.json")), "K2 Pro reply parses");
    CHECK(d.state == State::Done && d.percent == 100 && d.minutesLeft == -1, "complete, no time left");
    CHECK(d.layer == -1 && d.layers == -1, "layer_count 0 means unknown");

    Printer m;
    moon(m, R"({"result":{"status":{"print_stats":{"state":"printing","filename":"a.gcode","print_duration":600,
      "info":{"total_layer":120,"current_layer":30}},"virtual_sdcard":{"progress":0.25}}}})");
    CHECK(m.percent == 25 && m.minutesLeft == 30, "no display_status: file progress, 600 s * 3 = 30 min");
    CHECK(m.layer == 30 && m.layers == 120, "print_stats.info layers preferred");
    CHECK(isnan(m.nozzle), "missing heater stays unknown");
    moon(m, R"({"result":{"status":{"print_stats":{"state":"printing","print_duration":5},"display_status":{"progress":0.01}}}})");
    CHECK(m.minutesLeft == -1, "below 5 % progress no guess");
    moon(m, R"({"result":{"status":{"print_stats":{"state":"paused","print_duration":600},"display_status":{"progress":0.5}}}})");
    CHECK(m.state == State::Paused && m.minutesLeft == 10, "paused keeps its time left");
    moon(m, R"({"result":{"status":{"print_stats":{"state":"cancelled"}}}})");
    CHECK(m.state == State::Idle, "cancelled is idle");
    moon(m, R"({"result":{"status":{"print_stats":{"state":"error","message":"Heater extruder not heating at expected rate"}}}})");
    CHECK(m.state == State::Failed, "error is failed");
    moon(m, R"({"result":{"status":{"print_stats":{"state":"standby"}}}})");
    CHECK(m.state == State::Idle, "standby is idle");
    CHECK(!moon(m, R"({"error":{"code":401,"message":"Unauthorized"}})"), "an error reply is rejected");
  }

  // ---- Which printer gets the LED
  {
    Printer a, b, c;
    a.state = State::Printing; a.minutesLeft = 100;
    b.state = State::Offline;
    c.state = State::Idle;
    Printer set1[] = {a, b, c};
    CHECK(pickShow(set1, 3, 10) == Show::Printing, "a switched-off printer doesn't hide a print");
    c.state = State::Done;
    Printer set2[] = {a, b, c};
    CHECK(pickShow(set2, 3, 10) == Show::Done, "finished beats printing until cleared");
    set2[2].acked = true;
    CHECK(pickShow(set2, 3, 10) == Show::Printing, "cleared: back to the print");
    b.state = State::BadLogin;
    Printer set3[] = {a, b, c};
    CHECK(pickShow(set3, 3, 10) == Show::BadLogin, "wrong access code beats finished and printing");
    c.state = State::Paused;
    Printer set4[] = {a, b, c};
    CHECK(pickShow(set4, 3, 10) == Show::Paused, "paused beats a wrong code");
    a.state = State::Failed;
    Printer set5[] = {a, b, c};
    CHECK(pickShow(set5, 3, 10) == Show::Failed, "failed beats everything");
    Printer none[] = {Printer(), Printer()};
    CHECK(pickShow(none, 2, 10) == Show::Off, "nothing heard yet: off");
  }

  // ---- Colours
  {
    Rgb on = colourAt(Show::Done, 0, 64, false);
    CHECK(on.r == 0 && on.g == 0 && on.b == 64, "finished: blue at full set brightness");
    Rgb dim = colourAt(Show::Done, 0, 64, true);
    CHECK(dim.b == 8, "overnight: an eighth");
    Rgb red = colourAt(Show::Failed, 100, 64, true);
    CHECK(red.r == 64, "failed stays bright overnight");
    CHECK(colourAt(Show::Failed, 300, 64, false).r == 0, "failed blinks (off half)");
    Rgb lo = colourAt(Show::Printing, 0, 200, false), hi = colourAt(Show::Printing, 2000, 200, false);
    CHECK(lo.g == 20 && hi.g == 200 && lo.r == 0, "printing breathes 10 %..100 % over 4 s");
    Rgb fast = colourAt(Show::NearlyDone, 500, 200, false);
    CHECK(fast.g == 200, "nearly done breathes once a second");
    Rgb amber = colourAt(Show::Paused, 0, 255, false);
    CHECK(amber.r == 255 && amber.g == 120 && amber.b == 0, "paused amber");
    CHECK(colourAt(Show::Paused, 1500, 255, false).r == 0, "paused blinks every second");
    Rgb p1 = colourAt(Show::BadLogin, 100, 255, false), p2 = colourAt(Show::BadLogin, 200, 255, false),
        p3 = colourAt(Show::BadLogin, 350, 255, false), p4 = colourAt(Show::BadLogin, 1000, 255, false);
    CHECK(p1.b == 255 && p2.b == 0 && p3.b == 255 && p4.b == 0, "bad login double blink");
    CHECK(colourAt(Show::Off, 0, 255, false).g == 0, "off is off");
  }

  printf("%d passed, %d failed\n", oks, fails);
  return fails ? 1 : 0;
}
