// pendulum_learner - an ESP32-S3 learns the friction its physics model left out.
//
// Reproduces the single-pendulum experiment of Balamurali and Kamireddy, "TinyUDE:
// Solver-Free Universal Differential Equations on Microcontrollers via Lie-Taylor Jet
// Matching", arXiv:2609.26972. A pendulum is simulated on the chip and read like a
// 1 kHz sensor with noise; the board knows gravity but not the damping, and trains a
// 354-weight network next to the physics until the model matches the real swing.
// No ODE solver in the training loop, no autodiff library, no heap.
//
// Board: YD-ESP32-23 (ESP32-S3 N16R8). Arduino core 3.3.x, "ESP32S3 Dev Module".
// Serial 115200. Commands: r = run again with the next seed, 0-5 = sensor noise in %,
// a/b/c = which part of the physics is wrong (paper cases A, B, C), f = push flag on/off.
#include <Arduino.h>
#include "experiment.h"

using namespace tude;

static Learner learner;            // ~110 KB, all static: reservoir, ring, Adam state
static uint64_t seed = 1;
static float noise_pct = 1.0f;
static char ude_case = 'A';
static bool push_flag = true;

static void serial_log(const char* fmt, ...) {
  char buf[256];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
  Serial.print(buf);
}
static uint64_t clock_us() { return (uint64_t)esp_timer_get_time(); }

static void run_once() {
  Config cfg;
  cfg.ude_case = ude_case;
  cfg.push_flag = push_flag;
  Serial.printf("\nRUN seed %llu  noise %.1f%%  case %c  push flag %s  reservoir %d  learner %u bytes\n",
                (unsigned long long)seed, noise_pct, ude_case, push_flag ? "on" : "off", B, (unsigned)sizeof(Learner));
  uint64_t t0 = clock_us();
  Result r = run_experiment(learner, cfg, seed, noise_pct / 100.0, 60.0, serial_log, clock_us, 1000);
  Serial.printf("DONE in %.1f s  (1 Adam step on 64 samples: %.0f us = %.1f%% of a 40 ms slot at 25 Hz)\n",
                (clock_us() - t0) / 1e6, r.us_per_update, r.us_per_update / 400.0);
  Serial.printf("Damping learnt by the network: %.3f per second (should be %s). Free heap %u, largest block %u\n",
                (double)r.ev.c_hat, ude_case == 'B' ? "0, the physics already has it" : "0.400",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

void setup() {
  Serial.begin(115200);
  rgbLedWrite(RGB_BUILTIN, 0, 0, 0);       // keep the RGB LED dark
  delay(1500);
  Serial.println("\npendulum_learner: solver-free UDE training (TinyUDE, arXiv:2609.26972)");
  run_once();
  Serial.println("READY  r=run again  0-5=noise %  a/b/c=case  f=push flag");
}

void loop() {
  if (!Serial.available()) { delay(20); return; }
  char c = Serial.read();
  if (c >= '0' && c <= '5') { noise_pct = c - '0'; Serial.printf("noise %.0f%%\n", noise_pct); }
  else if (c == 'a' || c == 'b' || c == 'c') { ude_case = c - 32; Serial.printf("case %c\n", ude_case); }
  else if (c == 'f') { push_flag = !push_flag; Serial.printf("push flag %s\n", push_flag ? "on" : "off"); }
  else if (c == 'r') { seed++; run_once(); Serial.println("READY"); }
}
