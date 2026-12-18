// Talking board: neural text-to-speech that runs on an ESP32-S3, no cloud.
// The voice is sanoTTS "en-hfc-26k": 26,435 weights, 53 KB, compiled into the sketch.
// The board turns phoneme ids into 24 kHz speech, hands it to you as a WAV file over
// Wi-Fi and, if you wire up an I2S amplifier (MAX98357A), says it out loud.
//
//   http://talker.local/              page with a button for each built-in phrase
//   GET  /phrase?n=2                  say built-in phrase 2, returns the WAV
//   POST /say  (body: phoneme ids)    say anything; host/say.py makes the ids from text
//   GET  /status                      JSON: timing of the last sentence
//   add &quiet=1 to get the WAV without playing it on the speaker
//
// Text is turned into phoneme ids on a computer, not on the board: built-in phrases are
// in phrases.h (made with sanoTTS's gen_tiny_phrases.py), anything else comes from say.py.
// LED: green = ready, blue = working out the speech, purple = speaking, red = error.
//
// Needs the SanoTTS Arduino library 0.2.0+ (https://github.com/Ampixa/sanoTTS, folder
// arduino/). The runtime (snt_tiny.c) is MIT; see the README here for the voice's terms.
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ESP_I2S.h>
#include <SanoTTSTiny.h>
#include <voices/en_hfc_26k.h>
#include "phrases.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"
#endif

// ---- settings ----
const char* HOSTNAME = "talker";       // http://talker.local/
const int LED_PIN = 48;
const bool USE_SPEAKER = true;         // false if no I2S amplifier is connected
const int I2S_BCLK = 5, I2S_LRC = 6, I2S_DIN = 7;  // MAX98357A pins BCLK, LRC, DIN
const float VOLUME = 0.6f;             // 0.0 to 1.0, speaker only (the WAV is full level)
const float SPEED = 1.0f;              // above 1 is slower, below 1 is faster
const int MAX_SECONDS = 30;            // longest clip; 48 KB of PSRAM per second
const int GAP_MS = 250;                // pause between sentences
const bool ARENA_IN_PSRAM = false;     // true only to see how much slower PSRAM is

const int RATE = 24000;
const size_t ARENA_BYTES = 64 * 1024;  // working memory: about 230 phonemes per sentence
static uint8_t arenaInternal[ARENA_BYTES] __attribute__((aligned(16)));

SanoTTSTiny tts;
WebServer server(80);
I2SClass i2s;
bool speakerOk = false;

int16_t* clip = nullptr;               // the last thing said, in PSRAM
size_t clipCap = 0, clipLen = 0;       // in samples
size_t playPos = 0; bool playing = false;
struct { int ids, frames; float audioS, ms; char error[48]; } last = {0, 0, 0, 0, ""};

void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(LED_PIN, r, g, b); }

// ---- built-in phrases: phrases.h lists sentences; a phrase is one or more of them ----
int phraseStart[TINY_SENTENCE_COUNT], phraseCount = 0;
void indexPhrases() {
  for (int i = 0; i < TINY_SENTENCE_COUNT; i++)
    if (TINY_SENTENCES[i].sentence == 0) phraseStart[phraseCount++] = i;
}
int phraseEnd(int p) { return p + 1 < phraseCount ? phraseStart[p + 1] : TINY_SENTENCE_COUNT; }

// ---- speech ----
int sink(const float* pcm, int n, void*) {
  for (int i = 0; i < n && clipLen < clipCap; i++) {
    float v = pcm[i] < -1 ? -1 : pcm[i] > 1 ? 1 : pcm[i];
    clip[clipLen++] = (int16_t)lrintf(v * 32767.0f);
  }
  return clipLen >= clipCap;           // non-zero stops the voice: the clip is full
}

