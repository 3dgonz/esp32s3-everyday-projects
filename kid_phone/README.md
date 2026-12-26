# kid_phone: helpers for a toddler phone that only calls family

[kid-phone](https://github.com/AllanBinder/kid-phone) (Apache-2.0, by Allan Binder) turns an ESP32-S3 N16R8 board, a USB retro telephone handset and a few arcade buttons into a phone for small children: pick up the handset, press the button with Nana's name on it, and it calls Nana over Wi-Fi through the parent's own Twilio account. It can only call the numbers the parent saved. The firmware itself is not included here; get it from that project (its browser installer needs no tools).

Write-up: [3dgo.co.nz](https://3dgo.co.nz/blog/esp32-s3-toddler-phone-calls-family/).

| Folder | What it is |
|---|---|
| [`kid_phone_check`](kid_phone_check/kid_phone_check.ino) | Arduino sketch to test your soldering before you install kid-phone: checks for a 16 MB board, flags buttons that read "pressed" on their own (a short or a wrong pin), lights each lamp in turn, then lights a button's own lamp while you hold it and prints `ALL BUTTONS OK` once all four have worked. Uses kid-phone's default wiring (buttons GPIO 4-7 to GND, lamps GPIO 15-18 through 330 ohm). No Wi-Fi, no `secrets.h`. |
| [`emulator/kp_emu.py`](emulator/kp_emu.py) | Runs the kid-phone firmware in the [esp32sim](https://github.com/mikroverk/esp32sim) emulator and walks through a parent's setup: Wi-Fi, setup page, a local number without `+64` refused, bedtime in New Zealand time, button presses at bedtime, the BOOT button, a call before Twilio is set up, and Twilio setup with a made-up Account SID (Twilio refuses it). |
| [`emulator/emulator-usb.patch`](emulator/emulator-usb.patch) | Leaves the USB handset driver out of an emulator build: esp32sim has no USB-OTG controller, and the driver stops the firmware at start-up without one. Don't use it for a real phone. |

## Build kid_phone_check

Arduino IDE 2 or `arduino-cli`, ESP32 Arduino core 3.3.x, board **ESP32S3 Dev Module**, Flash Size 16MB, PSRAM OPI.

```bash
arduino-cli compile --upload -p <your-port> \
  --fqbn esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi \
  kid_phone_check
```

Open the serial monitor at 115200 baud, watch the lamp test, press each button. Type `t` to repeat the lamp test.

## Run the firmware in the emulator

1. Build kid-phone 0.9.0 with ESP-IDF 5.5 and the patch. The project builds with PlatformIO; for plain `idf.py`, link `main` to `src` first:
   ```bash
   git clone https://github.com/AllanBinder/kid-phone && cd kid-phone
   git checkout 2e3c6c6          # release 0.9.0
   patch -p1 < ../emulator/emulator-usb.patch
   ln -s src main
   idf.py set-target esp32s3 && idf.py build
   ```
2. Make the Wi-Fi settings image (the emulator's made-up network, not a real one):
   ```bash
   python $IDF_PATH/components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py generate wifi_nvs.csv nvs.bin 0x6000
   ```
3. Unpack esp32sim 0.4.0, fetch its ROMs (`tools/fetch-rom-elfs.sh roms`), `export ESP32SIM_DIR=/path/to/esp32sim`, then:
   ```bash
   python3 kp_emu.py ../kid-phone/build nvs.bin out
   ```
   Add `--no-twilio` to skip the last step, which sends a made-up Account SID to `api.twilio.com`.

It writes `console.log`, `flash.bin` and `result.json` to `out/`.

## Our results (27 December 2026)

kid-phone 0.9.0 (commit `2e3c6c6`) built with ESP-IDF 5.5.4: app image 11.35 MB, in a 16 MB partition (the spoken prompts in nine languages take most of it, which is why 8 MB boards no longer fit). esp32sim 0.4.0 on a Mac. **Emulator only, not yet on a real board or with a handset.**

- Joined the emulated Wi-Fi about 7 s after power-on; setup page "Kid Phone Setup" (about 100 KB) served on port 80.
- A number typed as `021 000 0001` was refused with "write the phone number in international format"; people can't be saved until Twilio is connected ("Connect to Twilio first").
- Bedtime 19:30 to 07:00, Pacific/Auckland: saved without a token; once the clock had synced (about 00:25 New Zealand time) it showed as active, and presses on buttons 1-3 each gave "It's sleep time" plus the busy tone (the prompt was dropped because no earpiece was connected).
- BOOT held for 2.5 s and let go: no reset, settings kept.
- A call from the page before setup: "The phone is not ready to call yet."
- Twilio setup with a made-up Account SID: Twilio answered 401, the page showed "Twilio did not accept the Account SID and Auth Token" with a hint where to copy them from. Nothing was created.

Not tested: the browser installer and Improv Wi-Fi setup (esp32sim scripts can't send its binary packets), a real Twilio account and real calls, the USB handset, the lamps and RGB LED colours, the ringer, incoming calls and secret messages.

`kid_phone_check` was run in the same emulator: lamp test, presses on all four buttons (`ALL BUTTONS OK`), and a button held to GND at power-on (flagged as stuck).
