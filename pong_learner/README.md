# pong_learner

An ESP32-S3 learns to play Pong from 32 × 32 pixels, on the board, with no replay buffer. The game, the picture, the neural network (4,539 weights) and the learning all run on the chip; each move is learnt from once and thrown away.

This reproduces the microcontroller experiment (Section 5 and Appendix E.5) of Elsayed, Lupu, Vasan and Mahmood, *Streaming Deep Reinforcement Learning Finally Works*, [arXiv:2410.14606v3](https://arxiv.org/abs/2410.14606). Stream-Q, the StreamingOptimizer, observation normalisation, reward scaling and sparse start are written from the paper's algorithms; tensors, layers and automatic differentiation come from the authors' [TinyRL](https://github.com/mohmdelsayed/TinyRL) library (MIT, commit 82f0774, copied into `src/tinyrl/` with its licence).

Write-up: [3dgo.co.nz/blog/esp32-s3-learns-pong-reinforcement-learning](https://3dgo.co.nz/blog/esp32-s3-learns-pong-reinforcement-learning/)

## Files

| File | What it is |
|---|---|
| `pong_learner.ino` | The sketch: trains for 500,000 moves, prints one line per game (`EP <move> <board points> <opponent points>`) and a summary every 10,000 moves. Serial commands: `s` status, `p` draw the frame, `d` dump every game. LED flashes green / red on each point. |
| `pong_env.h` | Pong on a 42 × 42 arena, area-downsampled to 32 × 32; opponent as in the paper (Gaussian aim noise of 15 px, 5 px dead zone, 0.7 / 0.4 speed). Physics from TinyRL's `pong.h`. |
| `stream_q_paper.h` | Stream-Q with the StreamingOptimizer (paper Algorithms 1, 3, 8–11), plus switches for the ablations. |
| `trainer.h` | The training loop shared by the board and the desktop build. |
| `selftest.h` | Fixed weights and inputs, no random numbers, to compare the board's arithmetic with the desktop's. |
| `host/desktop_run.cpp` | Same loop on a computer: `clang++ -O3 -std=c++17 -o desktop_run desktop_run.cpp`, then `./desktop_run <seed> 500000`. `ABLATE=traces` (or `obs_norm`, `reward_scale`, `sparse_init`, `layer_norm`, `obgd`) switches one part off; `./desktop_run 1 200000 random` plays a random paddle. |
| `host/serial_log.py` | Saves the board's serial output until the run ends (needs pyserial). |
| `host/score.py` | Win rate in the first and last 50,000 moves and per 10,000-move bin, as the paper reports it. |
| `host/summary.py` | Mean, median and range of the last-50,000 win rate over many runs. |
| `results/` | Both board logs, the 20 desktop runs, the ablations and the self-test output from board and desktop. |

## Build

ESP32 Arduino core 3.3.x, board **ESP32S3 Dev Module**, PSRAM **disabled** (faster here), Flash Size 16MB.

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=disabled,PartitionScheme=app3M_fat9M_16MB \
  pong_learner
```

No Wi-Fi and no `secrets.h`.

## Results

Games won in the first and last 50,000 of 500,000 moves:

| Run | First 50,000 | Last 50,000 |
|---|---|---|
| Paper, ESP32-S3-GEEK, mean of 5 (authors' figures) | about 45 % | about 97 % |
| Our board, seed 1 (`results/board_seed1.log`) | 40.8 % | 44.7 % (never took off) |
| Our board, seed 2 (`results/board_seed2.log`) | 40.9 % | 99.1 % |
| Desktop, 20 seeds (`results/desktop/`) | 37.5 % | mean 87.7 %, median 93.1 %, range 39–100 % |

On the board one move takes 20.4 ms (game and picture 1.7 ms, choosing 5.4 ms, learning 13.3 ms), so a run takes 2 h 51 min; free heap stayed at 191,072 bytes. With PSRAM on it was about 26 ms per move.

Ablations, 20 desktop seeds each (`results/ablations/`), mean of the last-50,000 win rate: full recipe 87.7 %, no observation normalisation 91.9 %, no reward scaling 87.8 %, no LayerNorm 72.2 %, dense start 70.0 %, no eligibility traces 63.8 %, ObGD optimizer 48.6 %. `host/summary.py` prints these.

`selftest.h` (build the sketch with `-DSELFTEST=1`, or run `host/desktop_run selftest`) uses fixed weights and inputs. Board and desktop agree to within a few millionths for the first five learning steps and then drift apart, as two desktop builds with different rounding also do: the learning is very sensitive to rounding, so a board run is effectively another random seed.

## Differences from the paper

- Two board runs (YD-ESP32-23, ESP32-S3 N16R8 with PSRAM off) instead of five on a Waveshare ESP32-S3-GEEK.
- The paper's opponent noise, downsampling method and trace-cut timing are described briefly; our choices are listed in the write-up. A random paddle wins 38 % of games against our opponent; the paper's agent wins about 45 % early on.
- The trace is cut when the next move is exploratory, judged against the greedy move picked before the update (as in the authors' public code), not after it.
- No 10,000-frame game limit (the paper plays to 21 points).
