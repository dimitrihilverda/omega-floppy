// boot.bin -> test.adf, with the firmware's own generator
#include <cstdio>
#include <vector>
#include "../src/test_disk.h"
int main(int, char **a) {
  uint8_t b[1024]; std::vector<uint8_t> d(901120); FILE *f = fopen(a[1], "rb"); size_t n = fread(b, 1, 1024, f);
  makeTestDisk(d.data(), b, n); f = fopen(a[2], "wb"); fwrite(d.data(), 1, d.size(), f); fclose(f);
}
