// flash_model_update: install neural-network updates over the old weights in flash by clearing bits only.
//
// Our own implementation of the installer in S. M. Mahbub Uddin Ahmed, "In-Place Updating of Neural
// Network Weights in NOR Flash Memory Without Erase Operations", arXiv:2612.48998 (2026), for an
// ESP32-S3 N16R8 (YD-ESP32-23). The network recognises spoken digits from 13 x 48 MFCC features that
// the computer sends (no microphone). host/ trains the updates and drives this sketch over serial.
//
// NOR flash can only turn 1 bits into 0 bits when it writes; turning a 0 back into a 1 needs a whole
// 4 KB block erased. The computer trains each update so the new weight bytes only clear bits, so the
// 58,416 weight bytes are written over the old ones and their 15 blocks are never erased. A small set
// of auxiliary parameters (gains, offsets, last layer) goes to a blank slot in one of two banks.
//
// Install steps (paper Section IV): 1 check the package, its base version and that every change only
// clears bits; 2 write the auxiliary parameters to a blank slot, read back, mark valid; 3 clear bits
// page by page, read back; 4 check the CRC of all weights, mark complete. Every step can be repeated
// after a power cut: writing the same bytes twice leaves the same AND in flash.
//
// Serial commands (921600 baud): HELLO, STATUS, FACTORY, LOAD <bytes> + D <base64> lines, INSTALL,
// CHAOS <n> (restart at the n-th flash operation of the next install, for testing), INFER <base64>,
// READW <offset> <len>, CRC, SELFTEST. Board: ESP32S3 Dev Module, Flash 16MB, PSRAM OPI; the
// partitions.csv in this folder is picked up automatically.

#include <Arduino.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <mbedtls/base64.h>

// ---------------------------------------------------------------- the network (same numbers as host/inplace_core.py)
static const int N_MFCC = 13, N_FRAMES = 48, N_CLASSES = 10, N_LAYERS = 4;
static const int L_IN[N_LAYERS] = {13, 48, 64, 96};
static const int L_OUT[N_LAYERS] = {48, 64, 96, 96};
static const int L_K[N_LAYERS] = {5, 3, 3, 3};
static const int L_S[N_LAYERS] = {1, 2, 2, 1};
static const uint32_t N_WEIGHTS = 58416;
static const float INPUT_SCALE = 1.0f / 32.0f;
static const uint32_t DECODER_SEED = 0x1F2E3D4C;
static const int AUX_FLOATS = 4 + 2 * (48 + 64 + 96 + 96) + 96 * 10 + 10;   // 1582
static const uint32_t AUX_BYTES = AUX_FLOATS * 4;

// ---------------------------------------------------------------- the "model" partition
static const uint32_t PAGE = 256, BLOCK = 4096;
static const uint32_t WEIGHTS_AT = 0x00000, WEIGHTS_AREA = 0x10000;          // 16 blocks, 15 used
static const uint32_t BANK_AT[2] = {0x10000, 0x18000};
static const int SLOTS_PER_BANK = 3;
static const uint32_t SLOT_SIZE = 0x2000;                                    // 8 KB: 64-byte header + aux
static const uint32_t SCRATCH_AT = 0x20000;                                  // for SELFTEST only
static const uint32_t VALID_MAGIC = 0x5AA5C33C, DONE_MAGIC = 0x0D0E0D0E, PKG_MAGIC = 0x50555049;  // "IPUP"

struct SlotHeader {          // 64 bytes at the start of a slot
  uint32_t valid;            // 0xFFFFFFFF blank; VALID_MAGIC written last in step 2
  uint32_t complete;         // DONE_MAGIC written in step 4
  uint32_t seq, base_version, new_version, weights_crc, aux_len, aux_crc, n_active;
  uint32_t hdr_crc;          // over seq .. n_active
  uint32_t pad[6];
};
static_assert(sizeof(SlotHeader) == 64, "header size");

static const esp_partition_t *part;
static const uint8_t *weights;              // memory-mapped weight area (read through the flash cache)
static esp_partition_mmap_handle_t mmap_handle;
static uint8_t decoder_bits[(N_WEIGHTS + 7) / 8];
static float aux[AUX_FLOATS];

struct State {
  bool any;                 // a valid slot exists
  int bank, slot;           // where the latest valid slot is
  SlotHeader h;
  uint32_t version;         // complete version (0: blank flash after FACTORY)
  bool pending;             // latest slot written, weights not all confirmed
} st;

