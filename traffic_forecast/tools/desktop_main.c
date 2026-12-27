// Desktop build of the same forecaster, for checking results without a board.
// cc -O2 -I.. desktop_main.c -lm -o rr_desktop && ./rr_desktop
#include <stdio.h>
#include "rr_eval.h"
#include "flow_data.h"

static RrModel model;
static RrScratch scratch;
static RrReport r;

int main(void) {
  model.day = FLOW_DAY; model.week = FLOW_WEEK; model.alpha = 1.0f;
  const float lambdas[] = {0.0f, 0.998f, 0.999f, 0.9995f};
  for (int k = 0; k < 4; k++) {
    model.lambda = lambdas[k];
    rr_run(&model, &scratch, FLOW, FLOW_N, &r);
    printf("%s d=%d lambda=%.4f rc=%d train_ms %.1f step_us %.2f\n", FLOW_LABEL, RR_D,
           model.lambda, r.train_rc, r.train_us / 1000.0, (double)r.step_us_total / r.steps);
    printf("  val  MAE %.3f RMSE %.3f MAPE %.3f%%\n", rr_mae(&r.val), rr_rmse(&r.val), rr_mape(&r.val));
    printf("  test MAE %.3f RMSE %.3f MAPE %.3f%% n=%ld pred_sum %.4f\n", rr_mae(&r.test),
           rr_rmse(&r.test), rr_mape(&r.test), r.test.n, r.test.pred_sum);
    printf("  first_test_pred");
    for (int i = 0; i < RR_H; i++) printf(" %.4f", r.first_test_pred[i]);
    printf("\n");
  }
  return 0;
}
