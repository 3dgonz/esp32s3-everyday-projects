// rls_traffic.ino - train and run a traffic forecaster on an ESP32-S3.
// Board: YD-ESP32-23 (ESP32-S3 N16R8). Arduino-ESP32 core 3.x.
// Reproduces the embedded part of Purini et al. (2026), arXiv:2606.17613:
// per-sensor Ridge regression with horizon-aligned daily/weekly lags, then
// Recursive Least Squares updates as each new reading arrives.
//
// flow_data.h holds the series to replay. It is generated, not stored in the repository:
//   tools/make_flow_header.py     one PEMS08 traffic detector (17,856 five-minute counts)
//   tools/make_nz_grid_header.py  NZ national generation, 2025 (17,520 half-hours)
#include <Arduino.h>
#include <esp_timer.h>
#define RR_NOW_US() esp_timer_get_time()
#include "rr_eval.h"
#include "flow_data.h"  // FLOW[FLOW_N], FLOW_DAY, FLOW_WEEK, FLOW_LABEL

#define LED_PIN 48         // on-board WS2812 RGB LED
#define LED_LEVEL 0        // 0 = keep the LED dark (night-time testing)

static RrModel model;      // ~36 KB: weights, P matrices, scaling
static RrScratch scratch;  // ~11 KB: only used while training
static RrReport report;

static void print_report(const char *label) {
  Serial.printf("\n== %s (%s, d=%d, lambda=%.4f) ==\n", label, FLOW_LABEL, RR_D, model.lambda);
  if (report.train_rc) { Serial.printf("train failed rc=%d\n", report.train_rc); return; }
  Serial.printf("train_ms %.1f\n", report.train_us / 1000.0);
  Serial.printf("step_us avg %.1f max %lld over %ld steps\n",
                (double)report.step_us_total / report.steps, report.step_us_max, report.steps);
  Serial.printf("val  MAE %.3f RMSE %.3f MAPE %.3f%% n=%ld\n", rr_mae(&report.val),
                rr_rmse(&report.val), rr_mape(&report.val), report.val.n);
  Serial.printf("test MAE %.3f RMSE %.3f MAPE %.3f%% n=%ld\n", rr_mae(&report.test),
                rr_rmse(&report.test), rr_mape(&report.test), report.test.n);
  Serial.printf("test pred_sum %.4f\n", report.test.pred_sum);
  Serial.print("first_test_pred");
  for (int i = 0; i < RR_H; i++) Serial.printf(" %.4f", report.first_test_pred[i]);
  Serial.println();
}

void setup() {
  Serial.begin(115200);
  rgbLedWrite(LED_PIN, 0, 0, 0);
  delay(1500);
  Serial.printf("\nrls_traffic: %d readings, model %u B, scratch %u B, free heap %u B\n",
                FLOW_N, (unsigned)sizeof(model), (unsigned)sizeof(scratch),
                (unsigned)ESP.getFreeHeap());
  model.day = FLOW_DAY;    // steps per day: 288 for 5-minute data, 48 for half-hourly
  model.week = FLOW_WEEK;  // steps per week: 2016 or 336
  model.alpha = 1.0f;

  // lambda = 0 means static ridge (no online updates); then RLS with three forgetting factors.
  const float lambdas[] = {0.0f, 0.998f, 0.999f, 0.9995f};
  for (float lam : lambdas) {
    model.lambda = lam;
    rr_run(&model, &scratch, FLOW, FLOW_N, &report);
    print_report(lam == 0.0f ? "static ridge (no updates)" : "RLS");
  }
  Serial.printf("\nstack high-water mark %u B free\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
  Serial.println("done");
}

void loop() {
  // On a live device this is where each new reading would arrive (every 5 or 30 minutes):
  // append it to the ring buffer, call rr_update() for each horizon, then rr_predict().
  delay(1000);
}
