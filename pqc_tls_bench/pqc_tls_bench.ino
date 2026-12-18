// Post-quantum TLS 1.3 handshake benchmark for the ESP32-S3 (YD-ESP32-23 N16R8).
//
// Times full TLS 1.3 handshakes against a server on your own network for a
// 6 x 6 matrix: six key exchanges (ECDHE P-256, X25519, ML-KEM-512/768/1024,
// X25519MLKEM768 hybrid) by six server certificate types (RSA-2048, ECDSA
// P-256, Ed25519, ML-DSA-44/65/87). It also records peak wolfSSL heap use and
// the bytes on the wire for every combination.
//
// A reproduction of: Gillot, Buchanan and Turino, "Testing TLS 1.3 PQC on
// constrained devices and microcontrollers", QSIoT 2026, arXiv:2610.27766.
// Written from the paper's method section; no code from the authors' repo.
//
// Needs the wolfSSL Arduino library 5.8.4 with the block in
// wolfssl_settings_additions.h pasted into its user_settings.h (see README).
// Arduino IDE: Board "ESP32S3 Dev Module", Flash 16MB, PSRAM "OPI PSRAM".

#include <Arduino.h>
#include <WiFi.h>
#include <lwip/sockets.h>
#include <wolfssl.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/memory.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/ecc.h>
#include <wolfssl/wolfcrypt/curve25519.h>
#include <wolfssl/wolfcrypt/mlkem.h>
#include <wolfssl/wolfcrypt/wc_mlkem.h>
#include "secrets.h"   // WIFI_SSID, WIFI_PASSWORD, TLS_SERVER_HOST

#ifndef ITERATIONS
#define ITERATIONS 100          // handshakes per combination (the paper used 1,000)
#endif
#ifndef BASE_PORT
#define BASE_PORT 4431          // one server port per certificate type
#endif
#define PRIMITIVE_ROUNDS 50

struct Kex { const char *name; int group; };
static const Kex KEX[] = {
  {"ECDHE-P256", WOLFSSL_ECC_SECP256R1},
  {"X25519", WOLFSSL_ECC_X25519},
  {"ML-KEM-512", WOLFSSL_ML_KEM_512},
  {"ML-KEM-768", WOLFSSL_ML_KEM_768},
  {"ML-KEM-1024", WOLFSSL_ML_KEM_1024},
  {"X25519MLKEM768", WOLFSSL_X25519MLKEM768},
};
// Order matches the ports the server script opens: BASE_PORT + index.
static const char *AUTH[] = {"RSA-2048", "ECDSA-P256", "Ed25519",
                             "ML-DSA-44", "ML-DSA-65", "ML-DSA-87"};
static const int N_KEX = sizeof(KEX) / sizeof(KEX[0]);
static const int N_AUTH = sizeof(AUTH) / sizeof(AUTH[0]);

// ---- heap tracking: every wolfSSL allocation goes through these ----
static volatile size_t heapNow = 0, heapPeak = 0;
static void *trackMalloc(size_t n) {
  size_t *p = (size_t *)heap_caps_malloc(n + 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p) return nullptr;
  p[0] = n;
  heapNow += n;
  if (heapNow > heapPeak) heapPeak = heapNow;
  return (uint8_t *)p + 8;
}
static void trackFree(void *v) {
  if (!v) return;
  size_t *p = (size_t *)((uint8_t *)v - 8);
  heapNow -= p[0];
  heap_caps_free(p);
}
static void *trackRealloc(void *v, size_t n) {
  if (!v) return trackMalloc(n);
  size_t *p = (size_t *)((uint8_t *)v - 8);
  size_t old = p[0];
  size_t *q = (size_t *)heap_caps_realloc(p, n + 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!q) return nullptr;
  q[0] = n;
  heapNow = heapNow - old + n;
  if (heapNow > heapPeak) heapPeak = heapNow;
  return (uint8_t *)q + 8;
}

// ---- socket I/O callbacks that also count bytes ----
struct Wire { int fd; uint32_t tx, rx; };
static int ioSend(WOLFSSL *, char *buf, int sz, void *ctx) {
  Wire *w = (Wire *)ctx;
  int n = send(w->fd, buf, sz, 0);
  if (n <= 0) return WOLFSSL_CBIO_ERR_GENERAL;
  w->tx += n;
  return n;
}
static int ioRecv(WOLFSSL *, char *buf, int sz, void *ctx) {
  Wire *w = (Wire *)ctx;
  int n = recv(w->fd, buf, sz, 0);
  if (n == 0) return WOLFSSL_CBIO_ERR_CONN_CLOSE;
  if (n < 0) return WOLFSSL_CBIO_ERR_GENERAL;
  w->rx += n;
  return n;
}

