/* Desktop build settings for host_check.c: the same algorithms as the board
 * build (stock wolfSSL Arduino settings + wolfssl_settings_additions.h). */
#ifndef HOST_USER_SETTINGS_H
#define HOST_USER_SETTINGS_H

#define WOLFSSL_TLS13
#define HAVE_TLS_EXTENSIONS
#define HAVE_SUPPORTED_CURVES
#define HAVE_HKDF
#define HAVE_AEAD
#define WC_RSA_PSS
#define HAVE_ECC
#define HAVE_AESGCM
#define NO_OLD_TLS
#define NO_DH
#define NO_DSA
#define NO_WOLFSSL_SERVER
#define SINGLE_THREADED
#define WOLFSSL_SMALL_STACK
#define WOLFSSL_USER_IO

#define HAVE_CURVE25519
#define HAVE_ED25519
#define WOLFSSL_SHA384
#define WOLFSSL_SHA512
#define WOLFSSL_SHA3
#define WOLFSSL_SHAKE128
#define WOLFSSL_SHAKE256
#define WOLFSSL_HAVE_MLKEM
#define WOLFSSL_WC_MLKEM
#define HAVE_DILITHIUM
#define WOLFSSL_WC_DILITHIUM
#define WOLFSSL_DILITHIUM_VERIFY_ONLY

#define WOLFSSL_SP_MATH_ALL
#define WOLFSSL_HAVE_SP_ECC
#define WOLFSSL_HAVE_SP_RSA

#endif
