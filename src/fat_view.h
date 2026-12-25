// A folder of the NAS as a disk that can only be read: MBR, FAT32, long names. Nothing of it is stored. Every sector
// is worked out from a list of the files when the host asks for it; what is in a file comes from elsewhere (Part).
// No hardware here: test/fat_test.cpp makes a whole image of it on a PC, for fsck.
//
// The list: Top, the entries, the names. The files of one folder are next to each other, the main folder is entry 0.
// Each entry has one unbroken run of clusters, in the order of the list, so the FAT is a sum and not a table.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <string>

struct FatView {
  static constexpr uint32_t SECTOR = 512, PER = 64, CLUSTER = SECTOR * PER;      // 32 KB
  static constexpr uint32_t START = 2048, RESERVED = 32, FATS = 2;
  static constexpr uint32_t LEAST = 70000, MOST = 1000000;      // clusters: FAT32 starts at 65525; TheA1200 takes up to 32 GB
  static constexpr uint32_t DIR = 0x80000000, DRAWER = 0x40000000;               // a drawer is a folder A to Z that the NAS does not have
  struct Top { uint32_t n, used, names; };                       // entries, clusters in use, bytes of names
  struct Entry { uint32_t name, size, first, child, count, parent; };     // parent | DIR | DRAWER; size of a folder: of its listing

  const uint8_t *data = nullptr;
  Top top{};
  uint32_t clusters = 0, fat = 0;                                // of the volume; sectors of one FAT
  bool open(const uint8_t *d) {
    data = d; memcpy(&top, d, sizeof top);
    clusters = top.used + 16 > LEAST ? top.used + 16 : LEAST;
    fat = ((clusters + 2) * 4 + SECTOR - 1) / SECTOR;
    return top.n > 0 && top.used <= MOST;
  }
  const Entry &at(uint32_t i) const { return ((const Entry *)(data + sizeof(Top)))[i]; }
  const char *name(uint32_t i) const { return (const char *)(data + sizeof(Top) + top.n * sizeof(Entry) + at(i).name); }
  bool isDir(uint32_t i) const { return at(i).parent & DIR; }
  uint32_t parentOf(uint32_t i) const { return at(i).parent & ~(DIR | DRAWER); }
  // on the NAS: without the drawers
  std::string path(uint32_t i) const { std::string p; for (; i; i = parentOf(i)) if (!(at(i).parent & DRAWER)) p = "/" + std::string(name(i)) + p; return p; }
  uint32_t dataStart() const { return START + RESERVED + FATS * fat; }
  uint32_t sectors() const { return dataStart() + clusters * PER; }
  static uint32_t run(uint32_t size) { return size / CLUSTER + (size % CLUSTER != 0); }

  // ---- names ----
  // Bytes to UTF-16, without what FAT does not allow. The number of units, or 0: too long.
  static int wide(const char *s, uint16_t *to) {
    int n = 0;
    auto put = [&](uint32_t u) { if (n < 255) to[n] = u; n++; };
    for (const uint8_t *p = (const uint8_t *)s; *p;) {
      uint32_t c = *p++;
      const int more = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : 0;
      bool good = more > 0;
      for (int k = 0; k < more; k++) good = good && (p[k] & 0xC0) == 0x80;
      if (good) { c &= 0x3F >> more; for (int k = 0; k < more; k++) c = c << 6 | (*p++ & 0x3F); }       // else: take it as Latin-1
      if (c >= 0x10000) { put(0xD800 | (c - 0x10000) >> 10); put(0xDC00 | ((c - 0x10000) & 0x3FF)); }
      else put(c < 0x20 || (c < 0x80 && strchr("\"*/:<>?\\|", c)) ? '_' : c);
    }
    if (n > 255) return 0;
    if (n && (to[n - 1] == '.' || to[n - 1] == ' ')) to[n - 1] = '_';
    return n;
  }
  static uint32_t slotsOf(const char *s) { uint16_t w[255]; return (wide(s, w) + 12) / 13 + 1; }
  void shortName(uint32_t i, uint8_t *to) const {               // only has to be unique: the long name is the real one
    memset(to, ' ', 11);
    to[0] = 'F';
    for (uint32_t k = 7, v = i; k; k--, v /= 10) to[k] = '0' + v % 10;
    const char *dot = strrchr(name(i), '.');
    if (dot && !isDir(i)) for (int k = 8; *++dot && k < 11;) { const char c = *dot & 0xDF; if (c >= 'A' && c <= 'Z') to[k++] = c; else if (*dot >= '0' && *dot <= '9') to[k++] = *dot; }
  }

