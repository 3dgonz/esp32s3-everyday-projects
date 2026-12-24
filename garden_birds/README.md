# garden_birds

Names New Zealand garden birds from their calls on the ESP32-S3 itself: tūī, bellbird (korimako), fantail (pīwakawaka), silvereye (tauhou), grey warbler (riroriro), morepork (ruru), blackbird, song thrush, house sparrow and chaffinch, plus a "noise" class. No Wi-Fi, no cloud, no audio stored.

It reproduces the classifier of Pyck, Cappelle, De Strycker and Van der Perre, *A Solar-Powered TinyML Node for Multi-Species Bird Call Classification over LoRaWAN* ([arXiv:2612.26533](https://arxiv.org/abs/2612.26533), 2026): a PCEN mel front-end and a 46.8k-parameter INT8 depthwise-separable CNN on 3 s clips. Their code isn't published, so this is our own code, retrained on NZ recordings. Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-bird-call-identifier-nz/).

| File | What it is |
|---|---|
| `garden_birds.ino` | The sketch: self-test on start-up, then listens on an INMP441 I2S microphone, catches a 3 s clip when the sound jumps above the background, names the bird on the serial monitor and flashes the LED. |
| `bird_frontend.h` | Plain C front-end: pre-emphasis, Butterworth band-pass 200–7600 Hz, 512-point FFT, 64 mel bands, PCEN. Same file on the desktop and the board. |
| `bird_model.h` | Plain C INT8 network (no TensorFlow Lite): 3x3 conv, five separable convs, average pooling, dense. Bit-exact with the Python integer reference. |
| `model_data.h` | Generated weights (45.6 kB of weights and biases) and front-end constants. |
| `test_clips.h` | One 3 s test clip per class (not used in training) with the desktop's answers, for the self-test. |
| `host/` | The training pipeline (below) and `check_c.c` / `check_c.py`, which compare the C code with Python. |
| `results/` | Our test-set numbers, the C-vs-Python check and the emulator log. |
| `ATTRIBUTION.csv` | The 835 iNaturalist recordings used (CC0 and CC BY), with recordists. |

## Wiring

| INMP441 | ESP32-S3 |
|---|---|
| VDD | 3V3 |
| GND | GND |
| L/R | GND (left channel) |
| SCK | GPIO5 |
| WS | GPIO6 |
| SD | GPIO4 |

## Build

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB \
  garden_birds
```

Needs the 8 MB PSRAM. Serial monitor at 115200: the self-test prints each clip and `SELFTEST done: same top class as desktop 11/11`. Type `t` to run it again. With a microphone you'll see lines like `BIRD tui 0.93 (...)` or `skip noise 0.61 (...)`. A species is only reported at 70 % confidence or more, as in the paper.

## Retrain

In an empty data folder, with Python 3.11 and `numpy scipy torch soundfile pandas birdnet` installed, and `ffmpeg`:

```bash
python ../garden_birds/host/fetch_meta.py meta.json      # iNaturalist sound list, NZ, research grade
python ../garden_birds/host/download.py                  # CC0 / CC BY only, 16 kHz mono, first 60 s
python ../garden_birds/host/bn_label.py                  # BirdNET 3.0 scores every 3 s window (1 s stride)
cd ../garden_birds/host
python make_dataset.py <data folder>                     # BirdNET >= 0.8 -> species, all < 0.1 -> noise
python train.py <data folder> 1 2                        # width x1, seed 2
python quantize.py <data folder> 1 2                     # writes ../model_data.h
cp <data folder>/qmodel_x1_s2.pkl <data folder>/qmodel_deploy.pkl
python evaluate.py <data folder> 1 2
python make_test_clips.py <data folder>                  # writes ../test_clips.h
python check_c.py <data folder>                          # C front-end + model vs Python
```

`sweep.sh` repeats the paper's width comparison (x0.5, x1, x2) with three seeds. To add a species, add it to `SPECIES` in `fetch_meta.py` and `download.py`, `SP` in `bn_label.py`, and `CLASSES` / `SCI` in `make_dataset.py`, then rerun everything.

## Our results

Test split: 105 recordings (1,029 frames), kept apart by iNaturalist observation.

| | Paper (18 species, Belgium) | Ours (10 NZ species) |
|---|---|---|
| Training data | 4,955 Xeno-canto recordings, 70k frames | 835 iNaturalist recordings (744 with usable frames), 6.7k frames |
| Frame accuracy, float / INT8 | 89.3 % / 87.2 % | 78.2 % / 78.4 % |
| Macro F1 | 90.5 % | 71.3 % |
| Bird recordings right (frames averaged) | 96.1 % (516/537) | 75.0 % (57/76) |
| Noise frames called a bird | 21.2 % | 20.3 % |
| Bird frames called noise | 3.6 % | 10.1 % |
| Right when the averaged answer is >= 70 % | 96.7 % | 96.0 % (75 of 142 groups pass) |

Width check (mean of three seeds, `results/widths.txt`): x1 (44.6k parameters with our 11 classes) 77.1 % frame accuracy, x0.5 72.6 %. The paper also lost 4–5 points by halving the width. We stopped the x2 runs: they ran our 16 GB Mac out of memory.

Most mix-ups are with the noise class, and tūī with bellbird (they're related honeyeaters and tūī copy other birds). Song thrush is the weakest class (54 % of frames).

C vs Python on 450 test clips: the INT8 network gave bit-identical logits on the same input in 450/450; with the C front-end, the top class matched in 449/450 (tiny float differences in the FFT change a few input values by one step).

## Not tested

**Not run on a board yet**: our bench board was in use by another project that day, so the sketch ran in the [esp32sim](https://github.com/mikroverk/esp32sim) emulator (see `../emulator`), where the self-test gave the same top class as the desktop for all 11 clips. Emulator timings are not real board timings and are not quoted. The microphone, the trigger and the LED have not been tried. The test results above are on held-out iNaturalist recordings, not on birds in a real garden.

## Licence

Our code is MIT (see the repository [LICENSE](../LICENSE)). The network was trained on, and `test_clips.h` contains short resampled excerpts of, iNaturalist recordings under CC0 and CC BY 4.0; the recordists are credited in `ATTRIBUTION.csv`. Frame labels came from [BirdNET](https://github.com/birdnet-team/birdnet) 3.0 (code MIT, model Apache-2.0), which is not stored here.