static int tcpConnect(const char *host, uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = inet_addr(host);
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  struct timeval tv = {10, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) { close(fd); return -1; }
  return fd;
}

static int cmpU32(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return x < y ? -1 : x > y;
}

static uint32_t timesUs[ITERATIONS];

static void runCombo(WOLFSSL_CTX *ctx, int k, int a) {
  int ok = 0, fails = 0, lastErr = 0;
  uint32_t tx = 0, rx = 0;
  size_t peak = 0;
  char curve[32] = "?";
  while (ok < ITERATIONS && fails < 5) {
    int fd = tcpConnect(TLS_SERVER_HOST, BASE_PORT + a);
    if (fd < 0) { fails++; delay(200); continue; }
    Wire w = {fd, 0, 0};
    WOLFSSL *ssl = wolfSSL_new(ctx);
    int group = KEX[k].group;
    wolfSSL_set_groups(ssl, &group, 1);        // offer only this group
    wolfSSL_SetIOWriteCtx(ssl, &w);
    wolfSSL_SetIOReadCtx(ssl, &w);

    size_t before = heapNow;
    heapPeak = heapNow;
    uint32_t t0 = micros();
    // UseKeyShare generates the client's key pair on the spot, so it has to be
    // inside the timed part. (Our published 18 Dec 2026 figures were taken with
    // it just above t0, which left key generation out. See results/README.md.)
    wolfSSL_UseKeyShare(ssl, (word16)group);
    int ret = wolfSSL_connect(ssl);
    uint32_t dt = micros() - t0;

    if (ret == WOLFSSL_SUCCESS) {
      timesUs[ok++] = dt;
      tx = w.tx; rx = w.rx;
      if (heapPeak - before > peak) peak = heapPeak - before;
      const char *c = wolfSSL_get_curve_name(ssl);
      if (c) strlcpy(curve, c, sizeof(curve));
    } else {
      lastErr = wolfSSL_get_error(ssl, ret);
      fails++;
    }
    wolfSSL_free(ssl);
    close(fd);
    delay(5);   // let the server get back to accept()
  }
  if (ok < ITERATIONS) {
    Serial.printf("FAIL,%s,%s,err=%d,ok=%d\n", KEX[k].name, AUTH[a], lastErr, ok);
    return;
  }
  Serial.printf("RAW,%s,%s", KEX[k].name, AUTH[a]);
  for (int i = 0; i < ok; i++) Serial.printf(",%lu", (unsigned long)timesUs[i]);
  Serial.println();
  qsort(timesUs, ok, sizeof(uint32_t), cmpU32);
  uint64_t sum = 0;
  for (int i = 0; i < ok; i++) sum += timesUs[i];
  Serial.printf("TLS,%s,%s,%s,n=%d,median_ms=%.1f,mean_ms=%.1f,min_ms=%.1f,p95_ms=%.1f,"
                "max_ms=%.1f,peak_heap=%u,tx=%lu,rx=%lu\n",
                KEX[k].name, AUTH[a], curve, ok, timesUs[ok / 2] / 1000.0,
                sum / (double)ok / 1000.0, timesUs[0] / 1000.0,
                timesUs[(ok * 95) / 100] / 1000.0, timesUs[ok - 1] / 1000.0,
                (unsigned)peak, (unsigned long)tx, (unsigned long)rx);
}

// ---- what the client's side of each key exchange costs with no network ----
static void report(const char *name, uint32_t *t, int n) {
  qsort(t, n, sizeof(uint32_t), cmpU32);
  Serial.printf("PRIM,%s,median_ms=%.2f,min_ms=%.2f,max_ms=%.2f\n", name,
                t[n / 2] / 1000.0, t[0] / 1000.0, t[n - 1] / 1000.0);
}

