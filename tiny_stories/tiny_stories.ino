// tiny_stories: a 260K-parameter language model that writes children's stories
// on an ESP32-S3, with no Wi-Fi and no cloud.
//
// The model is Andrej Karpathy's "stories260K" checkpoint, trained on the
// TinyStories dataset (Eldan & Li, 2023, arXiv:2305.07759). The transformer,
// tokenizer and sampler below are adapted from his llama2.c (run.c),
// Copyright (c) 2023 Andrej Karpathy, MIT licence:
// https://github.com/karpathy/llama2.c
//
// Before compiling, run `python3 make_model_h.py` in this folder to download
// the weights and generate model_data.h.
//
// Serial monitor at 115200 baud, line ending "Newline":
//   (empty line) or BOOT button   write a new story
//   some text                     continue a story from that text
//   /t 0.8                        temperature (0 = always pick the likeliest token)
//   /p 0.9                        top-p
//   /s 133742                     fix the random seed (0 = random again)
//
// Board: ESP32S3 Dev Module, Flash 16MB, PSRAM "OPI PSRAM".

#include <Arduino.h>
#include <math.h>
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "model_data.h"

// ---- settings -------------------------------------------------------------
#define LED_PIN 48          // onboard RGB LED (YD-ESP32-23)
#define BUTTON_PIN 0        // BOOT button
#define MAX_TOKENS 256      // longest story, in tokens (the model's limit is 512)
#ifndef WEIGHTS_IN_PSRAM
#define WEIGHTS_IN_PSRAM 1  // 1 = copy weights into PSRAM, 0 = read them straight from flash
#endif
#ifndef USE_ESP_DSP
#define USE_ESP_DSP 1       // 1 = Espressif's vectorised dot product, 0 = plain C loop
#endif

#if USE_ESP_DSP
#include "esp_dsp.h"
#endif

float temperature = 0.8f;
float topp = 0.9f;
uint64_t fixedSeed = 0;

// ---- model ----------------------------------------------------------------
int dim, hiddenDim, nLayers, nHeads, nKvHeads, vocabSize, seqLen;
int headSize, kvDim, kvMul;

const float *tokEmb, *rmsAttW, *wq, *wk, *wv, *wo, *rmsFfnW, *w1, *w2, *w3, *rmsFinalW, *wcls;
float *x, *xb, *xb2, *hb, *hb2, *q, *att, *logits, *keyCache, *valueCache;

// ---- tokenizer ------------------------------------------------------------
char **vocab;
float *vocabScores;
int *sortedVocab;  // token ids ordered by their text, for binary search
int maxTokenLen;

struct ProbIndex {
  float prob;
  int index;
};
ProbIndex *probIndex;
uint64_t rngState;

static void *allocBig(size_t bytes) {
  void *p = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM);
  if (!p) {
    Serial.printf("Out of PSRAM asking for %u bytes. Is PSRAM set to OPI?\n", (unsigned)bytes);
    while (true) delay(1000);
  }
  return p;
}

static float *allocFloats(size_t n) {
  float *p = (float *)heap_caps_aligned_alloc(16, n * sizeof(float), MALLOC_CAP_INTERNAL);
  if (!p) p = (float *)allocBig(n * sizeof(float));
  memset(p, 0, n * sizeof(float));
  return p;
}

void loadModel() {
  const int32_t *cfg = (const int32_t *)model_data;
  dim = cfg[0];
  hiddenDim = cfg[1];
  nLayers = cfg[2];
  nHeads = cfg[3];
  nKvHeads = cfg[4];
  vocabSize = abs(cfg[5]);
  seqLen = cfg[6];
  bool sharedClassifier = cfg[5] > 0;
  headSize = dim / nHeads;
  kvDim = dim * nKvHeads / nHeads;
  kvMul = nHeads / nKvHeads;

  size_t nFloats = MODEL_WORDS - 7;
  const float *p = (const float *)(model_data + 7);
#if WEIGHTS_IN_PSRAM
  float *copy = (float *)allocBig(nFloats * sizeof(float));
  memcpy(copy, p, nFloats * sizeof(float));
  p = copy;
#endif

  // The order of the tensors in the file, as in llama2.c.
  tokEmb = p;    p += vocabSize * dim;
  rmsAttW = p;   p += nLayers * dim;
  wq = p;        p += nLayers * dim * dim;
  wk = p;        p += nLayers * dim * kvDim;
  wv = p;        p += nLayers * dim * kvDim;
  wo = p;        p += nLayers * dim * dim;
  rmsFfnW = p;   p += nLayers * dim;
  w1 = p;        p += nLayers * dim * hiddenDim;
  w2 = p;        p += nLayers * hiddenDim * dim;
  w3 = p;        p += nLayers * dim * hiddenDim;
  rmsFinalW = p; p += dim;
  p += seqLen * headSize;  // two unused position tables kept in the file format
  wcls = sharedClassifier ? tokEmb : p;

  x = allocFloats(dim);
  xb = allocFloats(dim);
  xb2 = allocFloats(dim);
  hb = allocFloats(hiddenDim);
  hb2 = allocFloats(hiddenDim);
  q = allocFloats(dim);
  att = allocFloats(nHeads * seqLen);
  logits = allocFloats(vocabSize);
  probIndex = (ProbIndex *)malloc(vocabSize * sizeof(ProbIndex));

  // The key/value cache is the big one: 2 x layers x seqLen x kvDim floats.
  size_t cacheBytes = (size_t)nLayers * seqLen * kvDim * sizeof(float);
  keyCache = (float *)allocBig(cacheBytes);
  valueCache = (float *)allocBig(cacheBytes);
}

