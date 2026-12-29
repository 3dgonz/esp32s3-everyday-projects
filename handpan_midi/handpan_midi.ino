// handpan_midi - a piezo pad handpan that plays as a USB MIDI instrument.
// ESP32-S3 (YD-ESP32-23 N16R8), Arduino-ESP32 core 3.x.
//
// After DIY e-HandPan by Collin, Fourer and Genotelle (HardwareX 29, 2027,
// e00871, doi:10.1016/j.ohx.2026.e00871). Strike detection follows their
// MIT-licensed ESP32 firmware (see pad_detect.h); this sketch is our own,
// with six pads read straight on ADC1 pins instead of through a CD4067
// multiplexer, MIDI only (no I2S sample playback), and the board's single RGB
// LED as a simplified "follow the light" guide.
//
// Board settings (Arduino IDE / arduino-cli):
//   USB Mode: USB-OTG (TinyUSB)        -> MIDI on the port marked USB
//   USB CDC On Boot: Disabled          -> Serial stays on the COM port
//   PSRAM: OPI, Flash: 16MB (not needed by this sketch, but that's the board)
//
// Serial commands on the COM port, 115200 baud:
//   show            settings and hit counts
//   raw             toggle a line of the loudest reading per pad every 100 ms
//   t <pad> <n>     set a pad's threshold (0..4095), saved in flash
//   lo <n>, hi <n>  levels that map to the softest and loudest velocity
//   x <0|1>         crosstalk guard off/on
//   test            play every note once over MIDI, softest to loudest

#include <Arduino.h>
#include <Preferences.h>
#include "USB.h"
#include "USBMIDI.h"
#include "pad_detect.h"

#if ARDUINO_USB_MODE
#error "Set Tools > USB Mode to USB-OTG (TinyUSB)"
#endif

using namespace handpan;

// ---- your pads ---------------------------------------------------------------
// The paper's six-note set: Bb3 Db4 Eb4 Gb4 Ab4 Bb4 (MIDI 58 61 63 66 68 70).
// GPIO4..9 are ADC1 channels 3..8, which keep working with Wi-Fi on.
struct Pad {
  uint8_t pin;
  uint8_t note;
  const char* name;
  uint8_t r, g, b;  // guide colour
};
static const Pad PADS[] = {
    {4, 58, "Bb3", 255, 0, 0},   {5, 61, "Db4", 255, 120, 0}, {6, 63, "Eb4", 255, 255, 0},
    {7, 66, "Gb4", 0, 255, 0},   {8, 68, "Ab4", 0, 80, 255},  {9, 70, "Bb4", 200, 0, 255},
};
static const int PAD_COUNT = sizeof(PADS) / sizeof(PADS[0]);

static const uint8_t MIDI_CHANNEL = 1;
static const uint32_t NOTE_OFF_MS = 35;  // the paper firmware sends Note Off 35 ms later
static const uint8_t LED_PIN = 48;       // onboard WS2812 on the YD-ESP32-23
static const uint8_t LED_LEVEL = 40;     // 0..255; 0 keeps the LED dark

USBMIDI MIDI("3DGo Handpan");
Preferences prefs;
PadDetector det;

static uint32_t noteOffAt[PAD_COUNT];
static uint32_t hits[PAD_COUNT];
static uint16_t rawMax[PAD_COUNT];
static bool rawMode = false;
static uint32_t lastRawPrint = 0, ledOffAt = 0, midiSent = 0, midiFailed = 0;
static int guidePad = -1;  // pad the host asked for, -1 = none
static String line;

static uint8_t scale(uint8_t c) { return (uint16_t)c * LED_LEVEL / 255; }
static void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, scale(r), scale(g), scale(b)); }
static void ledPad(int p) { led(PADS[p].r, PADS[p].g, PADS[p].b); }

static bool sendNote(bool on, uint8_t note, uint8_t vel) {
  // Code Index Number 0x9 / 0x8 for Note On / Note Off, cable 0
  midiEventPacket_t pkt;
  pkt.header = on ? 0x09 : 0x08;
  pkt.byte1 = (on ? 0x90 : 0x80) | ((MIDI_CHANNEL - 1) & 0x0F);
  pkt.byte2 = note & 0x7F;
  pkt.byte3 = vel & 0x7F;
  bool ok = MIDI.writePacket(&pkt);
  ok ? midiSent++ : midiFailed++;
  return ok;
}

static void loadSettings() {
  prefs.begin("handpan", false);
  for (int i = 0; i < PAD_COUNT; i++) {
    char key[4] = {'t', char('0' + i), 0};
    det.threshold[i] = prefs.getUShort(key, 400);
  }
  det.cfg.levelMin = prefs.getUShort("lo", 400);
  det.cfg.levelMax = prefs.getUShort("hi", 2000);
  det.cfg.crosstalkGuard = prefs.getBool("xg", true);
}

static void show() {
  Serial.printf("pads %d, levels %u..%u -> velocity %u..127, follow %lu us x %u, bounce %lu ms, crosstalk guard %s (1/%u within %lu ms)\n",
                PAD_COUNT, det.cfg.levelMin, det.cfg.levelMax, det.cfg.velMin, (unsigned long)det.cfg.followUs,
                det.cfg.maxFollow, (unsigned long)(det.cfg.bounceUs / 1000), det.cfg.crosstalkGuard ? "on" : "off",
                det.cfg.crosstalkRatio, (unsigned long)(det.cfg.crosstalkUs / 1000));
  for (int i = 0; i < PAD_COUNT; i++)
    Serial.printf("  pad %d GPIO%u %s note %u threshold %u hits %lu\n", i, PADS[i].pin, PADS[i].name, PADS[i].note,
                  det.threshold[i], (unsigned long)hits[i]);
  Serial.printf("usb %s, midi sent %lu, not sent %lu, knock-ons dropped %lu\n", USB ? "connected" : "not connected",
                (unsigned long)midiSent, (unsigned long)midiFailed, (unsigned long)det.dropped);
}

