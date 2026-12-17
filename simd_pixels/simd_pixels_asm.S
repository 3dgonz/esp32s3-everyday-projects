// simd_pixels_asm.S - three 8-bit pixel loops written with the ESP32-S3's
// 128-bit SIMD instructions (Espressif calls them PIE). Each pass through a
// loop handles 16 pixels.
//
// Rules these functions rely on (the C wrappers in simd_pixels.h check them):
//   - every pixel pointer is 16-byte aligned
//   - "blocks" is the number of 16-pixel blocks
//   - k points at two bytes: k[0] = threshold or amount, k[1] = 0x80
//
// The S3 only has SIGNED 8-bit compares and saturating add/subtract, but
// pixels are unsigned. XOR with 0x80 maps 0..255 onto -128..127 and keeps the
// order, so signed compares then give the right answer. (Trick from shraiwi's
// FAST corner detector write-up, see README.)
//
// Arguments arrive in a2..a6 (windowed ABI). q0..q7 are the vector registers.

#if defined(__XTENSA__)

    .text

// void simd_threshold_asm(const uint8_t *src, uint8_t *dst, int blocks, const uint8_t *k)
// dst = 255 where src > k[0], else 0.   k[0] must already be (threshold ^ 0x80).
    .align  4
    .global simd_threshold_asm
    .type   simd_threshold_asm,@function
simd_threshold_asm:
    entry   a1, 16
    ee.vldbc.8  q6, a5              // q6 = 16 copies of the biased threshold
    addi    a5, a5, 1
    ee.vldbc.8  q7, a5              // q7 = 16 copies of 0x80
    loopnez a4, .Lthr_done          // zero-overhead loop, a4 times
    ee.vld.128.ip   q0, a2, 16      // load 16 pixels, src += 16
    ee.xorq         q0, q0, q7      // unsigned -> signed order
    ee.vcmp.gt.s8   q1, q0, q6      // 0xFF where pixel > threshold
    ee.vst.128.ip   q1, a3, 16      // store 16 results, dst += 16
.Lthr_done:
    retw.n

// void simd_brighten_asm(const uint8_t *src, uint8_t *dst, int blocks, const uint8_t *k)
// dst = min(255, src + k[0]).   k[0] is the amount, 0..127.
    .align  4
    .global simd_brighten_asm
    .type   simd_brighten_asm,@function
simd_brighten_asm:
    entry   a1, 16
    ee.vldbc.8  q6, a5              // amount
    addi    a5, a5, 1
    ee.vldbc.8  q7, a5              // 0x80
    loopnez a4, .Lbri_done
    ee.vld.128.ip   q0, a2, 16
    ee.xorq         q0, q0, q7      // to signed
    ee.vadds.s8     q0, q0, q6      // saturating add: clips at +127 (= 255)
    ee.xorq         q0, q0, q7      // back to unsigned
    ee.vst.128.ip   q0, a3, 16
.Lbri_done:
    retw.n

// void simd_diff_count_asm(const uint8_t *a, const uint8_t *b, int blocks,
//                          const uint8_t *k, uint8_t *counts16)
// For each of the 16 byte lanes, counts the pixels where |a - b| > k[0].
// k[0] is the threshold, 0..126. blocks must be <= 127 so a lane can't overflow.
// counts16 (16-byte aligned) receives the 16 lane counts; add them up in C.
    .align  4
    .global simd_diff_count_asm
    .type   simd_diff_count_asm,@function
simd_diff_count_asm:
    entry   a1, 16
    ee.vldbc.8  q6, a5              // threshold
    addi    a5, a5, 1
    ee.vldbc.8  q7, a5              // 0x80
    ee.zero.q   q5                  // 16 lane counters = 0
    loopnez a4, .Ldif_done
    ee.vld.128.ip   q0, a2, 16      // 16 pixels of frame A
    ee.vld.128.ip   q1, a3, 16      // 16 pixels of frame B
    ee.xorq         q0, q0, q7
    ee.xorq         q1, q1, q7
    ee.vmax.s8      q2, q0, q1
    ee.vmin.s8      q3, q0, q1
    ee.vsubs.s8     q2, q2, q3      // max - min = |a - b|, clipped at 127
    ee.vcmp.gt.s8   q2, q2, q6      // 0xFF (= -1) where it changed
    ee.vsubs.s8     q5, q5, q2      // counter - (-1) = counter + 1
.Ldif_done:
    ee.vst.128.ip   q5, a6, 0
    retw.n

#endif