int compareVocab(const void *a, const void *b) {
  return strcmp(vocab[*(const int *)a], vocab[*(const int *)b]);
}

void loadTokenizer() {
  const uint8_t *p = tokenizer_data;
  memcpy(&maxTokenLen, p, 4);
  p += 4;
  vocab = (char **)malloc(vocabSize * sizeof(char *));
  vocabScores = (float *)malloc(vocabSize * sizeof(float));
  sortedVocab = (int *)malloc(vocabSize * sizeof(int));
  for (int i = 0; i < vocabSize; i++) {
    int32_t len;
    memcpy(&vocabScores[i], p, 4);
    memcpy(&len, p + 4, 4);
    p += 8;
    vocab[i] = (char *)malloc(len + 1);
    memcpy(vocab[i], p, len);
    vocab[i][len] = '\0';
    p += len;
    sortedVocab[i] = i;
  }
  qsort(sortedVocab, vocabSize, sizeof(int), compareVocab);
}

int lookupToken(const char *text) {
  int lo = 0, hi = vocabSize - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    int c = strcmp(text, vocab[sortedVocab[mid]]);
    if (c == 0) return sortedVocab[mid];
    if (c < 0) hi = mid - 1; else lo = mid + 1;
  }
  return -1;
}

// Text -> tokens: start from single characters, then keep merging the
// neighbouring pair with the best score until no pair is in the vocabulary.
int encode(const char *text, int *tokens, int maxTokens) {
  int n = 0;
  char buf[2 * 64 + 3];
  tokens[n++] = 1;  // beginning-of-story token
  if (text[0] != '\0') tokens[n++] = lookupToken(" ");
  for (const char *c = text; *c != '\0' && n < maxTokens; c++) {
    buf[0] = *c;
    buf[1] = '\0';
    int id = lookupToken(buf);
    tokens[n++] = id != -1 ? id : (uint8_t)*c + 3;  // unknown bytes have their own tokens
  }
  while (true) {
    float bestScore = -1e10f;
    int bestId = -1, bestIdx = -1;
    for (int i = 0; i < n - 1; i++) {
      snprintf(buf, sizeof(buf), "%s%s", vocab[tokens[i]], vocab[tokens[i + 1]]);
      int id = lookupToken(buf);
      if (id != -1 && vocabScores[id] > bestScore) {
        bestScore = vocabScores[id];
        bestId = id;
        bestIdx = i;
      }
    }
    if (bestIdx == -1) break;
    tokens[bestIdx] = bestId;
    for (int i = bestIdx + 1; i < n - 1; i++) tokens[i] = tokens[i + 1];
    n--;
  }
  return n;
}

void printToken(int prev, int token) {
  const char *piece = vocab[token];
  if (prev == 1 && piece[0] == ' ') piece++;
  unsigned int byteVal;
  if (sscanf(piece, "<0x%02X>", &byteVal) == 1) {  // raw byte token
    if (isprint(byteVal) || isspace(byteVal)) Serial.write((uint8_t)byteVal);
    return;
  }
  Serial.print(piece);
}

// ---- the transformer ------------------------------------------------------
static inline float dot(const float *a, const float *b, int n) {
#if USE_ESP_DSP
  float r;
  dsps_dotprod_f32(a, b, &r, n);
  return r;
#else
  float r = 0.0f;
  for (int i = 0; i < n; i++) r += a[i] * b[i];
  return r;
#endif
}

// out (d) = W (d x n) * in (n). Nearly all the time goes here.
static void matmul(float *out, const float *in, const float *w, int n, int d) {
  for (int i = 0; i < d; i++) out[i] = dot(w + i * n, in, n);
}

