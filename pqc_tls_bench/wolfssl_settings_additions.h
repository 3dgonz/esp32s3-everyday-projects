/* ---- 3DGo PQC TLS benchmark: paste this block into the wolfSSL Arduino
 * library's src/user_settings.h, just above its final "#if defined(WC_16BIT_CPU)"
 * block. Tested with wolfSSL Arduino library 5.8.4. ---- */

#undef DEBUG_WOLFSSL            /* the stock file turns verbose logging on */

/* Curve25519 key exchange and Ed25519 certificates */
#define HAVE_CURVE25519
#define HAVE_ED25519
#define WOLFSSL_SHA384
#define WOLFSSL_SHA512

/* ML-KEM (FIPS 203) and ML-DSA (FIPS 204), wolfSSL's own implementations */
#define WOLFSSL_SHA3
#define WOLFSSL_SHAKE128
#define WOLFSSL_SHAKE256
#define WOLFSSL_HAVE_MLKEM
#define WOLFSSL_WC_MLKEM
#define HAVE_DILITHIUM
#define WOLFSSL_WC_DILITHIUM
#define WOLFSSL_DILITHIUM_VERIFY_ONLY   /* a TLS client only verifies */

/* Faster P-256 and RSA: swap the library's default big-number code (USE_FAST_MATH)
 * for wolfSSL's "SP" maths. Build with -DPQC_BENCH_STOCK_MATH to measure the
 * library as it ships instead. */
#ifndef PQC_BENCH_STOCK_MATH
    #undef  USE_FAST_MATH
    #define WOLFSSL_SP_MATH_ALL
    #define WOLFSSL_HAVE_SP_ECC
    #define WOLFSSL_HAVE_SP_RSA
#endif

/* ---- end of 3DGo additions ---- */