static uint32_t weight_erases = 0, aux_erases = 0, flash_ops = 0;
static int32_t chaos_at = -1;               // restart before this flash operation of the next install

// ---------------------------------------------------------------- flash helpers that count and can be interrupted
static void chaos_tick() {
  flash_ops++;
  if (chaos_at >= 0 && (int32_t)flash_ops >= chaos_at) {
    Serial.printf("CHAOS restart before flash operation %u\n", flash_ops);
    Serial.flush();
    esp_restart();
  }
}

static bool flash_write(uint32_t at, const void *data, size_t len) {
  chaos_tick();
  return esp_partition_write(part, at, data, len) == ESP_OK;
}

static bool flash_erase(uint32_t at, size_t len) {
  for (uint32_t a = at; a < at + len; a += BLOCK) {
    chaos_tick();
    if (esp_partition_erase_range(part, a, BLOCK) != ESP_OK) return false;
    if (a < WEIGHTS_AREA) weight_erases++; else aux_erases++;
  }
  return true;
}

static void flash_read(uint32_t at, void *data, size_t len) { esp_partition_read(part, at, data, len); }

static void remap() {
  if (weights) esp_partition_munmap(mmap_handle);
  const void *p;
  esp_partition_mmap(part, WEIGHTS_AT, WEIGHTS_AREA, ESP_PARTITION_MMAP_DATA, &p, &mmap_handle);
  weights = (const uint8_t *)p;
}

static uint32_t crc32(const void *data, size_t len, uint32_t crc = 0) { return esp_rom_crc32_le(crc, (const uint8_t *)data, len); }

static uint32_t weights_crc() {
  static uint8_t buf[PAGE];
  uint32_t crc = 0;
  for (uint32_t a = 0; a < N_WEIGHTS; a += PAGE) {
    uint32_t n = min((uint32_t)PAGE, N_WEIGHTS - a);
    flash_read(WEIGHTS_AT + a, buf, n);
    crc = crc32(buf, n, crc);
  }
  return crc;
}

// A slot counts as blank only if it reads as all 0xFF 16 times in a row (paper Section IV-C:
// an interrupted write can leave bits that read differently from one read to the next).
static bool slot_blank(int bank, int slot) {
  static uint8_t buf[512];
  for (int pass = 0; pass < 16; pass++)
    for (uint32_t a = 0; a < SLOT_SIZE; a += sizeof buf) {
      flash_read(BANK_AT[bank] + slot * SLOT_SIZE + a, buf, sizeof buf);
      for (uint8_t b : buf) if (b != 0xFF) return false;
    }
  return true;
}

static bool read_slot(int bank, int slot, SlotHeader &h, float *aux_out) {
  uint32_t at = BANK_AT[bank] + slot * SLOT_SIZE;
  flash_read(at, &h, sizeof h);
  if (h.valid != VALID_MAGIC || h.aux_len != AUX_BYTES) return false;
  if (crc32(&h.seq, 7 * 4) != h.hdr_crc) return false;
  static float tmp[AUX_FLOATS];
  float *dst = aux_out ? aux_out : tmp;
  flash_read(at + sizeof h, dst, AUX_BYTES);
  return crc32(dst, AUX_BYTES) == h.aux_crc;
}

static void scan() {
  st.any = false;
  st.pending = false;
  for (int b = 0; b < 2; b++)
    for (int s = 0; s < SLOTS_PER_BANK; s++) {
      SlotHeader h;
      if (read_slot(b, s, h, nullptr) && (!st.any || h.seq > st.h.seq)) {
        st.any = true; st.bank = b; st.slot = s; st.h = h;
      }
    }
  if (!st.any) { st.version = 0; return; }
  read_slot(st.bank, st.slot, st.h, aux);
  if (st.h.complete == DONE_MAGIC) { st.version = st.h.new_version; return; }
  // Written in step 2 but never marked complete. If all weights already match (power cut between
  // step 3 and 4), finish it now; otherwise run with the new aux and the weights written so far.
  if (weights_crc() == st.h.weights_crc) {
    uint32_t done = DONE_MAGIC;
    flash_write(BANK_AT[st.bank] + st.slot * SLOT_SIZE + 4, &done, 4);
    st.h.complete = DONE_MAGIC;
    st.version = st.h.new_version;
    return;
  }
  st.version = st.h.base_version;
  st.pending = true;
}

