/* Desktop check for pqc_tls_bench: one TLS 1.3 handshake for each of the 36
 * key exchange x certificate combinations, with the same wolfSSL calls the
 * sketch makes. Prints the negotiated group and the bytes on the wire.
 * It proves the combinations interoperate with the OpenSSL test servers;
 * it says nothing about speed or memory on the ESP32-S3.
 *
 * usage: host_check [server-ip] [base-port]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/ssl.h>

typedef struct { const char *name; int group; } Kex;
static const Kex KEX[] = {
  {"ECDHE-P256", WOLFSSL_ECC_SECP256R1}, {"X25519", WOLFSSL_ECC_X25519},
  {"ML-KEM-512", WOLFSSL_ML_KEM_512},    {"ML-KEM-768", WOLFSSL_ML_KEM_768},
  {"ML-KEM-1024", WOLFSSL_ML_KEM_1024},  {"X25519MLKEM768", WOLFSSL_X25519MLKEM768},
};
static const char *AUTH[] = {"RSA-2048", "ECDSA-P256", "Ed25519",
                             "ML-DSA-44", "ML-DSA-65", "ML-DSA-87"};

typedef struct { int fd; unsigned tx, rx; } Wire;
static int ioSend(WOLFSSL *ssl, char *buf, int sz, void *ctx) {
  Wire *w = (Wire *)ctx; (void)ssl;
  int n = (int)send(w->fd, buf, sz, 0);
  if (n <= 0) return WOLFSSL_CBIO_ERR_GENERAL;
  w->tx += n; return n;
}
static int ioRecv(WOLFSSL *ssl, char *buf, int sz, void *ctx) {
  Wire *w = (Wire *)ctx; (void)ssl;
  int n = (int)recv(w->fd, buf, sz, 0);
  if (n == 0) return WOLFSSL_CBIO_ERR_CONN_CLOSE;
  if (n < 0) return WOLFSSL_CBIO_ERR_GENERAL;
  w->rx += n; return n;
}

int main(int argc, char **argv) {
  const char *host = argc > 1 ? argv[1] : "127.0.0.1";
  int base = argc > 2 ? atoi(argv[2]) : 4431, bad = 0;
  wolfSSL_Init();
  WOLFSSL_CTX *ctx = wolfSSL_CTX_new(wolfTLSv1_3_client_method());
  wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_NONE, NULL);
  wolfSSL_SetIOSend(ctx, ioSend);
  wolfSSL_SetIORecv(ctx, ioRecv);
  for (int a = 0; a < 6; a++) for (int k = 0; k < 6; k++) {
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons(base + a);
    sa.sin_addr.s_addr = inet_addr(host);
    Wire w = {socket(AF_INET, SOCK_STREAM, 0), 0, 0};
    if (connect(w.fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
      printf("HOST,%s,%s,connect failed\n", KEX[k].name, AUTH[a]); bad++; close(w.fd); continue;
    }
    WOLFSSL *ssl = wolfSSL_new(ctx);
    int group = KEX[k].group;
    wolfSSL_set_groups(ssl, &group, 1);
    wolfSSL_UseKeyShare(ssl, (word16)group);
    wolfSSL_SetIOWriteCtx(ssl, &w);
    wolfSSL_SetIOReadCtx(ssl, &w);
    int ret = wolfSSL_connect(ssl);
    if (ret == WOLFSSL_SUCCESS)
      printf("HOST,%s,%s,%s,tx=%u,rx=%u\n", KEX[k].name, AUTH[a],
             wolfSSL_get_curve_name(ssl), w.tx, w.rx);
    else {
      printf("HOST,%s,%s,FAILED err=%d\n", KEX[k].name, AUTH[a], wolfSSL_get_error(ssl, ret)); bad++;
    }
    wolfSSL_free(ssl);
    close(w.fd);
    usleep(20000);
  }
  wolfSSL_CTX_free(ctx);
  printf("%d of 36 combinations failed\n", bad);
  return bad != 0;
}
