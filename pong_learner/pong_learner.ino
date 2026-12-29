// pong_learner - an ESP32-S3 teaches itself Pong from pixels, on the board.
//
// Simulation, the 32x32 picture, action choice and learning all run here.
// Each step it learns from that one transition and forgets it: no replay
// buffer, no target network, no batches. Stream-Q from Elsayed, Vasan &
// Mahmood, "Streaming Deep Reinforcement Learning Finally Works"
// (arXiv:2410.14606v3), set up as in their Appendix E.5, using TinyRL
// (MIT, https://github.com/mohmdelsayed/TinyRL) for tensors and autodiff.
//
// Board: ESP32-S3 (tested on a YD-ESP32-23 N16R8). No Wi-Fi, no extra parts.
// Serial 115200: one line per game, a summary every 10,000 steps.
//   s = status   p = draw the current frame   d = dump every game so far
// RGB LED (GPIO48): short green flash when the board scores, red when it
// concedes. 500,000 steps take about 2 h 50 min on our board (20 ms a step).
// Build with -DSELFTEST=1 to run the fixed-number self-test in selftest.h instead.
#pragma GCC optimize("O3", "fast-math")
#include <Arduino.h>
#include "esp_timer.h"
#define TRAINER_MICROS() ((uint64_t)esp_timer_get_time())
#include "trainer.h"
#ifdef SELFTEST
#define SELFTEST_PRINTF(...) Serial.printf(__VA_ARGS__)
#include "selftest.h"
#endif

#ifndef SEED
#define SEED 1
#endif
#ifndef STEPS
#define STEPS 500000L
#endif
#ifndef LED_LEVEL
#define LED_LEVEL 10          // 0..255; set 0 to keep the LED dark (e.g. overnight)
#endif
#define LED_PIN 48

static Trainer* tr = nullptr;
static EpisodeLog logs[3000];
static int nlogs = 0;
static uint32_t led_off_at = 0;
static uint32_t t_start = 0;
static bool finished = false;
static int bin_games = 0, bin_wins = 0;

static void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

static void draw_frame() {
  uint8_t img[PaperPong::ARENA * PaperPong::ARENA];
  tr->env.picture(img);
  Serial.printf("score %d-%d (board-opponent)\n", tr->env.player_score, tr->env.opp_score);
  for (int y = 0; y < PaperPong::ARENA; y += 2) {
    char line[PaperPong::ARENA + 1];
    for (int x = 0; x < PaperPong::ARENA; ++x) {
      bool a = img[y * PaperPong::ARENA + x], b = (y + 1 < PaperPong::ARENA) && img[(y + 1) * PaperPong::ARENA + x];
      line[x] = a && b ? '#' : (a ? '"' : (b ? '.' : ' '));
    }
    line[PaperPong::ARENA] = 0;
    Serial.printf("|%s|\n", line);
  }
}

static void status() {
  Serial.printf("STATUS step %ld games %d wins %d eps %.3f heap %u psram %u uptime %lus\n", tr->t, tr->episodes,
                tr->wins, tr->epsilon(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
                (unsigned long)((millis() - t_start) / 1000));
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  led(0, 0, 0);
#ifdef SELFTEST
  Serial.println("\nSELFTEST start");
  { uint64_t t0 = esp_timer_get_time(); run_selftest(); Serial.printf("SELFTEST done in %.1f s\n", (esp_timer_get_time() - t0) / 1e6); }
  for (;;) delay(1000);
#endif
  Serial.printf("\npong_learner: Stream-Q learns Pong from 32x32 pixels on the board (seed %d, %ld steps)\n", SEED, (long)STEPS);
  tr = new Trainer(SEED, STEPS);
  tr->begin();
  Serial.printf("network parameters: %u, row sparsity", (unsigned)tr->agent.n_params);
  for (float f : tr->agent.zero_frac) Serial.printf(" %.3f", f);
  Serial.printf("\nheap %u, psram %u, cpu %u MHz\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
                (unsigned)getCpuFrequencyMhz());
  t_start = millis();
}

void loop() {
  if (Serial.available()) {
    int c = Serial.read();
    if (c == 's') status();
    else if (c == 'p') draw_frame();
    else if (c == 'd') {
      Serial.printf("DUMP %d\n", nlogs);
      for (int i = 0; i < nlogs; ++i) Serial.printf("EP %ld %d %d\n", (long)logs[i].end_step, logs[i].scored, logs[i].conceded);
      Serial.println("DUMP END");
    }
  }
  if (led_off_at && millis() > led_off_at) { led(0, 0, 0); led_off_at = 0; }
  if (finished) { delay(20); return; }

  for (int k = 0; k < 50; ++k) {          // 50 steps between serial checks
    EpisodeLog e;
    bool done = tr->step(&e);
    if (tr->last_reward != 0 && LED_LEVEL > 0) {
      if (tr->last_reward > 0) led(0, LED_LEVEL, 0); else led(LED_LEVEL, 0, 0);
      led_off_at = millis() + 120;
    }
    if (done) {
      if (nlogs < (int)(sizeof(logs) / sizeof(logs[0]))) logs[nlogs++] = e;
      bin_games++; if (e.scored > e.conceded) bin_wins++;
      Serial.printf("EP %ld %d %d\n", (long)e.end_step, e.scored, e.conceded);
    }
    if (tr->t % 10000 == 0) {
      double n = tr->timed_steps ? (double)tr->timed_steps : 1.0;
      Serial.printf("BIN step %ld games %d wins %d | %.0f us/step (game+picture %.0f, choose %.0f, learn %.0f) eps %.3f heap %u\n",
                    tr->t, bin_games, bin_wins, (tr->us_env + tr->us_act + tr->us_learn) / n, tr->us_env / n,
                    tr->us_act / n, tr->us_learn / n, tr->epsilon(), (unsigned)ESP.getFreeHeap());
      tr->reset_timers();
      bin_games = bin_wins = 0;
    }
    if (tr->t >= STEPS) {
      Serial.printf("DONE steps %ld games %d wins %d minutes %.1f\n", tr->t, tr->episodes, tr->wins,
                    (millis() - t_start) / 60000.0);
      finished = true;
      led(0, 0, 0);
      break;
    }
  }
  vTaskDelay(1);                          // let the idle task run
}