static void compute_decoders() {       // same xorshift32 sequence as decoder_assignment() on the computer
  uint32_t x = DECODER_SEED;
  memset(decoder_bits, 0, sizeof decoder_bits);
  for (uint32_t i = 0; i < N_WEIGHTS; i++) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    if (x >> 31) decoder_bits[i >> 3] |= 1 << (i & 7);
  }
}

static inline int decode(uint32_t i, uint8_t b) {
  int m = b & 0x7F;
  int v = (decoder_bits[i >> 3] >> (i & 7)) & 1 ? 127 - m : m;
  return (b & 0x80) ? -v : v;
}

// ---------------------------------------------------------------- inference from the weights in flash
static float act_a[96 * 48], act_b[96 * 48];

static int infer(const int8_t *xq, float *logits) {
  float *x = act_a, *y = act_b;
  int T = N_FRAMES;
  for (int i = 0; i < N_MFCC * N_FRAMES; i++) x[i] = xq[i] * INPUT_SCALE;
  const float *scale = aux, *p = aux + N_LAYERS;
  uint32_t woff = 0;
  for (int l = 0; l < N_LAYERS; l++) {
    int I = L_IN[l], O = L_OUT[l], K = L_K[l], S = L_S[l], P = K / 2;
    int To = (T + 2 * P - K) / S + 1;
    const float *gain = p, *off = p + O;
    p += 2 * O;
    for (int o = 0; o < O; o++) {
      float w[96 * 5];                                  // one filter, decoded once
      uint32_t base = woff + (uint32_t)o * I * K;
      for (int j = 0; j < I * K; j++) w[j] = (float)decode(base + j, weights[base + j]);
      for (int t = 0; t < To; t++) {
        float acc = 0;
        for (int i = 0; i < I; i++)
          for (int k = 0; k < K; k++) {
            int tt = t * S + k - P;
            if (tt >= 0 && tt < T) acc += x[i * T + tt] * w[i * K + k];
          }
        float v = acc * scale[l] * gain[o] + off[o];
        y[o * To + t] = v > 0 ? v : 0;
      }
    }
    woff += (uint32_t)O * I * K;
    float *tmp = x; x = y; y = tmp;
    T = To;
  }
  const float *fw = p, *fb = p + 96 * N_CLASSES;
  float pooled[96];
  for (int c = 0; c < 96; c++) {
    float s = 0;
    for (int t = 0; t < T; t++) s += x[c * T + t];
    pooled[c] = s / T;
  }
  int best = 0;
  for (int c = 0; c < N_CLASSES; c++) {
    float s = fb[c];
    for (int j = 0; j < 96; j++) s += fw[c * 96 + j] * pooled[j];
    logits[c] = c < (int)st.h.n_active ? s : -1e4f;
    if (logits[c] > logits[best]) best = c;
  }
  return best;
}

// ---------------------------------------------------------------- the installer
static uint8_t *pkg = nullptr;
static uint32_t pkg_len = 0, pkg_got = 0;

struct PkgHeader { uint32_t magic, base_version, new_version, n_active, weights_crc, aux_len, n_changes, reserved; };