static void rmsnorm(float *o, const float *in, const float *weight, int size) {
  float ss = 0.0f;
  for (int j = 0; j < size; j++) ss += in[j] * in[j];
  ss = 1.0f / sqrtf(ss / size + 1e-5f);
  for (int j = 0; j < size; j++) o[j] = weight[j] * (ss * in[j]);
}

static void softmax(float *v, int size) {
  float maxVal = v[0];
  for (int i = 1; i < size; i++) if (v[i] > maxVal) maxVal = v[i];
  float sum = 0.0f;
  for (int i = 0; i < size; i++) {
    v[i] = expf(v[i] - maxVal);
    sum += v[i];
  }
  for (int i = 0; i < size; i++) v[i] /= sum;
}

// Feed one token at position pos; returns a score for every possible next token.
float *forward(int token, int pos) {
  memcpy(x, tokEmb + token * dim, dim * sizeof(float));

  // The rotation angles depend only on the position, so work them out once per token.
  float rotCos[headSize / 2], rotSin[headSize / 2];
  for (int j = 0; j < headSize / 2; j++) {
    float angle = pos / powf(10000.0f, 2 * j / (float)headSize);
    rotCos[j] = cosf(angle);
    rotSin[j] = sinf(angle);
  }

  for (int l = 0; l < nLayers; l++) {
    // --- attention: look back over everything written so far
    rmsnorm(xb, x, rmsAttW + l * dim, dim);
    int loff = l * seqLen * kvDim;
    float *k = keyCache + loff + pos * kvDim;
    float *v = valueCache + loff + pos * kvDim;
    matmul(q, xb, wq + l * dim * dim, dim, dim);
    matmul(k, xb, wk + l * dim * kvDim, dim, kvDim);
    matmul(v, xb, wv + l * dim * kvDim, dim, kvDim);

    // rotary position encoding: rotate pairs of q and k by an angle set by pos
    for (int i = 0; i < dim; i += 2) {
      float fcr = rotCos[(i % headSize) / 2], fci = rotSin[(i % headSize) / 2];
      float a = q[i], b = q[i + 1];
      q[i] = a * fcr - b * fci;
      q[i + 1] = a * fci + b * fcr;
      if (i < kvDim) {
        a = k[i];
        b = k[i + 1];
        k[i] = a * fcr - b * fci;
        k[i + 1] = a * fci + b * fcr;
      }
    }

    for (int h = 0; h < nHeads; h++) {
      const float *qh = q + h * headSize;
      float *a = att + h * seqLen;
      int kvOff = (h / kvMul) * headSize;  // pairs of heads share keys and values
      for (int t = 0; t <= pos; t++) {
        const float *kt = keyCache + loff + t * kvDim + kvOff;
        float score = 0.0f;
        for (int i = 0; i < headSize; i++) score += qh[i] * kt[i];
        a[t] = score / sqrtf(headSize);
      }
      softmax(a, pos + 1);
      float *out = xb + h * headSize;
      memset(out, 0, headSize * sizeof(float));
      for (int t = 0; t <= pos; t++) {
        const float *vt = valueCache + loff + t * kvDim + kvOff;
        for (int i = 0; i < headSize; i++) out[i] += a[t] * vt[i];
      }
    }
    matmul(xb2, xb, wo + l * dim * dim, dim, dim);
    for (int i = 0; i < dim; i++) x[i] += xb2[i];

    // --- feed-forward: w2(silu(w1(x)) * w3(x))
    rmsnorm(xb, x, rmsFfnW + l * dim, dim);
    matmul(hb, xb, w1 + l * dim * hiddenDim, dim, hiddenDim);
    matmul(hb2, xb, w3 + l * dim * hiddenDim, dim, hiddenDim);
    for (int i = 0; i < hiddenDim; i++) {
      hb[i] = hb[i] * (1.0f / (1.0f + expf(-hb[i]))) * hb2[i];
    }
    matmul(xb, hb, w2 + l * dim * hiddenDim, hiddenDim, dim);
    for (int i = 0; i < dim; i++) x[i] += xb[i];
  }

  rmsnorm(x, x, rmsFinalW, dim);
  matmul(logits, x, wcls, dim, vocabSize);
  return logits;
}

// ---- choosing the next token ----------------------------------------------
float randomFloat() {  // xorshift*, as in llama2.c, so a fixed seed gives the same story
  rngState ^= rngState >> 12;
  rngState ^= rngState << 25;
  rngState ^= rngState >> 27;
  uint32_t r = (rngState * 0x2545F4914F6CDD1Dull) >> 32;
  return (r >> 8) / 16777216.0f;
}

int compareProb(const void *a, const void *b) {
  float pa = ((const ProbIndex *)a)->prob, pb = ((const ProbIndex *)b)->prob;
  return pa > pb ? -1 : (pa < pb ? 1 : 0);
}