  // ---- sectors ----
  struct Part { uint32_t entry, offset, bytes; };               // bytes of a file, the rest of the sector is empty
  // True: the sector is in out. False: it is this part of a file.
  bool sector(uint32_t lba, uint8_t *out, Part &part) const {
    memset(out, 0, SECTOR);
    if (!lba) { mbr(out); return true; }
    if (lba < START || lba >= sectors()) return true;
    uint32_t s = lba - START;
    if (s < RESERVED) {
      if (s == 0 || s == 6) boot(out); else if (s == 1 || s == 7) info(out);
      return true;
    }
    s -= RESERVED;
    if (s < FATS * fat) { table(s % fat, out); return true; }
    s -= FATS * fat;
    const uint32_t c = s / PER + 2, i = owner(c);
    if (i == NONE) return true;
    const uint32_t offset = (c - at(i).first) * CLUSTER + s % PER * SECTOR;
    if (isDir(i)) { listing(i, offset / 32, out); return true; }
    if (offset >= at(i).size) return true;
    const uint32_t left = at(i).size - offset;
    part = {i, offset, left < SECTOR ? left : SECTOR};
    return false;
  }

private:
  static constexpr uint32_t NONE = 0xFFFFFFFF, ID = 0x4F4D4547;
  static constexpr uint16_t DATE = (2026 - 1980) << 9 | 1 << 5 | 1;
  static void p16(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; }
  static void p32(uint8_t *p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }
  uint32_t runOf(uint32_t i) const { return run(at(i).size); }
  uint32_t owner(uint32_t c) const {                            // the last entry that starts at or before it
    uint32_t a = 0, b = top.n;
    while (b - a > 1) { const uint32_t m = (a + b) / 2; if (at(m).first <= c) a = m; else b = m; }
    return c >= at(a).first && c - at(a).first < runOf(a) ? a : NONE;
  }
  void mbr(uint8_t *o) const {
    p32(o + 440, ID);
    uint8_t *e = o + 446;
    e[1] = e[5] = 0xFE; e[2] = e[3] = e[6] = e[7] = 0xFF; e[4] = 0x0C;
    p32(e + 8, START); p32(e + 12, sectors() - START);
    o[510] = 0x55; o[511] = 0xAA;
  }
  void boot(uint8_t *o) const {
    memcpy(o, "\xEB\x58\x90MSWIN4.1", 11);
    p16(o + 11, SECTOR); o[13] = PER; p16(o + 14, RESERVED); o[16] = FATS; o[21] = 0xF8;
    p16(o + 24, 63); p16(o + 26, 255); p32(o + 28, START); p32(o + 32, sectors() - START);
    p32(o + 36, fat); p32(o + 44, 2); p16(o + 48, 1); p16(o + 50, 6);
    o[64] = 0x80; o[66] = 0x29; p32(o + 67, ID ^ top.used ^ top.n << 16);
    memcpy(o + 71, "OMEGA NAS  FAT32   ", 19);
    o[510] = 0x55; o[511] = 0xAA;
  }
  void info(uint8_t *o) const {
    p32(o, 0x41615252); p32(o + 484, 0x61417272); p32(o + 488, clusters - top.used); p32(o + 492, top.used + 2);
    p32(o + 508, 0xAA550000);
  }
  void table(uint32_t s, uint8_t *o) const {
    uint32_t c = s * 128, i = NONE;
    for (int k = 0; k < 128; k++, c++) {
      uint32_t v = 0;
      if (c == 0) v = 0x0FFFFFF8; else if (c == 1) v = 0x0FFFFFFF;
      else if (c < top.used + 2) {
        if (i == NONE || c - at(i).first >= runOf(i)) i = owner(c);
        if (i != NONE) v = c - at(i).first + 1 == runOf(i) ? 0x0FFFFFFF : c + 1;
      }
      p32(o + 4 * k, v);
    }
  }
  static void record(uint8_t *o, uint8_t attr, uint32_t cluster, uint32_t size) {
    o[11] = attr; p16(o + 16, DATE); p16(o + 18, DATE); p16(o + 24, DATE);
    p16(o + 20, cluster >> 16); p16(o + 26, cluster); p32(o + 28, size);
  }
  uint32_t starts(uint32_t i) const { return i ? at(i).first : 0; }     // the main folder is 0 for its subfolders
  // 16 records of a folder from number `from`
  void listing(uint32_t d, uint32_t from, uint8_t *o) const {
    uint32_t slot = 0;
    auto mine = [&](uint32_t s) -> uint8_t * { return s >= from && s < from + 16 ? o + (s - from) * 32 : nullptr; };
    if (!d) { if (uint8_t *r = mine(slot)) { memcpy(r, "OMEGA NAS  ", 11); record(r, 0x08, 0, 0); } slot++; }
    else {
      if (uint8_t *r = mine(slot)) { memcpy(r, ".          ", 11); record(r, 0x10, starts(d), 0); }
      slot++;
      if (uint8_t *r = mine(slot)) { memcpy(r, "..         ", 11); record(r, 0x10, starts(parentOf(d)), 0); }
      slot++;
    }
    for (uint32_t i = at(d).child, end = i + at(d).count; i < end && slot < from + 16; i++) {
      uint16_t w[255];
      const int n = wide(name(i), w), parts = (n + 12) / 13;
      if (slot + parts + 1 <= from) { slot += parts + 1; continue; }
      uint8_t s[11], sum = 0;
      shortName(i, s);
      for (uint8_t c : s) sum = (sum >> 1 | sum << 7) + c;
      for (int k = parts; k; k--, slot++) if (uint8_t *r = mine(slot)) {
        static const uint8_t place[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
        r[0] = k | (k == parts ? 0x40 : 0); r[11] = 0x0F; r[13] = sum;
        for (int c = 0, a = (k - 1) * 13; c < 13; c++, a++) p16(r + place[c], a < n ? w[a] : a == n ? 0 : 0xFFFF);
      }
      if (uint8_t *r = mine(slot)) { memcpy(r, s, 11); record(r, isDir(i) ? 0x10 : 0x20, runOf(i) ? at(i).first : 0, isDir(i) ? 0 : at(i).size); }
      slot++;
    }
  }
};

// Makes the list: for (i = 0; i < n(); i++) if (isDir(i)) { begin(i); add() what is in it; drawers(); }  then finish().
class FatList {
  using Entry = FatView::Entry;
  uint8_t *mem; size_t room, names = 0; uint32_t count = 0, folder = 0;       // the names wait at the end of the memory
  Entry *entry(uint32_t i) const { return (Entry *)(mem + sizeof(FatView::Top)) + i; }
  uint32_t slots = 0;
  bool put(const char *name, uint32_t size, uint32_t parent) {
    const size_t len = strlen(name) + 1;
    if (sizeof(FatView::Top) + (count + 1) * sizeof(Entry) + names + len > room) return false;
    names += len;
    memcpy(mem + room - names, name, len);
    *entry(count++) = {(uint32_t)names, size, 0, 0, 0, parent};
    return true;
  }
public:
  bool full = false;                // not everything fits
  FatList(uint8_t *memory, size_t bytes) : mem(memory), room(bytes & ~(size_t)3) { put("", 0, FatView::DIR); }
  uint32_t n() const { return count; }
  bool isDir(uint32_t i) const { return (entry(i)->parent & (FatView::DIR | FatView::DRAWER)) == FatView::DIR; }      // one to look in, on the NAS
  std::string path(uint32_t i) const { std::string p; for (; i; i = entry(i)->parent & ~(FatView::DIR | FatView::DRAWER)) if (!(entry(i)->parent & FatView::DRAWER)) p = "/" + std::string((char *)mem + room - entry(i)->name) + p; return p.empty() ? "/" : p; }
  void begin(uint32_t i) { folder = i; slots = i ? 2 : 1; entry(i)->child = count; entry(i)->count = 0; entry(i)->size = slots * 32; }
  void add(const std::string &name, uint32_t size, bool dir) {
    uint16_t w[255];
    if (!FatView::wide(name.c_str(), w) || (!dir && size == 0xFFFFFFFF)) return;       // a name or a file too large for FAT32
    slots += FatView::slotsOf(name.c_str());
    if (slots > 65536 || !put(name.c_str(), dir ? 0 : size, folder | (dir ? FatView::DIR : 0))) { full = true; return; }
    entry(folder)->count++; entry(folder)->size = slots * 32;
  }
  // The file browser of TheA1200 stops somewhere after 180 folders. So the folders of a full one go into drawers, A to Z.
  // THEA1200 stays where it is: the carousel looks for it there.
  static constexpr uint32_t MANY = 150;
  void drawers() {
    const uint32_t from = entry(folder)->child, all = entry(folder)->count;
    auto nameOf = [this](const Entry &e) { return (const char *)mem + room - e.name; };
    auto drawer = [&](const Entry &e) -> int {                  // 0: stays, 1: no letter, 2 to 27: A to Z
      const char *s = nameOf(e);
      if (!(e.parent & FatView::DIR) || !strcasecmp(s, "THEA1200")) return 0;
      const char c = *s | 0x20;
      return c >= 'a' && c <= 'z' ? c - 'a' + 2 : 1;
    };
    uint32_t in[28] = {}, extra = 0;
    for (uint32_t i = from; i < from + all; i++) in[drawer(*entry(i))]++;
    if (all - in[0] <= MANY) return;
    for (int k = 1; k < 28; k++) extra += in[k] > 0;
    if (sizeof(FatView::Top) + (count + extra) * sizeof(Entry) + names + extra * 4 > room) { full = true; return; }
    std::sort(entry(from), entry(from + all), [&](const Entry &a, const Entry &b) {      // in a drawer: the order of the NAS
      const int x = drawer(a), y = drawer(b);
      return x != y ? x < y : a.name < b.name;
    });
    memmove(entry(from + in[0] + extra), entry(from + in[0]), (all - in[0]) * sizeof(Entry));
    count += extra;
    uint32_t d = from + in[0], child = d + extra;
    slots = folder ? 2 : 1;
    for (uint32_t i = from; i < d; i++) slots += FatView::slotsOf(nameOf(*entry(i)));
    for (int k = 1; k < 28; k++) if (in[k]) {
      char name[4] = "0-9";
      if (k > 1) { name[0] = 'A' + k - 2; name[1] = 0; }
      const size_t len = strlen(name) + 1;
      names += len; memcpy(mem + room - names, name, len);
      uint32_t inside = 2;
      for (uint32_t i = child; i < child + in[k]; i++) { inside += FatView::slotsOf(nameOf(*entry(i))); entry(i)->parent = d | FatView::DIR; }
      *entry(d++) = {(uint32_t)names, inside * 32, 0, child, in[k], folder | FatView::DIR | FatView::DRAWER};
      child += in[k]; slots += FatView::slotsOf(name);
    }
    entry(folder)->count = in[0] + extra; entry(folder)->size = slots * 32;
  }
  size_t finish() {                 // the length of the list, which now starts at the start of the memory
    uint32_t next = 2;
    for (uint32_t i = 0; i < count; i++) {
      Entry &e = *entry(i);
      uint32_t r = FatView::run(e.size);
      if (next + r > FatView::MOST) { full = true; e.size = 0; r = 0; }          // more than fits on the disk: an empty file
      e.first = next; next += r; e.name = names - e.name;
    }
    const FatView::Top t = {count, next - 2, (uint32_t)names};
    memcpy(mem, &t, sizeof t);
    memmove(entry(count), mem + room - names, names);
    return sizeof t + count * sizeof(Entry) + names;
  }
};