static void command(String c) {
  c.trim();
  if (c == "show") return show();
  if (c == "raw") {
    rawMode = !rawMode;
    Serial.printf("raw %s\n", rawMode ? "on" : "off");
    return;
  }
  if (c == "test") {
    for (int i = 0; i < PAD_COUNT; i++) {
      uint8_t v = det.cfg.velMin + (127 - det.cfg.velMin) * i / (PAD_COUNT - 1);
      sendNote(true, PADS[i].note, v);
      ledPad(i);
      delay(250);
      sendNote(false, PADS[i].note, 0);
    }
    led(0, 0, 0);
    Serial.println("test done");
    return;
  }
  int a = -1, b = -1;
  if (sscanf(c.c_str(), "t %d %d", &a, &b) == 2 && a >= 0 && a < PAD_COUNT && b >= 0 && b <= 4095) {
    det.threshold[a] = b;
    char key[4] = {'t', char('0' + a), 0};
    prefs.putUShort(key, b);
    Serial.printf("pad %d threshold %d\n", a, b);
    return;
  }
  if (sscanf(c.c_str(), "lo %d", &a) == 1 && a >= 0 && a < det.cfg.levelMax) {
    det.cfg.levelMin = a;
    prefs.putUShort("lo", a);
    Serial.printf("lo %d\n", a);
    return;
  }
  if (sscanf(c.c_str(), "hi %d", &a) == 1 && a > det.cfg.levelMin && a <= 4095) {
    det.cfg.levelMax = a;
    prefs.putUShort("hi", a);
    Serial.printf("hi %d\n", a);
    return;
  }
  if (sscanf(c.c_str(), "x %d", &a) == 1) {
    det.cfg.crosstalkGuard = a != 0;
    prefs.putBool("xg", det.cfg.crosstalkGuard);
    Serial.printf("crosstalk guard %s\n", det.cfg.crosstalkGuard ? "on" : "off");
    return;
  }
  if (c.length()) Serial.println("commands: show, raw, t <pad> <n>, lo <n>, hi <n>, x <0|1>, test");
}

// Notes coming from the computer light the LED in that pad's colour until
// the pad is struck: a one-LED take on the paper's LED guidance.
static void readMidiIn() {
  midiEventPacket_t pkt;
  while (MIDI.readPacket(&pkt)) {
    uint8_t status = pkt.byte1 & 0xF0;
    if (status == 0x90 && pkt.byte3 > 0) {
      for (int i = 0; i < PAD_COUNT; i++)
        if (PADS[i].note == pkt.byte2) {
          guidePad = i;
          ledPad(i);
          Serial.printf("guide: play %s\n", PADS[i].name);
        }
    }
  }
}

void setup() {
  Serial.begin(115200);
  analogReadResolution(12);
  for (int i = 0; i < PAD_COUNT; i++) {
    pinMode(PADS[i].pin, INPUT);
    analogSetPinAttenuation(PADS[i].pin, ADC_11db);  // about 0..3.1 V full scale
  }
  det.begin(PAD_COUNT);
  loadSettings();
  MIDI.begin();
  USB.begin();
  led(0, 0, 0);
  delay(200);
  Serial.println("\nhandpan_midi ready");
  show();
}

void loop() {
  // One reading per pass. A pad that crossed its threshold is read again
  // every 250 us until its peak has passed (pad_detect.h).
  uint32_t now = micros();
  int p = det.nextPad(now);
  uint16_t v = analogRead(PADS[p].pin);
  det.feed(p, v, now);  // loop-start time, as the paper firmware does
  if (rawMode && v > rawMax[p]) rawMax[p] = v;

  Hit h;
  while (det.pop(&h)) {
    const Pad& pad = PADS[h.pad];
    if (noteOffAt[h.pad]) sendNote(false, pad.note, 0);
    sendNote(true, pad.note, h.velocity);
    noteOffAt[h.pad] = millis() + NOTE_OFF_MS;
    if (noteOffAt[h.pad] == 0) noteOffAt[h.pad] = 1;
    hits[h.pad]++;
    if (guidePad == h.pad) {
      guidePad = -1;
      led(0, 0, 0);
    } else if (guidePad < 0) {
      ledPad(h.pad);
      ledOffAt = millis() + 120;
    }
    Serial.printf("hit pad %u %s peak %u velocity %u in %lu us\n", h.pad, pad.name, h.peak, h.velocity,
                  (unsigned long)(h.sentUs - h.startUs));
  }

  if (det.busy()) return;  // keep following the peak; housekeeping can wait

  uint32_t ms = millis();
  for (int i = 0; i < PAD_COUNT; i++)
    if (noteOffAt[i] && (int32_t)(ms - noteOffAt[i]) >= 0) {
      sendNote(false, PADS[i].note, 0);
      noteOffAt[i] = 0;
    }
  if (ledOffAt && (int32_t)(ms - ledOffAt) >= 0) {
    ledOffAt = 0;
    if (guidePad < 0) led(0, 0, 0);
  }
  readMidiIn();
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      command(line);
      line = "";
    } else if (line.length() < 40) {
      line += ch;
    }
  }
  if (rawMode && ms - lastRawPrint >= 100) {
    lastRawPrint = ms;
    Serial.print("raw");
    for (int i = 0; i < PAD_COUNT; i++) {
      Serial.printf(" %4u", rawMax[i]);
      rawMax[i] = 0;
    }
    Serial.println();
  }
}