int sampleToken(float *l) {
  if (temperature <= 0.0f) {  // greedy
    int best = 0;
    for (int i = 1; i < vocabSize; i++) if (l[i] > l[best]) best = i;
    return best;
  }
  for (int i = 0; i < vocabSize; i++) l[i] /= temperature;
  softmax(l, vocabSize);
  float coin = randomFloat();
  if (topp <= 0.0f || topp >= 1.0f) {
    float cdf = 0.0f;
    for (int i = 0; i < vocabSize; i++) {
      cdf += l[i];
      if (coin < cdf) return i;
    }
    return vocabSize - 1;
  }
  // top-p: keep only the likeliest tokens that together make up topp of the probability
  int n0 = 0;
  const float cutoff = (1.0f - topp) / (vocabSize - 1);
  for (int i = 0; i < vocabSize; i++) {
    if (l[i] >= cutoff) {
      probIndex[n0].index = i;
      probIndex[n0].prob = l[i];
      n0++;
    }
  }
  qsort(probIndex, n0, sizeof(ProbIndex), compareProb);
  float cumulative = 0.0f;
  int last = n0 - 1;
  for (int i = 0; i < n0; i++) {
    cumulative += probIndex[i].prob;
    if (cumulative > topp) {
      last = i;
      break;
    }
  }
  float r = coin * cumulative, cdf = 0.0f;
  for (int i = 0; i <= last; i++) {
    cdf += probIndex[i].prob;
    if (r < cdf) return probIndex[i].index;
  }
  return probIndex[last].index;
}

// ---- story time -----------------------------------------------------------
void tellStory(const char *prompt) {
  static int promptTokens[160];
  int nPrompt = encode(prompt, promptTokens, 150);
  rngState = fixedSeed ? fixedSeed : (((uint64_t)esp_random() << 32) | esp_random() | 1);

  Serial.println();
  int token = promptTokens[0], pos = 0, generated = 0;
  uint32_t start = 0;
  while (pos < MAX_TOKENS) {
    rgbLedWrite(LED_PIN, 0, 0, (pos & 1) ? 24 : 4);  // flicker blue, one step per token
    float *l = forward(token, pos);
    int next = pos < nPrompt - 1 ? promptTokens[pos + 1] : sampleToken(l);
    pos++;
    if (next == 1) break;  // the model says the story is over
    printToken(token, next);
    token = next;
    if (start == 0) start = millis();  // skip the first token when timing, as llama2.c does
    else generated++;
  }
  uint32_t ms = millis() - start;
  Serial.printf("\n\n[%d tokens, %.1f tokens/s, temperature %.2f, top-p %.2f]\n> ",
                pos, generated > 0 ? generated * 1000.0f / ms : 0.0f, temperature, topp);
  rgbLedWrite(LED_PIN, 0, 12, 0);
}

void handleLine(char *line) {
  if (line[0] == '/' && line[1] != '\0') {
    float value = atof(line + 2);
    if (line[1] == 't') temperature = value;
    else if (line[1] == 'p') topp = value;
    else if (line[1] == 's') fixedSeed = strtoull(line + 2, nullptr, 10);
    Serial.printf("temperature %.2f, top-p %.2f, seed %s\n> ", temperature, topp,
                  fixedSeed ? "fixed" : "random");
    return;
  }
  tellStory(line);
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  rgbLedWrite(LED_PIN, 12, 6, 0);
  delay(500);

  uint32_t t0 = millis();
  loadModel();
  loadTokenizer();
  Serial.printf("\nTiny Stories on ESP32-S3\n");
  Serial.printf("model: dim %d, %d layers, %d heads, vocab %d, context %d tokens, %u parameters\n",
                dim, nLayers, nHeads, vocabSize, seqLen, (unsigned)(MODEL_WORDS - 7 - seqLen * headSize));
  Serial.printf("weights in %s, dot product: %s, loaded in %u ms\n",
                WEIGHTS_IN_PSRAM ? "PSRAM" : "flash", USE_ESP_DSP ? "ESP-DSP" : "plain C",
                (unsigned)(millis() - t0));
  Serial.printf("free internal RAM %u bytes, free PSRAM %u bytes\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  tellStory("");
}

void loop() {
  static char line[160];
  static int len = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      line[len] = '\0';
      len = 0;
      handleLine(line);
    } else if (len < (int)sizeof(line) - 1 && (uint8_t)c >= 32 && (uint8_t)c < 127) {
      line[len++] = c;
    }
  }
  if (digitalRead(BUTTON_PIN) == LOW) {
    delay(30);
    if (digitalRead(BUTTON_PIN) == LOW) {
      tellStory("");
      while (digitalRead(BUTTON_PIN) == LOW) delay(10);
    }
  }
  delay(5);
}
