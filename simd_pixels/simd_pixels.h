// simd_pixels.h - C wrappers for the SIMD loops in simd_pixels_asm.S.
// Buffers must be 16-byte aligned (use simd_alloc). Any length works: the
// last few pixels that don't fill a 16-pixel block are done in plain C.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <esp_heap_caps.h>

#ifdef __cplusplus
extern "C" {
#endif
void simd_threshold_asm(const uint8_t *src, uint8_t *dst, int blocks, const uint8_t *k);
void simd_brighten_asm(const uint8_t *src, uint8_t *dst, int blocks, const uint8_t *k);
void simd_diff_count_asm(const uint8_t *a, const uint8_t *b, int blocks, const uint8_t *k, uint8_t *counts16);
#ifdef __cplusplus
}
#endif

// 16-byte aligned buffer. psram = true puts it in the 8 MB external RAM.
static inline uint8_t *simd_alloc(size_t n, bool psram = false) {
  return (uint8_t *)heap_caps_aligned_alloc(16, (n + 15) & ~(size_t)15,
           psram ? MALLOC_CAP_SPIRAM : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

static inline bool simd_aligned(const void *p) { return ((uintptr_t)p & 15) == 0; }

// dst = 255 where src > thr, else 0
static inline void simd_threshold(const uint8_t *src, uint8_t *dst, size_t n, uint8_t thr) {
  size_t i = 0;
  if (simd_aligned(src) && simd_aligned(dst)) {
    const uint8_t k[2] = { (uint8_t)(thr ^ 0x80), 0x80 };
    simd_threshold_asm(src, dst, n / 16, k);
    i = n & ~(size_t)15;
  }
  for (; i < n; i++) dst[i] = src[i] > thr ? 255 : 0;
}

// dst = min(255, src + amount). One SIMD pass adds at most 127, so bigger
// amounts take two or three passes.
static inline void simd_brighten(const uint8_t *src, uint8_t *dst, size_t n, uint8_t amount) {
  size_t i = 0;
  if (simd_aligned(src) && simd_aligned(dst)) {
    const uint8_t *from = src;
    int left = amount;
    do {
      const uint8_t k[2] = { (uint8_t)(left > 127 ? 127 : left), 0x80 };
      simd_brighten_asm(from, dst, n / 16, k);
      left -= k[0];
      from = dst;
    } while (left > 0);
    i = n & ~(size_t)15;
  }
  for (; i < n; i++) { int v = src[i] + amount; dst[i] = v > 255 ? 255 : v; }
}

// Number of pixels where |a - b| > thr. This is the core of camera motion detection.
static inline uint32_t simd_diff_count(const uint8_t *a, const uint8_t *b, size_t n, uint8_t thr) {
  uint32_t total = 0;
  size_t i = 0;
  if (simd_aligned(a) && simd_aligned(b) && thr <= 126) {
    const uint8_t k[2] = { thr, 0x80 };
    uint8_t lanes[16] __attribute__((aligned(16)));
    size_t blocks = n / 16;
    while (blocks) {
      int chunk = blocks > 127 ? 127 : (int)blocks;   // lane counters are 8-bit
      simd_diff_count_asm(a + i, b + i, chunk, k, lanes);
      for (int j = 0; j < 16; j++) total += lanes[j];
      i += (size_t)chunk * 16;
      blocks -= chunk;
    }
  }
  for (; i < n; i++) { int d = a[i] - b[i]; if (d < 0) d = -d; if (d > thr) total++; }
  return total;
}
