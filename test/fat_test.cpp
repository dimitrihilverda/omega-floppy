// The disk of src/fat_view.h as a real image, for Linux to check. In a container with dosfstools and mtools:
//   g++ -std=c++17 -Wall -fsanitize=address,undefined -o /tmp/t test/fat_test.cpp && /tmp/t <folder> <image> [KB for the list]
// Then: fsck.fat -n on the partition (it starts at 1 MB), and compare the files with the folder.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <vector>
#include "../src/fat_view.h"
namespace fs = std::filesystem;
int main(int c, char **v) {
  const std::string dir = v[1];
  std::vector<uint8_t> mem((c > 3 ? atoi(v[3]) : 4096) * 1024);
  FatList l(mem.data(), mem.size());
  for (uint32_t i = 0; i < l.n(); i++) if (l.isDir(i)) {
    const std::string p = l.path(i);
    l.begin(i);
    for (auto &e : fs::directory_iterator(dir + p)) l.add(e.path().filename().string(), e.is_directory() ? 0 : e.file_size(), e.is_directory());
    l.drawers();
  }
  const size_t len = l.finish();
  std::vector<uint8_t> list(mem.begin(), mem.begin() + len);     // exactly as long: reading past it shows
  FatView f;
  if (!f.open(list.data())) return puts("no list"), 1;
  printf("%u entries, list %zu bytes, %u clusters used, %u sectors%s\n", f.top.n, len, f.top.used, f.sectors(), l.full ? ", FULL" : "");
  FILE *o = fopen(v[2], "wb");
  std::ifstream in; uint32_t open = 0;
  uint8_t s[512];
  const uint32_t end = f.dataStart() + f.top.used * FatView::PER;       // after that all is empty
  for (uint32_t i = 0; i < end; i++) {
    FatView::Part p;
    if (!f.sector(i, s, p)) {
      if (p.entry != open) { in.close(); in.clear(); in.open(dir + f.path(p.entry), std::ios::binary); open = p.entry; }
      in.seekg(p.offset); in.read((char *)s, p.bytes);
      if ((uint32_t)in.gcount() != p.bytes) return printf("read %s\n", f.path(p.entry).c_str()), 1;
    }
    fwrite(s, 512, 1, o);
  }
  if (ftruncate(fileno(o), (off_t)f.sectors() * 512)) return 1;
  fclose(o);
}
