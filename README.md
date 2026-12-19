# ESP32-S3 everyday projects

Seventeen small projects for an ESP32-S3 board with an onboard RGB LED, a USB-C cable and Wi-Fi. Almost all need no extra parts (the quake light needs a small accelerometer, and the shopping list can add a cheap OLED). Each sketch shows its state on the board's LED; most also serve a phone page on your network.

| Sketch | What it does | Write-up |
|---|---|---|
| [`washing_light`](washing_light/washing_light.ino) | Green / amber / red verdict on whether to hang the washing out, from the Open-Meteo forecast. Flashing blue means bring it in now. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-washing-line-weather-light/) |
| [`bin_night`](bin_night/bin_night.ino) | Lights up the afternoon before collection in the colour of the bin that goes out, including fortnightly recycling. Press BOOT or tap the page to clear. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-bin-day-reminder-light/) |
| [`outage_logger`](outage_logger/outage_logger.ino) | Checks the router and the internet every 20 seconds and logs every outage and power cut with start time and length. CSV export for your ISP. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-internet-outage-logger/) |
| [`uv_light`](uv_light/uv_light.ino) | Shows the UV index in the standard colours, stays dark below UV 3, and lists today's sun-protection window. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-uv-index-sunscreen-light/) |
| [`wake_pc`](wake_pc/wake_pc.ino) | Wake-on-LAN button for your home PCs from a phone page or the BOOT button, with an awake/asleep check. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-wake-on-lan-phone-button/) |
| [`csi_presence`](csi_presence/csi_presence.ino) | Wi-Fi motion sensor with no sensor: reads the router's Channel State Information (CSI) and lights red when someone moves nearby. Rolling-variance method after Gad et al. (2026). No phone page; results on the LED and the serial plotter. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-wifi-csi-presence-sensing/) |
| [`fridge_list`](fridge_list/fridge_list.ino) | Shared shopping list for the fridge: add items from any phone, see them on an optional 0.96" SSD1306 OLED. LED amber while there's something to buy. Saved in flash. Needs the U8g2 library. Idea from the PaperMono Shopping List project. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-fridge-shopping-list-oled/) |
| [`tiny_stories`](tiny_stories/tiny_stories.ino) | A 260K-parameter language model that writes children's stories on the board itself, no Wi-Fi or cloud. Runs Andrej Karpathy's stories260K checkpoint (trained on the TinyStories dataset of Eldan & Li, 2023) with code adapted from llama2.c. Needs the 8 MB PSRAM. Run `python3 make_model_h.py` in the sketch folder first to download the weights; no `secrets.h` needed. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-tinystories-language-model/) |
| [`simd_pixels`](simd_pixels/simd_pixels.ino) | First steps with the ESP32-S3's 128-bit SIMD (PIE) instructions: threshold, brighten and frame-difference loops in assembly that handle 16 pixels at a time, with a self-test against plain C and a benchmark. No Wi-Fi, no `secrets.h`, no camera. Idea and the unsigned-compare trick from shraiwi's [SIMD FAST corner detector](https://shraiwi.com/blog/simd-fast-esp32s3/). | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-simd-assembly-fast-image-processing/) |
| [`train_on_board`](train_on_board/train_on_board.ino) | Trains a 20,595-weight image classifier on the board itself: backpropagation and Adam in plain C++, 81 photos stored in flash, about 111 s per 20-epoch run on our board. Weights are saved to the FAT partition. Reproduces the training part of J. Ellis, *On-Device Vision Training, Deployment, and Inference on a Thumb-Sized Microcontroller* (arXiv:2604.23012). Needs the 8 MB PSRAM. No Wi-Fi, no `secrets.h`, no camera. `host/` builds the same network on a desktop to check the numbers. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-on-device-cnn-training/) |
| [`night_sky`](night_sky/night_sky.ino) | Tonight's sky on the LED: green when the forecast has 3 clear hours in a row inside astronomical darkness, warm white when a bright Moon is up, pulsing pink when NOAA's OVATION aurora forecast is high towards the pole and the sky is clear. Cloud from Open-Meteo; Sun and Moon worked out on the board. The go rule follows the defaults of the [Nightwatch](https://github.com/rsutcliffe/nightwatch) app. **Compiled for the board but not yet run on one**; `host/` checks the maths and the forecast reader on a desktop against PyEphem. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-stargazing-aurora-alert-light/) |
| [`pqc_tls_bench`](pqc_tls_bench/pqc_tls_bench.ino) | Times post-quantum TLS 1.3 handshakes (ML-KEM, the X25519MLKEM768 hybrid, ML-DSA certificates) against classical ones with wolfSSL and an OpenSSL test server on your own network, with heap and bytes-on-the-wire figures. After Gillot, Buchanan and Turino (QSIoT 2026). Needs the wolfssl library. Full 36-combination results from our board are in the folder. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-post-quantum-tls-ml-kem/) |
| [`dns_adblock`](dns_adblock/dns_adblock.ino) | DNS ad blocker for your Wi-Fi, a small Pi-hole style sinkhole: about 92,000 ad and tracker names from the StevenBlack hosts list, downloaded by the board itself and held in PSRAM as sorted 64-bit hashes. Blocked names get `0.0.0.0`, the rest go to a public resolver. Page with stats, pause and an "is it blocked?" box. Needs the 8 MB PSRAM. Idea from [esp32-c3-adblock](https://github.com/M-Abozaid/esp32-c3-adblock). `host/` has the desktop checks. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-dns-ad-blocker-pi-hole-alternative/) |
| [`talking_board`](talking_board/talking_board.ino) | Neural text-to-speech on the board, no cloud: runs the 26,435-weight `en-hfc-26k` voice from [sanoTTS](https://github.com/Ampixa/sanoTTS) and returns 24 kHz speech as a WAV over Wi-Fi, or plays it through an optional MAX98357A I2S amplifier. Built-in phrases on a phone page; `host/say.py` sends any text (the text-to-phoneme step runs on the computer). Needs the SanoTTS Arduino library and the 8 MB PSRAM. After A. Thapa, *sanoTTS* (arXiv:2608.21378). `host/check.py` compares the board's audio with the desktop reference. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-offline-text-to-speech-sanotts/) |
| [`plane_light`](plane_light/plane_light.ino) | Amber when a plane is about to pass over your house (up to 90 s ahead), green when it's there. Reads live ADS-B positions from [adsb.fi](https://adsb.fi/) (personal, non-commercial use) and works out on the board whether each plane will climb past 30 degrees above your horizon. Phone page with a small map. **Compiled for the board but not yet run on one**; `host/` checks the geometry and replays recorded traffic on a desktop. Idea from [ESP32 Plane Radar](https://github.com/MatixYo/ESP32-Plane-Radar). | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-plane-overhead-alert-light/) |
| [`quake_light`](quake_light/quake_light.ino) | Tells an earthquake from a bump in the house with an LSM6DSOX or MPU-6050 accelerometer, and estimates the shaking (MMI) at your place. Not an early warning. Has a real GeoNet recording built in to test with. Method from Won et al., *BLESeis* (Sensors 2020), with the settings reworked against 1,360 New Zealand quake recordings and 372 hours of real background. **Compiled for the board but not yet run on one**; `host/` has the desktop tests. | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-earthquake-detector-accelerometer/) |
| [`board_check`](board_check/board_check.ino) | First sketch for a new board: checks flash and PSRAM size, joins Wi-Fi, gets the time, serves a page and counts BOOT presses in flash. Also the example for testing without a board, below. **Run in an emulator, not yet on a board.** | [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-emulator-test-code-without-board/) |

Each write-up explains the settings to change (location, bin days, PC MAC addresses) and how we tested the sketch.

## Hardware

Tested on a YD-ESP32-23 style ESP32-S3 N16R8 board (16 MB flash, 8 MB PSRAM, RGB LED on GPIO48, BOOT button on GPIO0). Other ESP32-S3 boards work if you change `LED_PIN` / `BUTTON_PIN` at the top of the sketch.

## Build

- Arduino IDE 2 or `arduino-cli`, ESP32 Arduino core 3.3.x, ArduinoJson 7 (U8g2 for `fridge_list`).
- Board: **ESP32S3 Dev Module**, Flash Size 16MB, PSRAM OPI, Partition Scheme "16M Flash (3MB APP/9.9MB FATFS)".
- Copy [`secrets.example.h`](secrets.example.h) into the sketch folder as `secrets.h` and fill in your Wi-Fi name and password.

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB \
  washing_light
```

Then open `http://<sketch-name>.local/` on your phone (for example `http://washing-light.local/`), or the IP address printed on the serial monitor at 115200 baud.

## Test without a board

[`emulator/sim.py`](emulator/) builds a sketch, boots it on an emulated ESP32-S3 with [esp32sim](https://github.com/mikroverk/esp32sim), presses buttons, loads its web page and checks the output.

## Licence

MIT. See [LICENSE](LICENSE). `tiny_stories` includes code adapted from [llama2.c](https://github.com/karpathy/llama2.c) (Copyright (c) 2023 Andrej Karpathy, MIT); its model weights are downloaded from [karpathy/tinyllamas](https://huggingface.co/karpathy/tinyllamas) (MIT) and are not stored in this repository. `train_on_board/dataset.h` holds 90 photos from "Dataset B" of [webmcu-ai/on-device-vision-ai](https://github.com/webmcu-ai/on-device-vision-ai) (Copyright (c) 2026 Jeremy Ellis, MIT), shrunk to 64 x 64; the network code is our own rewrite of the method in that paper. `talking_board` calls the [SanoTTS](https://github.com/Ampixa/sanoTTS) Arduino library (GPL-3.0-or-later as a package, MIT runtime), which is not stored in this repository; see that folder's README. `quake_light/demo_quake.h` is a short recording from [GeoNet](https://www.geonet.org.nz/data) (CC BY 3.0 NZ).
