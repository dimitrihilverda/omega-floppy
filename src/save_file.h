// <disk>.adf.save: the sectors that differ from the disk on the NAS, so that saving takes a moment and not a whole disk.
// "OMSAVE1\n", CRC-32 of the original disk, number of sectors, a bit per sector (220 bytes), the sectors in order, and
// the CRC-32 of all that. Numbers are little endian.
#pragma once
#include <stdint.h>
#include <string.h>
#include <esp_rom_crc.h>

struct SaveFile {
  static const size_t SECTORS = 1760, MAP = SECTORS / 8, HEAD = 16 + MAP;
  static size_t count(const uint8_t *map) { size_t n = 0; for (size_t i = 0; i < MAP; i++) n += __builtin_popcount(map[i]); return n; }
  static size_t size(const uint8_t *map) { return HEAD + count(map) * 512 + 4; }

  // Out: the file in pieces of any size.
  struct Writer {
    uint8_t head[HEAD]; const uint8_t *disk; size_t at = 0, sector = 0; uint32_t crc = 0;
    Writer(const uint8_t *map, const uint8_t *d, uint32_t original) : disk(d) {
      const uint32_t n = count(map);
      memcpy(head, "OMSAVE1\n", 8); memcpy(head + 8, &original, 4); memcpy(head + 12, &n, 4); memcpy(head + 16, map, MAP);
      total = size(map);
    }
    void rewind() { at = sector = 0; crc = 0; }
    void read(uint8_t *to, size_t n) {
      while (n) {
        size_t k;
        if (at < HEAD) { k = HEAD - at; if (k > n) k = n; memcpy(to, head + at, k); }
        else if (at < total - 4) {
          const size_t in = (at - HEAD) & 511;
          if (!in) { if (at > HEAD) sector++; while (!(head[16 + (sector >> 3)] >> (sector & 7) & 1)) sector++; }
          k = 512 - in; if (k > n) k = n;
          memcpy(to, disk + sector * 512 + in, k);
        } else { k = total - at; if (k > n) k = n; memcpy(to, (uint8_t *)&crc + 4 - (total - at), k); at += k; return; }
        crc = esp_rom_crc32_le(crc, to, k);
        at += k; to += k; n -= k;
      }
    }
  private:
    size_t total;
  };

  // In: the pieces as they arrive, straight onto a copy of the original.
  struct Reader {
    uint8_t head[HEAD], *disk; size_t at = 0, sector = 0, total = 0; uint32_t crc = 0, end = 0;
    explicit Reader(uint8_t *d) : disk(d) {}
    uint32_t original() const { uint32_t v; memcpy(&v, head + 8, 4); return v; }
    const uint8_t *map() const { return head + 16; }
    bool feed(const uint8_t *p, size_t n) {
      while (n) {
        size_t k;
        if (at < HEAD) {
          k = HEAD - at; if (k > n) k = n; memcpy(head + at, p, k);
          if (at + k == HEAD) {
            uint32_t c; memcpy(&c, head + 12, 4);
            if (memcmp(head, "OMSAVE1\n", 8) || c != count(map())) return false;
            total = size(map());
          }
        } else if (at < total - 4) {
          const size_t in = (at - HEAD) & 511;
          if (!in) { if (at > HEAD) sector++; while (!(map()[sector >> 3] >> (sector & 7) & 1)) sector++; }
          k = 512 - in; if (k > n) k = n;
          memcpy(disk + sector * 512 + in, p, k);
        } else {
          if (at + n > total) return false;
          memcpy((uint8_t *)&end + 4 - (total - at), p, n); at += n; return true;
        }
        crc = esp_rom_crc32_le(crc, p, k);
        at += k; p += k; n -= k;
      }
      return true;
    }
    bool complete() const { return total && at == total && end == crc; }
  };
};