static void primitives() {
  static uint32_t t[PRIMITIVE_ROUNDS];
  WC_RNG rng;
  wc_InitRng(&rng);

  // P-256: make a key pair, then one ECDH shared secret
  for (int i = 0; i < PRIMITIVE_ROUNDS; i++) {
    ecc_key a, b;
    uint8_t ss[32]; word32 ssLen = sizeof(ss);
    wc_ecc_init(&a); wc_ecc_init(&b);
    wc_ecc_make_key(&rng, 32, &b);
    wc_ecc_set_rng(&b, &rng);
    uint32_t t0 = micros();
    wc_ecc_make_key(&rng, 32, &a);
    wc_ecc_set_rng(&a, &rng);
    int r = wc_ecc_shared_secret(&a, &b, ss, &ssLen);
    t[i] = micros() - t0;
    if (r != 0) Serial.printf("PRIMERR,P256,%d\n", r);
    wc_ecc_free(&a); wc_ecc_free(&b);
  }
  report("ECDHE-P256 keygen+agree", t, PRIMITIVE_ROUNDS);

  for (int i = 0; i < PRIMITIVE_ROUNDS; i++) {
    curve25519_key a, b;
    uint8_t ss[32]; word32 ssLen = sizeof(ss);
    wc_curve25519_init(&a); wc_curve25519_init(&b);
    wc_curve25519_make_key(&rng, 32, &b);
    uint32_t t0 = micros();
    wc_curve25519_make_key(&rng, 32, &a);
    int r = wc_curve25519_shared_secret(&a, &b, ss, &ssLen);
    t[i] = micros() - t0;
    if (r != 0) Serial.printf("PRIMERR,X25519,%d\n", r);
    wc_curve25519_free(&a); wc_curve25519_free(&b);
  }
  report("X25519 keygen+agree", t, PRIMITIVE_ROUNDS);

  const int types[] = {WC_ML_KEM_512, WC_ML_KEM_768, WC_ML_KEM_1024};
  const char *names[] = {"ML-KEM-512 keygen+decaps", "ML-KEM-768 keygen+decaps",
                         "ML-KEM-1024 keygen+decaps"};
  static uint8_t pub[WC_ML_KEM_MAX_PUBLIC_KEY_SIZE], ct[WC_ML_KEM_MAX_CIPHER_TEXT_SIZE];
  for (int j = 0; j < 3; j++) {
    int mismatches = 0;
    for (int i = 0; i < PRIMITIVE_ROUNDS; i++) {
      MlKemKey *cli = wc_MlKemKey_New(types[j], nullptr, INVALID_DEVID);
      MlKemKey *srv = wc_MlKemKey_New(types[j], nullptr, INVALID_DEVID);
      uint8_t ss1[32], ss2[32];
      word32 pubLen = 0, ctLen = 0;
      wc_MlKemKey_PublicKeySize(cli, &pubLen);
      wc_MlKemKey_CipherTextSize(cli, &ctLen);
      uint32_t t0 = micros();
      wc_MlKemKey_MakeKey(cli, &rng);                    // client: key pair
      uint32_t t1 = micros();
      wc_MlKemKey_EncodePublicKey(cli, pub, pubLen);
      wc_MlKemKey_DecodePublicKey(srv, pub, pubLen);
      wc_MlKemKey_Encapsulate(srv, ct, ss2, &rng);       // server's job, not timed
      uint32_t t2 = micros();
      wc_MlKemKey_Decapsulate(cli, ss1, ct, ctLen);      // client: recover the secret
      t[i] = (t1 - t0) + (micros() - t2);
      if (memcmp(ss1, ss2, 32) != 0) mismatches++;
      wc_MlKemKey_Delete(cli, nullptr);
      wc_MlKemKey_Delete(srv, nullptr);
    }
    report(names[j], t, PRIMITIVE_ROUNDS);
    if (mismatches) Serial.printf("PRIMERR,%s,%d shared secrets differ\n", names[j], mismatches);
  }
  wc_FreeRng(&rng);
}

static void benchTask(void *) {
  wolfSSL_SetAllocators(trackMalloc, trackFree, trackRealloc);
  wolfSSL_Init();
#ifdef WOLFSSL_HAVE_SP_ECC
  const char *maths = "SP";
#else
  const char *maths = "stock";
#endif
  Serial.printf("INFO,wolfSSL %s,maths=%s,cpu=%luMHz,iterations=%d,free_heap=%lu\n",
                LIBWOLFSSL_VERSION_STRING, maths, (unsigned long)getCpuFrequencyMhz(),
                ITERATIONS, (unsigned long)ESP.getFreeHeap());
  primitives();

  WOLFSSL_CTX *ctx = wolfSSL_CTX_new(wolfTLSv1_3_client_method());
  // As in the paper: no chain-of-trust check (the test certificates are
  // self-signed). Do not copy this into a real project.
  wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_NONE, nullptr);
  wolfSSL_SetIOSend(ctx, ioSend);
  wolfSSL_SetIORecv(ctx, ioRecv);

  uint32_t start = millis();
  for (int a = 0; a < N_AUTH; a++)
    for (int k = 0; k < N_KEX; k++) runCombo(ctx, k, a);

  wolfSSL_CTX_free(ctx);
  Serial.printf("DONE,seconds=%lu,stack_left=%u,rssi=%d\n",
                (unsigned long)((millis() - start) / 1000),
                (unsigned)uxTaskGetStackHighWaterMark(nullptr), WiFi.RSSI());
  vTaskDelete(nullptr);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);          // modem sleep would add jitter to every handshake
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  Serial.printf(" connected, RSSI %d dBm\n", WiFi.RSSI());
  // ML-DSA verification wants far more stack than the 8 KB Arduino loop task has.
  xTaskCreatePinnedToCore(benchTask, "bench", 32 * 1024, nullptr, 1, nullptr, 1);
}

void loop() { delay(1000); }
