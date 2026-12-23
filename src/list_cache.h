// The list of the NAS's main folder, kept in the 128 KB of flash that nothing else uses, so the games are
// there at once and also while the NAS sleeps. Two halves take turns: the old list stays whole while the
// new one is written, and its header comes last, so pulling the plug halfway does no harm.
#pragma once
#include <esp_partition.h>
#include <esp_rom_crc.h>
class ListCache {
  static constexpr uint32_t MAGIC = 0x314C474F, HALF = 64 * 1024;
  struct Head { uint32_t magic, seq, server, len, crc; };
  const esp_partition_t *part = nullptr;
  const uint8_t *map = nullptr;
  volatile int now = -1;             // the half in use
  uint32_t pos = 0, crc = 0;
  bool good = false;
  Head head(int h) const { Head x; memcpy(&x, map + h * HALF, sizeof x); return x; }
  int other() const { return now == 0 ? 1 : 0; }
public:
  static constexpr uint32_t ROOM = HALF - sizeof(Head);
  static uint32_t sum(uint32_t c, const void *d, size_t n) { return esp_rom_crc32_le(c, (const uint8_t *)d, n); }
  void begin() {
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
    spi_flash_mmap_handle_t handle;
    if (!part || part->size < 2 * HALF || esp_partition_mmap(part, 0, 2 * HALF, SPI_FLASH_MMAP_DATA, (const void **)&map, &handle) != ESP_OK) { map = nullptr; return; }
    uint32_t best = 0;
    for (int h = 0; h < 2; h++) {
      const Head x = head(h);
      if (x.magic == MAGIC && x.len <= ROOM && x.seq > best && sum(0, map + h * HALF + sizeof x, x.len) == x.crc) { best = x.seq; now = h; }
    }
  }
  // the list of this server, or nullptr
  const uint8_t *get(uint32_t server, size_t &len) const {
    const int h = now;
    if (!map || h < 0) return nullptr;
    const Head x = head(h);
    len = x.len;
    return x.server == server ? map + h * HALF + sizeof x : nullptr;
  }
  bool same(uint32_t server, uint32_t len, uint32_t c) const { const int h = now; if (!map || h < 0) return false; const Head x = head(h); return x.server == server && x.len == len && x.crc == c; }
  bool start(uint32_t len) {
    if (!map || len > ROOM) return false;
    pos = crc = 0; good = true;
    for (uint32_t a = 0; a < sizeof(Head) + len && good; a += 4096) { good = esp_partition_erase_range(part, other() * HALF + a, 4096) == ESP_OK; delay(5); }
    return good;
  }
  void add(const char *d, size_t n) {
    if (good && pos + n <= ROOM) { good = esp_partition_write(part, other() * HALF + sizeof(Head) + pos, d, n) == ESP_OK; crc = sum(crc, d, n); pos += n; }
    else good = false;
  }
  bool finish(uint32_t server) {
    const int h = other();
    const Head x = {MAGIC, now < 0 ? 1 : head(now).seq + 1, server, pos, crc};
    if (!good || sum(0, map + h * HALF + sizeof x, pos) != crc || esp_partition_write(part, h * HALF, &x, sizeof x) != ESP_OK) return false;
    now = h;
    return true;
  }
};
