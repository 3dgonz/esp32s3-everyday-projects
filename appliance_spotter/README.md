# appliance_spotter

Which appliance just ran? Edge detection, on/off pairing, 21 features and a Tsetlin Machine on an ESP32-S3, from **one** mains power reading. Reproduces Wu et al., *A Real-Time Tsetlin Machine-based Non-intrusive Load Monitoring System on MCUs* ([arXiv:2608.18780](https://arxiv.org/abs/2608.18780)), with our own code. Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-energy-monitor-appliance-detection-tsetlin/).

| File | What it is |
|---|---|
| `nilm_core.h` | Plain C: steady-state edge detector, pairing (tolerance and score from the paper), the 21 features, booleanisation, Tsetlin Machine inference. Same file on the desktop and the board. |
| `appliance_spotter.ino` | The sketch. `replay` runs REDD house 3 from flash and prints every event with timing; `W <watts>` lines feed it live readings; `bench` times the classifier. |
| `host/get_redd.py` | Downloads the six REDD tables the authors published (not stored here). |
| `host/train.py` | Finds events with `events` (the desktop build of `nilm_core.h`), labels them from REDD's appliance meters, trains the Tsetlin Machines, writes `model_data.h` and `replay_data.h`. |
| `host/events.c` | Desktop twin of the sketch. |
| `host/run_board.py` | Sends the replay or live readings over serial and saves the output. |
| `results/` | Our numbers: training report, detector coverage, board replay and timing, live-mode log. |

## Run it

```bash
cd host
python3 get_redd.py
cc -O2 -ffp-contract=off -o events events.c -lm
python3 train.py            # needs numpy; SEEDS=5 repeats with 5 seeds
cc -O2 -ffp-contract=off -DWITH_MODEL -o events_tm events.c -lm
./events_tm data/b3_mains.f32 > data/host_lines.txt
cd ../..
arduino-cli compile --upload -p <port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB appliance_spotter
```

Open the serial monitor at 115200, type `replay`, and compare the `E ...` lines with `host/data/host_lines.txt`: they should be identical.

## Two models

- **TM2**: fridge vs microwave, for events already known to be one of the two. Trained on REDD houses 1, 2, 4, 5, 6 and tested on house 3: the paper's set-up.
- **TM3**: fridge / microwave / other for every event the detector finds, trained on the first half of house 3 and tested on the second half. A model trained on the other houses scored almost zero on house 3's fridge (see the write-up), so for your own home you'd need labelled events from your own home.

## Our results (house 3)

| | Fridge P / R | Microwave P / R |
|---|---|---|
| Paper, Table II | 0.99 / 0.97 | 0.80 / 0.95 |
| Ours, TM2, mean of 5 seeds | 0.97 / 0.95 | 0.73 / 0.82 |
| Ours, TM3 (every event, own-house training), mean of 5 seeds | 0.91 / 0.78 | 0.73 / 0.08 |

On the board (YD-ESP32-23, ESP32-S3 at 240 MHz), all 949 events from the 242,044-sample replay and all 157 events from 40,000 readings sent live over serial matched the desktop build exactly. A warm classification takes 46 µs to booleanise plus 208 µs (TM2) or 668–1,220 µs (TM3, RAM or flash) for the clauses; during the replay, with the flash cache busy, 1.17 ms (TM2) and 1.67 ms (TM3). The paper reports 0.43 ms on an ESP32. The LED colours were not checked by eye.

Not tested: a real current sensor or meter. The detector expects about one reading every 3 seconds, like REDD.

## Licence

Our code is MIT (see the repository [LICENSE](../LICENSE)). The authors' repository [wuhanstudio/nilm](https://github.com/wuhanstudio/nilm) states no licence, so none of its code is copied here; we followed the method in the paper. REDD: J. Z. Kolter and M. J. Johnson (2011), free for research use; `get_redd.py` downloads it, and the generated `replay_data.h` is not stored.