// Adds one sentence to the clip. Returns 0 or a negative sanoTTS error code.
int addSentence(const int32_t* ids, int n) {
  snt_tiny_stats st;
  uint32_t t0 = micros();
  int rc = tts.synthesize(ids, n, sink, nullptr, &st);
  float ms = (micros() - t0) / 1000.0f;
  if (rc != 0) { snprintf(last.error, sizeof last.error, "%s", SanoTTSTiny::errorString(rc)); return rc; }
  last.ids += n; last.frames += st.frames; last.ms += ms; last.audioS += (float)st.samples / RATE;
  Serial.printf("  %d ids -> %d frames, %.2f s of speech in %.0f ms, RTF %.3f, arena %u B\n",
                n, st.frames, (float)st.samples / RATE, ms, ms / 1000.0f / ((float)st.samples / RATE),
                (unsigned)st.arena_peak);
  return 0;
}
void addGap() {
  for (int i = 0; i < RATE * GAP_MS / 1000 && clipLen < clipCap; i++) clip[clipLen++] = 0;
}
void startClip() {
  playing = false; clipLen = 0; last = {0, 0, 0, 0, ""};
  led(0, 0, 40);
}
void finishClip(bool ok, bool quiet) {
  if (ok && speakerOk && !quiet) { playPos = 0; playing = true; led(30, 0, 40); }
  else led(ok ? 0 : 40, ok ? 40 : 0, 0);
}
// Feeds the speaker a little at a time so the web server keeps answering.
void pumpSpeaker() {
  if (!playing) return;
  static int16_t buf[512];
  size_t n = min((size_t)512, clipLen - playPos);
  for (size_t i = 0; i < n; i++) buf[i] = (int16_t)(clip[playPos + i] * VOLUME);
  i2s.write((const uint8_t*)buf, n * 2);
  playPos += n;
  if (playPos >= clipLen) { playing = false; led(0, 40, 0); }
}

// ---- web ----
void sendWav() {
  uint32_t bytes = clipLen * 2;
  uint8_t h[44] = {'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
                   0,0,0,0,0,0,0,0,2,0,16,0,'d','a','t','a',0,0,0,0};
  uint32_t riff = 36 + bytes, rate = RATE, byteRate = RATE * 2;
  memcpy(h + 4, &riff, 4); memcpy(h + 24, &rate, 4); memcpy(h + 28, &byteRate, 4); memcpy(h + 40, &bytes, 4);
  server.sendHeader("X-Synth-Ms", String(last.ms, 0));
  server.sendHeader("X-Audio-S", String(last.audioS, 3));
  server.setContentLength(44 + bytes);
  server.send(200, "audio/wav", "");
  server.sendContent((const char*)h, 44);
  server.sendContent((const char*)clip, bytes);
}
void fail(int code, const String& why) {
  led(40, 0, 0);
  server.send(code, "text/plain", why + "\n");
}

void handlePhrase() {
  int p = server.arg("n").toInt();
  if (!server.hasArg("n") || p < 0 || p >= phraseCount) return fail(404, "no such phrase");
  startClip();
  Serial.printf("phrase %d: %s\n", p, TINY_SENTENCES[phraseStart[p]].text);
  for (int i = phraseStart[p]; i < phraseEnd(p); i++) {
    if (i > phraseStart[p]) addGap();
    if (addSentence(TINY_SENTENCES[i].ids, TINY_SENTENCES[i].n_ids) != 0) return fail(500, last.error);
  }
  finishClip(true, server.arg("quiet") == "1");
  sendWav();
}

// Body: phoneme ids separated by commas or spaces; ';' or a new line starts a new sentence.
void handleSay() {
  String body = server.arg("plain");
  static int32_t ids[512];
  int n = 0, sentences = 0; long value = -1;
  startClip();
  Serial.printf("say: %u bytes of ids\n", body.length());
  for (unsigned i = 0; i <= body.length(); i++) {
    char c = i < body.length() ? body[i] : ';';
    if (c >= '0' && c <= '9') { value = (value < 0 ? 0 : value * 10) + (c - '0'); if (value > 9999) return fail(400, "bad id"); continue; }
    if (value >= 0) {
      if (n >= tts.maxPhonemes() || n >= 512) return fail(413, "sentence too long: " + String(tts.maxPhonemes()) + " ids at most");
      ids[n++] = value; value = -1;
    }
    if (c == ';' || c == '\n') {
      if (n == 0) continue;
      if (sentences++) addGap();
      if (addSentence(ids, n) != 0) return fail(400, last.error);
      n = 0;
    } else if (c != ',' && c != ' ' && c != '\r' && c != '\t') return fail(400, "ids must be numbers");
  }
  if (!sentences) return fail(400, "no ids");
  finishClip(true, server.arg("quiet") == "1");
  sendWav();
}

