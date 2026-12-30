# pendulum_learner

An ESP32-S3 learns the part of the physics you left out. It knows how gravity swings a pendulum but not how friction slows it, so it trains a 354-weight neural network next to the physics equation, from noisy 1 kHz angle and speed readings, until the combined model matches the real swing. Then it reads the friction coefficient back out of the network.

This reproduces the single-pendulum experiment of P. Balamurali and H. Kamireddy, *TinyUDE: Solver-Free Universal Differential Equations on Microcontrollers via Lie-Taylor Jet Matching*, [arXiv:2609.26972](https://arxiv.org/abs/2609.26972) (2026). The paper publishes no code. Everything here is written from its Sections 3.1–3.5, Algorithm 1 and Table 5: Savitzky–Golay derivative estimates with full-rate phase sampling, a 4,096-sample reservoir, Adam with a cosine schedule and weight averaging, the noise estimator, the adaptive filter spacing, the second-order SNR gate and the polynomial-misfit gate. Gradients are written out by hand, with no ODE solver and no autodiff library. Nothing is allocated at run time.

Write-up: [3dgo.co.nz/blog/esp32-s3-learns-physics-pendulum-tinyude](https://3dgo.co.nz/blog/esp32-s3-learns-physics-pendulum-tinyude/)

## Files

| File | What it is |
|---|---|
| `jet_matching.h` | The learner: filters, gates, reservoir, network, analytic gradients (first and second order), Adam, evaluation. Plain C++, `float` on the board, `double` on request. |
| `experiment.h` | The paper's run: a pendulum simulated at 1 kHz with Gaussian noise (g = 9.81, L = 1 m, true damping 0.40, pushed every 8 s), 10 s of calibration, 60 s of data, 8,000 Adam steps. Shared by the board and the desktop. |
| `pendulum_learner.ino` | The sketch. Runs once at start-up, then serial commands: `r` run again with the next seed, `0`–`5` sensor noise in %, `a`/`b`/`c` the paper's cases, `f` push flag on/off. |
| `host/desktop_run.cpp` | Same code on a computer. `clang++ -O2 -std=c++17 -o desktop_run desktop_run.cpp`, then `./desktop_run <seed> <noise %> [A\|B\|C] [updates]`. `NOFLAG=1` turns the push flag off. Built with `-DTUDE_REAL=double`, `./desktop_run gradcheck` checks the hand-written gradients against finite differences in 32 random cases. |
| `host/sweep.sh` | Every desktop run behind the table below (build `desktop_run` and, with `-DTUDE_RESERVOIR=2048`, `desktop_run_b2048` first). |
| `results/` | The sweep output and the emulator log. |

## Build

ESP32 Arduino core 3.3.x, board **ESP32S3 Dev Module**, Flash Size 16MB. PSRAM is not needed (the learner is 114 KB of internal RAM).

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB \
  pendulum_learner
```

No Wi-Fi, no `secrets.h`. Open the serial monitor at 115200.

## Results

Desktop, `float`, mean of seeds 1–3, case A (damping left out of the physics). "Visited" is the field error on the grid points the pendulum actually passed through; "all" is the whole 41 × 41 rectangle. The paper's numbers are its Table 2 (3 seeds, its own domain).

| Noise | Ours, visited | Ours, all | Ours, damping | Paper, field error | Paper, damping |
|---|---|---|---|---|---|
| 0 % | 0.0003 | 0.0015 | 0.400 | 0.00068 | 0.399 |
| 0.1 % | 0.0012 | 0.0023 | 0.399 | 0.00223 | 0.394 |
| 0.5 % | 0.0021 | 0.0037 | 0.397 | 0.00155 | 0.398 |
| 1 % | 0.0032 | 0.0049 | 0.393–0.395 | 0.00218 | 0.397 |
| 2 % | 0.0040 | 0.0065 | 0.391–0.400 | 0.00266 | 0.395 |
| 5 % | 0.0063 | 0.0106 | 0.382–0.393 | 0.00642 | 0.388 |

At 1 % noise, case B (damping known, gravity 10 % low) leaves a residual damping of −0.002 to 0.007 (paper −0.001) and case C gives 0.391–0.402 (paper 0.387). With the reservoir cut to 2,048, as the paper had to on its ESP32: 0.0026 visited, damping 0.398–0.399.

In the emulator ([esp32sim](https://github.com/mikroverk/esp32sim) main-724394f, ESP32-S3 N16R8) the sketch printed the same numbers as the desktop `float` build for seed 1 at 1 % (0.0052 / 0.0033 / 0.395), and within 0.0001 for seed 2 at 5 % in case B. **Not yet run on a real board**, so there is no real timing; the emulator does not keep real time.

## Where we differ from the paper

- **Pushes.** The paper re-excites its pendulum with "periodic random re-excitation forces" and does not say how. Ours is pushed every 8 s by an instant change of speed to a random swing of 0.5–1.3 rad. At 5 % noise the polynomial-misfit gate cannot see these jumps, and without help the results fall apart (field error 0.085, damping 0.311–0.462). So the simulated pusher reports each push and the learner skips the windows that contain it (`Learner::disturbance()`, on by default, `f` / `NOFLAG=1` to switch off). At 1 % the gate alone is enough (0.0029 visited with the flag off).
- **Gate history.** "Median over recent windows" is 256 windows here, refreshed every 32. With 64, the run of consecutive windows that straddle one push filled the history and the gate stopped rejecting them.
- **Calibration.** 10 s at tap spacing 40 before the 60 s of data. The quality gate also screens calibration windows (3 × median, no floor), and the filtered-noise share is subtracted from the derivative scales before the time scale ω_c is worked out. Without this our ω_c came out 15 rad/s instead of about 2.9.
- **Unstated details we chose:** Xavier-uniform weights, mean of the two channels' relative noise, ω_c as the ratio of the norms of s₂ and s₁, the field-error grid spanning the largest |θ| and |ω| in the reservoir.

## Licence

MIT, as the rest of this repository. The method is the paper's; read it for the derivations.