static String install() {
  flash_ops = 0;
  uint32_t we0 = weight_erases, ae0 = aux_erases;
  if (!pkg || pkg_got != pkg_len || pkg_len < sizeof(PkgHeader) + 4) return "ERROR no complete package loaded";
  PkgHeader hd;
  memcpy(&hd, pkg, sizeof hd);
  const uint8_t *aux_in = pkg + sizeof hd;
  const uint8_t *chg = aux_in + hd.aux_len;
  if (hd.magic != PKG_MAGIC || hd.aux_len != AUX_BYTES || sizeof hd + hd.aux_len + 3ull * hd.n_changes + 4 != pkg_len)
    return "ERROR bad package layout";
  uint32_t want;
  memcpy(&want, pkg + pkg_len - 4, 4);
  if (crc32(pkg, pkg_len - 4) != want) return "ERROR package checksum";
  uint32_t aux_crc = crc32(aux_in, AUX_BYTES);

  // Step 1: base version, and every change may only clear bits of the byte in flash now.
  bool resume = false;
  if (st.pending) {
    if (hd.new_version != st.h.new_version || hd.base_version != st.h.base_version || aux_crc != st.h.aux_crc)
      return "ERROR an interrupted update to v" + String(st.h.new_version) + " must be sent again first";
    resume = true;
  } else if (hd.base_version != st.version) {
    return "ERROR package is for v" + String(hd.base_version) + ", board has v" + String(st.version);
  }
  uint8_t *img = (uint8_t *)ps_malloc(N_WEIGHTS);
  if (!img) return "ERROR no memory";
  flash_read(WEIGHTS_AT, img, N_WEIGHTS);
  for (uint32_t c = 0; c < hd.n_changes; c++) {
    uint32_t idx = chg[3 * c] | chg[3 * c + 1] << 8;
    uint8_t nb = chg[3 * c + 2];
    if (idx >= N_WEIGHTS || (nb & img[idx]) != nb) { free(img); return "ERROR change " + String(c) + " would set a bit"; }
    img[idx] = nb;
  }
  if (crc32(img, N_WEIGHTS) != hd.weights_crc) { free(img); return "ERROR weights would not match the server's checksum"; }

  // Step 2: auxiliary parameters to a blank slot after the one in use; change banks when none is left.
  bool bank_change = false;
  if (!resume) {
    int bank = st.any ? st.bank : 0, slot = -1;
    for (int s = st.any ? st.slot + 1 : 0; s < SLOTS_PER_BANK && slot < 0; s++)
      if (slot_blank(bank, s)) slot = s;          // a slot left half-written by a power cut is skipped
    if (slot < 0) {
      // The bank in use is never erased, so a complete copy of the aux params survives a cut here.
      bank = st.any ? 1 - st.bank : 0;
      if (!flash_erase(BANK_AT[bank], SLOTS_PER_BANK * SLOT_SIZE)) { free(img); return "ERROR erase failed"; }
      slot = 0;
      bank_change = true;
    }
    uint32_t at = BANK_AT[bank] + slot * SLOT_SIZE;
    SlotHeader h;
    memset(&h, 0xFF, sizeof h);
    h.seq = st.any ? st.h.seq + 1 : 1;
    h.base_version = hd.base_version; h.new_version = hd.new_version; h.weights_crc = hd.weights_crc;
    h.aux_len = AUX_BYTES; h.aux_crc = aux_crc; h.n_active = hd.n_active;
    h.hdr_crc = crc32(&h.seq, 7 * 4);
    if (!flash_write(at + 8, (uint8_t *)&h + 8, sizeof h - 8) || !flash_write(at + sizeof h, aux_in, AUX_BYTES)) { free(img); return "ERROR aux write"; }
    static float back[AUX_FLOATS];
    flash_read(at + sizeof h, back, AUX_BYTES);
    if (crc32(back, AUX_BYTES) != aux_crc) { free(img); return "ERROR aux read-back"; }
    uint32_t valid = VALID_MAGIC;
    if (!flash_write(at, &valid, 4)) { free(img); return "ERROR aux mark"; }
    scan();                                        // now pending, running with the new aux params
  }

  // Step 3: clear bits page by page; unchanged bytes are written with their own value (no effect).
  static uint8_t cur[PAGE], back[PAGE];
  uint32_t pages = 0, changed = 0;
  for (uint32_t a = 0; a < N_WEIGHTS; a += PAGE) {
    uint32_t n = min((uint32_t)PAGE, N_WEIGHTS - a);
    flash_read(WEIGHTS_AT + a, cur, n);
    if (!memcmp(cur, img + a, n)) continue;
    for (uint32_t i = 0; i < n; i++) changed += cur[i] != img[a + i];
    if (!flash_write(WEIGHTS_AT + a, img + a, n)) { free(img); return "ERROR weight write"; }
    flash_read(WEIGHTS_AT + a, back, n);
    if (memcmp(back, img + a, n)) { free(img); return "ERROR weight read-back at " + String(a); }
    pages++;
  }
  free(img);

  // Step 4: checksum of all weights, then mark complete.
  if (weights_crc() != hd.weights_crc) return "ERROR weights checksum after writing";
  uint32_t done = DONE_MAGIC;
  if (!flash_write(BANK_AT[st.bank] + st.slot * SLOT_SIZE + 4, &done, 4)) return "ERROR complete mark";
  scan();
  remap();
  chaos_at = -1;
  char out[200];
  snprintf(out, sizeof out, "INSTALLED v=%u resumed=%d bank_change=%d bytes_changed=%u pages=%u weight_erases=%u aux_erases=%u flash_ops=%u",
           st.version, resume, bank_change, changed, pages, weight_erases - we0, aux_erases - ae0, flash_ops);
  return out;
}

// ---------------------------------------------------------------- serial commands
static void status(const char *tag) {
  Serial.printf("%s v=%u pending=%d pending_v=%u seq=%u bank=%d slot=%d classes=%u weight_erases=%u aux_erases=%u\n", tag, st.version,
                st.pending, st.pending ? st.h.new_version : 0, st.any ? st.h.seq : 0, st.any ? st.bank : -1, st.any ? st.slot : -1,
                st.any ? st.h.n_active : 0, weight_erases, aux_erases);
}

