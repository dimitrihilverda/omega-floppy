// The self-checking test disk (disk/boot.s): a boot block, then noise; the
// longwords of every track add up to zero. Made in RAM, so it costs no flash.
#pragma once
#include <stdint.h>
#include <string.h>
inline void makeTestDisk(uint8_t *adf, const uint8_t *boot, size_t bootLen) {
  auto get = [](const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; };
  auto put = [](uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; };
  uint32_t x = 1200;
  for (uint32_t i = 0; i < 901120; i += 4) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; put(adf + i, x); }
  memset(adf, 0, 1024);
  memcpy(adf, boot, bootLen);
  uint32_t s = 0;
  for (int i = 0; i < 1024; i += 4) { const uint32_t v = get(adf + i); s += v; if (s < v) s++; }
  put(adf + 4, ~s);
  for (int t = 0; t < 160; t++) {
    uint8_t *p = adf + t * 5632;
    uint32_t sum = 0;
    for (int i = 0; i < 5628; i += 4) sum += get(p + i);
    put(p + 5628, 0u - sum);
  }
}