void handleStatus() {
  char j[320];
  snprintf(j, sizeof j,
           "{\"voice\":\"en-hfc-26k\",\"phrases\":%d,\"maxPhonemes\":%d,\"speaker\":%s,\"playing\":%s,"
           "\"last\":{\"ids\":%d,\"frames\":%d,\"audioS\":%.3f,\"synthMs\":%.0f,\"rtf\":%.3f},"
           "\"freeHeap\":%u,\"freePsram\":%u}",
           phraseCount, tts.maxPhonemes(), speakerOk ? "true" : "false", playing ? "true" : "false",
           last.ids, last.frames, last.audioS, last.ms, last.audioS > 0 ? last.ms / 1000.0f / last.audioS : 0.0f,
           (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
  server.send(200, "application/json", j);
}

void handleRoot() {
  String s = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<title>Talking board</title><style>body{font:17px system-ui;margin:1.2em;max-width:34em}"
               "button{font:inherit;display:block;width:100%;text-align:left;margin:.4em 0;padding:.7em;"
               "border:1px solid #999;border-radius:8px;background:#f4f4f4}small{color:#555}</style>"
               "<h1>Talking board</h1><label><input type=checkbox id=here checked> play in this browser</label> "
               "<label><input type=checkbox id=spk checked> play on the board's speaker</label>");
  for (int p = 0; p < phraseCount; p++) {
    s += "<button onclick='say(" + String(p) + ")'>";
    s += TINY_SENTENCES[phraseStart[p]].text;
    s += "</button>";
  }
  s += F("<p id=o><small>Tap a phrase.</small></p><script>"
         "async function say(n){o.textContent='Working...';"
         "const r=await fetch('/phrase?n='+n+(spk.checked?'':'&quiet=1'));"
         "if(!r.ok){o.textContent=await r.text();return}"
         "const ms=r.headers.get('X-Synth-Ms'),s=r.headers.get('X-Audio-S');"
         "o.textContent=s+' s of speech worked out in '+ms+' ms';"
         "if(here.checked)new Audio(URL.createObjectURL(await r.blob())).play()}"
         "</script><p><small>To say anything else, run say.py on a computer. Voice: sanoTTS en-hfc-26k.</small></p>");
  server.send(200, "text/html", s);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  led(0, 0, 40);
  indexPhrases();
  Serial.println("\nTalking board (sanoTTS en-hfc-26k)");

  clipCap = (size_t)MAX_SECONDS * RATE;
  clip = (int16_t*)ps_malloc(clipCap * 2);
  uint8_t* arena = ARENA_IN_PSRAM ? (uint8_t*)heap_caps_aligned_alloc(16, ARENA_BYTES, MALLOC_CAP_SPIRAM) : arenaInternal;
  int rc = clip && arena ? tts.begin(sanotts_voice_en_hfc_26k, sizeof sanotts_voice_en_hfc_26k, arena, ARENA_BYTES) : -1;
  if (rc != 0) {
    Serial.printf("voice failed to start: %s\n", clip ? SanoTTSTiny::errorString(rc) : "no PSRAM (set PSRAM to OPI)");
    led(40, 0, 0);
    while (true) delay(1000);
  }
  tts.setLengthScale(SPEED);
  Serial.printf("voice ok: %u B blob in flash, %u B arena in %s, up to %d phonemes a sentence\n",
                (unsigned)sizeof sanotts_voice_en_hfc_26k, (unsigned)ARENA_BYTES,
                ARENA_IN_PSRAM ? "PSRAM" : "internal RAM", tts.maxPhonemes());

  // Time every built-in phrase once, before Wi-Fi is up.
  for (int p = 0; p < phraseCount; p++) {
    startClip();
    Serial.printf("phrase %d: %s\n", p, TINY_SENTENCES[phraseStart[p]].text);
    for (int i = phraseStart[p]; i < phraseEnd(p); i++) addSentence(TINY_SENTENCES[i].ids, TINY_SENTENCES[i].n_ids);
    Serial.printf("phrase %d total: %.2f s of speech in %.0f ms, RTF %.3f\n", p, last.audioS, last.ms,
                  last.ms / 1000.0f / last.audioS);
  }

  if (USE_SPEAKER) {
    i2s.setPins(I2S_BCLK, I2S_LRC, I2S_DIN);
    speakerOk = i2s.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
    Serial.println(speakerOk ? "I2S output ready" : "I2S failed to start");
  }

  WiFi.setHostname(HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) { delay(400); Serial.print("."); }
  Serial.printf("\nhttp://%s/  or  http://%s.local/\n", WiFi.localIP().toString().c_str(), HOSTNAME);
  MDNS.begin(HOSTNAME);
  MDNS.addService("http", "tcp", 80);

  server.on("/", handleRoot);
  server.on("/phrase", handlePhrase);
  server.on("/say", HTTP_POST, handleSay);
  server.on("/status", handleStatus);
  server.begin();
  led(0, 40, 0);
}

void loop() {
  server.handleClient();
  pumpSpeaker();
  if (!playing) delay(2);
}