static void handle(String &line) {
  if (line == "HELLO" || line == "STATUS") { status(line == "HELLO" ? "READY" : "STATUS"); return; }
  if (line == "FACTORY") {        // the one time the weight area is erased: before the very first install
    flash_erase(WEIGHTS_AT, WEIGHTS_AREA);
    flash_erase(BANK_AT[0], SLOTS_PER_BANK * SLOT_SIZE);
    flash_erase(BANK_AT[1], SLOTS_PER_BANK * SLOT_SIZE);
    scan(); remap();
    status("FACTORY");
    return;
  }
  if (line.startsWith("LOAD ")) {
    pkg_len = line.substring(5).toInt();
    free(pkg);
    pkg = (uint8_t *)ps_malloc(pkg_len + 4);
    pkg_got = 0;
    Serial.printf(pkg ? "OK 0\n" : "ERROR no memory\n");
    return;
  }
  if (line.startsWith("D ")) {
    size_t n = 0;
    if (!pkg || mbedtls_base64_decode(pkg + pkg_got, pkg_len - pkg_got, &n, (const uint8_t *)line.c_str() + 2, line.length() - 2)) {
      Serial.println("ERROR data");
      return;
    }
    pkg_got += n;
    Serial.printf("OK %u\n", pkg_got);
    return;
  }
  if (line == "INSTALL") { Serial.println(install()); return; }
  if (line.startsWith("CHAOS ")) { chaos_at = line.substring(6).toInt(); Serial.printf("OK chaos %d\n", chaos_at); return; }
  if (line.startsWith("INFER ")) {
    int8_t xq[N_MFCC * N_FRAMES];
    size_t n = 0;
    if (mbedtls_base64_decode((uint8_t *)xq, sizeof xq, &n, (const uint8_t *)line.c_str() + 6, line.length() - 6) || n != sizeof xq) {
      Serial.println("ERROR features");
      return;
    }
    float logits[N_CLASSES];
    uint32_t t0 = micros();
    int best = infer(xq, logits);
    uint32_t us = micros() - t0;
    Serial.printf("Y %d %u", best, us);
    for (float v : logits) Serial.printf(" %.7e", v);
    Serial.println();
    return;
  }
  if (line.startsWith("READW ")) {
    int sp = line.indexOf(' ', 6);
    uint32_t off = line.substring(6, sp).toInt(), len = line.substring(sp + 1).toInt();
    if (len > 3072 || off + len > N_WEIGHTS) { Serial.println("ERROR range"); return; }
    static uint8_t buf[3072];
    static uint8_t enc[4200];
    flash_read(WEIGHTS_AT + off, buf, len);
    size_t n = 0;
    mbedtls_base64_encode(enc, sizeof enc, &n, buf, len);
    Serial.printf("W %.*s\n", (int)n, enc);
    return;
  }
  if (line == "CRC") { Serial.printf("CRC weights=%08x aux=%08x\n", weights_crc(), st.any ? st.h.aux_crc : 0); return; }
  if (line == "SELFTEST") {      // does a second write without an erase leave the AND of both? (scratch block)
    uint8_t a = 0x0F, b = 0xF0, r = 0;
    esp_partition_erase_range(part, SCRATCH_AT, BLOCK);
    esp_partition_write(part, SCRATCH_AT, &a, 1);
    esp_partition_write(part, SCRATCH_AT, &b, 1);
    esp_partition_read(part, SCRATCH_AT, &r, 1);
    Serial.printf("SELFTEST wrote 0x0F then 0xF0 without erase, read 0x%02X (%s)\n", r,
                  r == 0x00 ? "AND, as NOR flash does" : "not the AND");
    return;
  }
  Serial.println("ERROR unknown command");
}

void setup() {
  Serial.setRxBufferSize(8192);
  Serial.begin(921600);
  delay(50);
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "model");
  if (!part) { Serial.println("ERROR no model partition: is partitions.csv in the sketch folder?"); for (;;) delay(1000); }
  uint32_t t0 = micros();
  compute_decoders();
  Serial.printf("decoders computed in %u us\n", micros() - t0);
  scan();
  remap();
  status("READY");
}

void loop() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') { line.trim(); if (line.length()) handle(line); line = ""; }
    else if (line.length() < 4400) line += c;
  }
}
